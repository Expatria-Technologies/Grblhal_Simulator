/*
  machine.c - moves the virtual machine with the step pulses of the controller
  and drives the controller's inputs, see machine.h

  The machine only knows the step and direction signals, not the position the
  controller thinks it is at. So it has to be homed, loses steps at the hard
  stops, and goes the wrong way with a wrong $3.
*/

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <math.h>
#include <pthread.h>

#include "driver.h"
#include "mcu.h"
#include "machine.h"
#include "carousel.h"

#include "grbl/hal.h"
#include "grbl/state_machine.h"
#include "grbl/task.h"

const machine_tool_t machine_tools[N_MACHINE_TOOLS] = {
    {  1, ToolKind_Endmill,   6.0f,  52.0f, "6mm endmill" },
    {  2, ToolKind_Endmill,   3.0f,  42.0f, "3mm endmill" },
    {  3, ToolKind_Endmill,  12.0f,  60.0f, "12mm endmill" },
    {  4, ToolKind_Vbit,     12.0f,  44.0f, "90 deg V-bit" },
    {  5, ToolKind_Drill,     5.0f,  64.0f, "5mm drill" },
    {  6, ToolKind_Ball,      6.0f,  50.0f, "6mm ball nose" },
    { 10, ToolKind_Endmill,   8.0f,  56.0f, "8mm endmill" },
    { 11, ToolKind_Endmill,   3.175f, 46.0f, "1/8in endmill" },
    { 12, ToolKind_Facemill, 22.0f,  38.0f, "22mm face mill" },
    { 13, ToolKind_Drill,     3.0f,  58.0f, "3mm drill" },
    { 14, ToolKind_Vbit,      6.0f,  40.0f, "60 deg engraver" },
    { 99, ToolKind_Probe,     2.0f,  66.0f, "Wireless probe" }
};

const machine_model_t machine_models[N_MACHINE_MODELS] = {
    {
        .id = "altmill", .name = "AltMill",
        .travel = { 600.0f, 400.0f, 160.0f },
        .switch_max = 2.0f, .switch_min = 3.0f, // homing sets 0 after the pull-off ($27)
        .start = { -250.0f, -120.0f, -30.0f },
        .table_x = { -10000.0f, 10000.0f },
        .pockets = 8, .rack_x = -580.0f, .rack_y = -45.0f, .rack_pitch = -45.0f, .rack_z = -130.0f,
        .setter_x = -45.0f, .setter_y = -350.0f, .setter_height = 50.0f,
        .fixture_x = -290.0f, .fixture_y = -200.0f,
        .fixture_min = { -420.0f, -300.0f }, .fixture_max = { -180.0f, -100.0f },
        .pocket = { 1, 2, 3, 4, 5, 6, 0, 0, 0, 0, 0, 8 }
    },
    {
        // rack_x and rack_z are those of P200.macro of flexihal_atc. The frame and the table are those of
        // https://github.com/Expatria-Technologies/bootstrap-bill-mill, with X0 at 400 mm to the right of its
        // centre. Estimates: that offset, the travels, the wheel, its slide and the toolsetter
        .id = "billmill", .name = "Bill Mill",
        .travel = { 620.0f, 320.0f, 160.0f },
        .switch_max = 0.0f, .switch_min = 0.0f, // homing sets 0 and -$130 at the switches
        .start = { -250.0f, -120.0f, -30.0f },
        .moving_table = true,
        .table_x = { -600.0f, -200.0f },
        .carousel = true, .slide = 300.0f,
        .pockets = CAROUSEL_POCKETS, .rack_x = -20.71f, .rack_pitch = 165.0f, .rack_z = -137.81f,
        .setter_x = -140.0f, .setter_height = 70.0f,
        .fixture_x = -400.0f, .fixture_y = -155.0f,
        .fixture_min = { -480.0f, -215.0f }, .fixture_max = { -320.0f, -85.0f },
        .pocket = { 1, 2, 3, 4, 5, 6, 7, 8, 0, 9, 0, 14 }
    }
};
const machine_model_t *machine_model = &machine_models[0];

bool machine_enabled = false;
void (*machine_on_tick)(void) = NULL;

static const int32_t steps_per_mm[M_AXES] = { STEPS_X, STEPS_Y, STEPS_Z };

// Only the simulator thread writes to m, except for the drawbar and spindle
// commands. lock guards the copy for other threads and the two queues.
static machine_state_t m, published;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static int32_t steps[M_AXES], steps_min[M_AXES], steps_max[M_AXES];
static bool switch_on[M_AXES];
static volatile bool aux_out[8];
static volatile float rpm_cmd;
static float cos_a = 1.0f, sin_a = 0.0f;
static float loose_pos[M_AXES];
static char state_file[512];
static stepper_pulse_start_ptr pulse_start;
static on_spindle_select_ptr on_spindle_select;
static spindle_set_state_ptr spindle_set_state_;
static limits_enable_ptr limits_enable_;
static limit_interrupt_callback_ptr limits_interrupt;
static struct { uint8_t bits; uint16_t ms; } control;

#define QUEUE_SIZE 64
#define LINE_SIZE  160

typedef struct {
    char line[QUEUE_SIZE][LINE_SIZE];
    unsigned head, tail;
} queue_t;

static queue_t commands, events;

static void put_line (queue_t *q, const char *line)
{
    pthread_mutex_lock(&lock);
    if(q->head - q->tail < QUEUE_SIZE)
        snprintf(q->line[q->head++ % QUEUE_SIZE], LINE_SIZE, "%s", line);
    pthread_mutex_unlock(&lock);
}

static bool get_line (queue_t *q, char *line, size_t size)
{
    bool ok;

    pthread_mutex_lock(&lock);
    if((ok = q->head != q->tail))
        snprintf(line, size, "%s", q->line[q->tail++ % QUEUE_SIZE]);
    pthread_mutex_unlock(&lock);

    return ok;
}

void machine_event (char level, const char *format, ...)
{
    char line[LINE_SIZE] = { level };
    va_list args;

    va_start(args, format);
    vsnprintf(line + 1, sizeof(line) - 1, format, args);
    va_end(args);

    put_line(&events, line);
}

// ===========================================================================
// GEOMETRY
// ===========================================================================

// How far the spindle is from the place of a tool in a pocket
static void from_pocket (int pocket, float *dx, float *dy, float *dz)
{
    const machine_model_t *mm = machine_model;

    *dx = m.pos[0] - mm->rack_x;
    *dz = m.pos[2] - mm->rack_z;
    if(mm->carousel) {
        // An upright wheel. The spindle uses the pocket at its top, once the slide has brought it to the front
        float a = ((float)(pocket - 1) * 360.0f / (float)mm->pockets - m.carousel.angle) * (float)M_PI / 180.0f;
        *dy = -(1.0f - m.carousel.slide) * mm->slide - mm->rack_pitch * sinf(a);
        *dz += mm->rack_pitch * (1.0f - cosf(a));
    } else
        *dy = m.pos[1] - (mm->rack_y + mm->rack_pitch * (float)(pocket - 1));
}

static float setter_distance (void)
{
    return hypotf(m.pos[0] - machine_model->setter_x, machine_model->moving_table ? 0.0f : m.pos[1] - machine_model->setter_y);
}

static bool over_table (void)
{
    return m.pos[0] >= machine_model->table_x[0] && m.pos[0] <= machine_model->table_x[1];
}

static int tool_in (int place)
{
    for(int i = 0; i < N_MACHINE_TOOLS; i++) {
        if(m.tool_at[i] == place)
            return i;
    }

    return -1;
}

static float rect2d (float x, float y, float cx, float cy, float w, float d)
{
    float dx = fabsf(x - cx) - w / 2.0f, dy = fabsf(y - cy) - d / 2.0f;

    return dx > 0.0f && dy > 0.0f ? hypotf(dx, dy) : fmaxf(dx, dy);
}

static float circle2d (float x, float y, float cx, float cy, float d)
{
    return hypotf(x - cx, y - cy) - d / 2.0f;
}

// Intersection of two shapes at a right angle to each other
static float both (float a, float b)
{
    return a > 0.0f && b > 0.0f ? hypotf(a, b) : fmaxf(a, b);
}

// Distance from the surface of the fixture plate, negative inside
static float fixture_distance (float mx, float my, float z)
{
    float px = mx - m.fixture_x, py = my - m.fixture_y;
    float x = px * cos_a + py * sin_a, y = py * cos_a - px * sin_a;

    float plate = both(rect2d(x, y, 0.0f, 0.0f, FIXTURE_W, FIXTURE_D), fmaxf(z - FIXTURE_H, -z));
    float floor_ = FIXTURE_H - FEATURE_DEPTH;
    float pockets = fminf(circle2d(x, y, ROUND_X, POCKET_Y, ROUND_D), rect2d(x, y, SQUARE_X, POCKET_Y, SQUARE_W, SQUARE_W));

    // A pocket is open at the top, and is cut out of the plate
    float cut = fmaxf(pockets, floor_ - z);
    float d = both(plate, -cut);

    float bosses = fminf(circle2d(x, y, ROUND_X, BOSS_Y, ROUND_D), rect2d(x, y, SQUARE_X, BOSS_Y, SQUARE_W, SQUARE_W));

    return fminf(d, both(bosses, fmaxf(z - FIXTURE_H - FEATURE_H, FIXTURE_H - 1.0f - z)));
}

static float tip_height (void)
{
    return NOSE_HEIGHT + m.pos[2] - (m.tool >= 0 ? machine_tools[m.tool].length : 0.0f);
}

// Depth of the deflection of the stylus, or a negative value when nothing touches
static float probe_contact (void)
{
    float r = machine_tools[m.tool].diameter / 2.0f, tip = tip_height(), depth;

    depth = r - fixture_distance(m.pos[0], m.pos[1], tip + r);
    if(over_table())
        depth = fmaxf(depth, -tip);

    // The stem, 0.4 mm thinner than the ball
    for(float h = 5.0f; h <= 20.0f; h += 5.0f)
        depth = fmaxf(depth, r - 0.2f - fixture_distance(m.pos[0], m.pos[1], tip + h));

    if(setter_distance() < SETTER_RADIUS + r)
        depth = fmaxf(depth, machine_model->setter_height - tip);

    return depth;
}

static bool setter_contact (void)
{
    float r = m.tool >= 0 ? machine_tools[m.tool].diameter / 2.0f : 15.0f;

    return tip_height() <= machine_model->setter_height && setter_distance() < SETTER_RADIUS + r;
}

// ===========================================================================
// CONTROLLER INPUTS
// ===========================================================================

static bool sense (machine_sensor_t sensor, bool on)
{
    return (m.sensor[sensor] = m.forced[sensor] == -1 ? on : m.forced[sensor] == 1);
}

static void update_limits (void)
{
    uint16_t pins = 0;

    for(int i = 0; i < M_AXES; i++) {
        float margin = switch_on[i] ? SWITCH_HYSTERESIS : 0.0f;
        switch_on[i] = m.pos[i] >= machine_model->switch_max - margin || m.pos[i] <= -machine_model->travel[i] - machine_model->switch_min + margin;
        if(sense((machine_sensor_t)(Sensor_LimitX + i), switch_on[i]))
            pins |= 1 << i;
    }

    if(gpio[LIMITS_PORT0].state.value != pins)
        mcu_gpio_in(&gpio[LIMITS_PORT0], pins, AXES_BITMASK);
}

static void update_probe (void)
{
    bool is_probe = m.tool >= 0 && machine_tools[m.tool].kind == ToolKind_Probe;
    bool probe = sense(Sensor_Probe, is_probe && m.probe_link && probe_contact() >= 0.0f);
    bool setter = sense(Sensor_Toolsetter, setter_contact());

    // The receiver of the probe and the toolsetter share one input. The receiver
    // only reports a lost connection for a probe that is in use
    uint16_t pins = (probe || setter ? PROBE_BIT : 0) | (is_probe && !m.probe_link ? 0 : PROBE_CONNECTED_BIT);

    if((gpio[PROBE_PORT].state.value & PROBE_MASK) != pins)
        mcu_gpio_in(&gpio[PROBE_PORT], pins, PROBE_MASK);
}

// The simulator's driver leaves the limit interrupts of the axes that are homed
// enabled. With hard limits on, the home switch would end the homing cycle
static void limits_enable (bool on, axes_signals_t homing_cycle)
{
    limits_enable_(on, homing_cycle);
    if(on)
        gpio[LIMITS_PORT0].irq_mask.mask = AXES_BITMASK & ~homing_cycle.mask;
}

// The interrupts of the simulator run in another thread than grbl, which can
// see the reset of a hard limit before the alarm is set, and then reports a
// wrong alarm. A task runs in the thread of grbl, so it sees both.
static void limits_task (void *data)
{
    limits_interrupt(hal.limits.get_state());
}

static void on_limits_interrupt (limit_signals_t state)
{
    if(limit_signals_merge(state).value)
        task_add_immediate(limits_task, NULL);
}

bool machine_aux_in (uint8_t port)
{
    switch(port) {
        case AUX_IN_DRAWBAR: return m.sensor[Sensor_DrawbarClosed];
        case AUX_IN_TOOL:    return m.sensor[Sensor_ToolPresent];
        case AUX_IN_BUTTON:  return !m.button;
        default:             return false;
    }
}

void machine_aux_out (uint8_t port, bool on)
{
    aux_out[port] = on;
}

// ===========================================================================
// MOTION
// ===========================================================================

static void on_pulse_start (stepper_t *stepper)
{
    static uint8_t stalled = 0;

    pulse_start(stepper);

    if(stepper->step_out.bits & 0b111) {

        uint8_t negative = stepper->dir_out.bits ^ settings.steppers.dir_invert.bits;

        for(int i = 0; i < M_AXES; i++) {
            if(stepper->step_out.bits & (1 << i)) {
                int32_t next = steps[i] + (negative & (1 << i) ? -1 : 1);
                if(next < steps_min[i] || next > steps_max[i]) {
                    m.lost_steps++;
                    if(!(stalled & (1 << i)))
                        machine_event('c', "%c axis ran into its hard stop and is losing steps", 'X' + i);
                    stalled |= 1 << i;
                } else {
                    stalled &= ~(1 << i);
                    steps[i] = next;
                    m.pos[i] = (float)next / (float)steps_per_mm[i];
                }
            }
        }

        update_limits();
        update_probe();
    }
}

// ===========================================================================
// SPINDLE AND RACK
// ===========================================================================

static void on_set_state (spindle_ptrs_t *spindle, spindle_state_t state, float rpm)
{
    rpm_cmd = state.on ? (state.ccw ? -rpm : rpm) : 0.0f;
    spindle_set_state_(spindle, state, rpm);
}

static bool on_select (spindle_ptrs_t *spindle)
{
    if(spindle->set_state != on_set_state) {
        spindle_set_state_ = spindle->set_state;
        spindle->set_state = on_set_state;
    }

    return on_spindle_select == NULL || on_spindle_select(spindle);
}

// Reports a crash once, until it is over
static void crash (int id, bool on, const char *format, ...)
{
    static uint32_t active = 0;

    if(on && !(active & (1u << id))) {
        char text[LINE_SIZE];
        va_list args;
        va_start(args, format);
        vsnprintf(text, sizeof(text), format, args);
        va_end(args);
        machine_event('c', "%s", text);
    }

    active = on ? active | (1u << id) : active & ~(1u << id);
}

static void set_tool_place (int tool, int place)
{
    m.tool_at[tool] = place;
    m.tool = tool_in(TOOL_IN_SPINDLE);
}

static void update_spindle (void)
{
    static bool was_released = false;

    // Drawbar: a spring clamps, air releases
    float target = m.drawbar_cmd && m.air ? 1.0f : 0.0f;
    float step = 1.0f / DRAWBAR_STROKE_MS;
    m.drawbar = target > m.drawbar ? fminf(target, m.drawbar + step) : fmaxf(target, m.drawbar - step);

    // Spindle motor. rpm is read again so that overrides are followed
    spindle_ptrs_t *spindle = spindle_get(0);
    float rpm = rpm_cmd;
    if(rpm != 0.0f && spindle && spindle->param && spindle->param->rpm_overridden > 0.0f)
        rpm = copysignf(spindle->param->rpm_overridden, rpm);
    float ramp = SPINDLE_RAMP / 1000.0f;
    m.rpm = rpm > m.rpm ? fminf(rpm, m.rpm + ramp) : fmaxf(rpm, m.rpm - ramp);

    // The nearest pocket, and how the spindle is placed relative to it
    int p = 1;
    float dx, dy, dz;
    from_pocket(p, &dx, &dy, &dz);
    for(int i = 2; i <= machine_model->pockets; i++) {
        float x, y, z;
        from_pocket(i, &x, &y, &z);
        if(hypotf(y, z) < hypotf(dy, dz)) {
            p = i;
            dx = x;
            dy = y;
            dz = z;
        }
    }
    bool aligned = fabsf(dx) < 1.0f && fabsf(dy) < 1.0f;
    bool seated = aligned && fabsf(dz) < 1.0f;
    int in_pocket = tool_in(p);
    bool released = m.drawbar > 0.9f;

    // Order matters: a tool changes hands once, when the drawbar has moved
    if(released != was_released) {
        was_released = released;
        if(released && m.tool >= 0) {
            if(seated && in_pocket == -1) {
                machine_event('i', "T%d put into pocket %d", machine_tools[m.tool].id, p);
                set_tool_place(m.tool, p);
                in_pocket = tool_in(p);
            } else {
                m.tool_loose = true;
                memcpy(loose_pos, m.pos, sizeof(loose_pos));
                machine_event('i', "T%d is loose in the spindle: take it out, or close the drawbar", machine_tools[m.tool].id);
            }
        }
    }
    if(m.drawbar < 0.1f) {
        m.tool_loose = false;
        if(m.tool == -1 && seated && in_pocket >= 0) {
            machine_event('i', "T%d picked up from pocket %d", machine_tools[in_pocket].id, p);
            set_tool_place(in_pocket, TOOL_IN_SPINDLE);
            in_pocket = -1;
        }
    }
    if(m.tool_loose && hypotf(hypotf(m.pos[0] - loose_pos[0], m.pos[1] - loose_pos[1]), m.pos[2] - loose_pos[2]) > 1.0f) {
        machine_event('c', "T%d fell out: the machine moved with the drawbar open", machine_tools[m.tool].id);
        set_tool_place(m.tool, TOOL_IN_DRAWER);
        m.tool_loose = false;
    }

    // Tool present sensor: a switch in the spindle that the holder pushes, clamped
    // or not. So it is also on when the spindle is down on a tool in its pocket
    sense(Sensor_DrawbarClosed, m.drawbar < 0.5f);
    sense(Sensor_ToolPresent, m.tool >= 0 || (seated && in_pocket >= 0));

    // Things that must not happen
    int t = m.tool;
    float tip = tip_height(), nose = NOSE_HEIGHT + m.pos[2];
    int id = t >= 0 ? machine_tools[t].id : 0;
    float r = t >= 0 ? machine_tools[t].diameter / 2.0f : 25.0f;
    bool is_probe = t >= 0 && machine_tools[t].kind == ToolKind_Probe;

    crash(0, fabsf(m.rpm) > 50.0f && m.drawbar > 0.1f, "The drawbar opened with the spindle at %.0f rpm", fabsf(m.rpm));
    crash(1, t >= 0 && fabsf(dx) < 25.0f && fabsf(dy) < 20.0f && fabsf(dz) > 1.0f && dz < TAPER_LENGTH && dz > -TAPER_LENGTH,
            "The holder of T%d hit the fork of pocket %d: it only goes in and out sideways", id, p);
    crash(2, t >= 0 && in_pocket >= 0 && fabsf(dx) < 38.0f && fabsf(dy) < 38.0f && dz < TAPER_LENGTH,
            "T%d hit T%d, which is in pocket %d", id, in_pocket >= 0 ? machine_tools[in_pocket].id : 0, p);
    crash(3, t < 0 && in_pocket >= 0 && dz < TAPER_LENGTH - 1.0f && fabsf(dx) < 38.0f && fabsf(dy) < 38.0f && (!aligned || (!released && dz > 1.0f)),
            aligned ? "The spindle came down on T%d with the drawbar closed" : "The spindle hit T%d in its pocket", in_pocket >= 0 ? machine_tools[in_pocket].id : 0);
    crash(4, tip < 0.0f && over_table(), t >= 0 ? "T%d hit the table" : "The spindle hit the table", id);
    crash(5, setter_distance() < 20.0f + r && tip < machine_model->setter_height - SETTER_STROKE,
            "The toolsetter was pushed past its stroke");

    crash(9, machine_model->carousel && m.carousel.moving && (t >= 0 || in_pocket >= 0) && fabsf(dx) < 38.0f && fabsf(dy) < 38.0f && dz < TAPER_LENGTH,
            "The carousel moved with the spindle in it");

    float cx = m.pos[0], cy = m.pos[1];
    if(is_probe) {
        crash(6, probe_contact() > 3.0f, "The stylus of the probe was bent too far");
        crash(7, fabsf(m.rpm) > 0.0f, "The spindle was started with the probe in it");
    } else {
        bool hit = fixture_distance(cx, cy, tip) < 0.0f;
        for(int i = 0; i < 8 && !hit; i++)
            hit = fixture_distance(cx + r * cosf((float)i * (float)M_PI_4), cy + r * sinf((float)i * (float)M_PI_4), tip) < 0.0f;
        crash(6, hit && fabsf(m.rpm) < 50.0f, t >= 0 ? "T%d hit the fixture with the spindle stopped" : "The spindle hit the fixture", id);
        crash(7, false, "");
    }
    // The nose is 50 mm wide, whatever the tool is
    bool nose_hit = false;
    for(int i = 0; i < 8 && t >= 0 && !nose_hit; i++)
        nose_hit = fixture_distance(cx + 25.0f * cosf((float)i * (float)M_PI_4), cy + 25.0f * sinf((float)i * (float)M_PI_4), nose) < 0.0f;
    crash(8, nose_hit, "The spindle nose hit the fixture");
}

// ===========================================================================
// COMMANDS FROM THE PAGE
// ===========================================================================

static void set_angle (float angle)
{
    m.fixture_angle = fmaxf(-45.0f, fminf(45.0f, angle));
    cos_a = cosf(m.fixture_angle * (float)M_PI / 180.0f);
    sin_a = sinf(m.fixture_angle * (float)M_PI / 180.0f);
}

static void move_tool (int id, int place)
{
    int tool = -1;

    for(int i = 0; i < N_MACHINE_TOOLS; i++) {
        if(machine_tools[i].id == id)
            tool = i;
    }

    if(tool == -1 || place < TOOL_IN_SPINDLE || place > machine_model->pockets || m.tool_at[tool] == place)
        return;

    if((place == TOOL_IN_SPINDLE || m.tool_at[tool] == TOOL_IN_SPINDLE) && m.drawbar < 0.9f)
        machine_event('i', "Open the drawbar first");
    else if(place != TOOL_IN_DRAWER && tool_in(place) != -1)
        machine_event('i', "There is already a tool there");
    else {
        set_tool_place(tool, place);
        m.tool_loose = m.tool >= 0 && m.drawbar >= 0.1f;
        memcpy(loose_pos, m.pos, sizeof(loose_pos));
    }
}

// force <sensor> <-1|0|1>, button <0|1>, air <0|1>, link <0|1>,
// carousel <fault>, carousel reset, tool <id> <place>, fixture <x> <y> <angle>, control <hold|start|reset>
static void execute (const char *line)
{
    char word[16];
    int a, b;
    float x, y, angle;

    if(sscanf(line, "force %d %d", &a, &b) == 2 && a >= 0 && a < N_SENSORS && b >= -1 && b <= 1)
        m.forced[a] = (int8_t)b;
    else if(sscanf(line, "button %d", &a) == 1)
        m.button = a != 0;
    else if(sscanf(line, "air %d", &a) == 1)
        m.air = a != 0;
    else if(sscanf(line, "link %d", &a) == 1)
        m.probe_link = a != 0;
    else if(!strcmp(line, "carousel reset"))
        carousel_power_cycle(&m.carousel);
    else if(sscanf(line, "carousel %d", &a) == 1 && a >= 0 && a < N_CAROUSEL_FAULTS)
        m.carousel.fault = (carousel_fault_t)a;
    else if(sscanf(line, "tool %d %d", &a, &b) == 2)
        move_tool(a, b);
    else if(sscanf(line, "fixture %f %f %f", &x, &y, &angle) == 3 && isfinite(x) && isfinite(y) && isfinite(angle)) {
        m.fixture_x = fmaxf(machine_model->fixture_min[0], fminf(machine_model->fixture_max[0], x));
        m.fixture_y = fmaxf(machine_model->fixture_min[1], fminf(machine_model->fixture_max[1], y));
        set_angle(angle);
    } else if(sscanf(line, "control %15s", word) == 1) {
        control.bits = !strcmp(word, "hold") ? FEED_HOLD_BIT : !strcmp(word, "start") ? CYCLE_START_BIT : !strcmp(word, "reset") ? RESET_BIT : 0;
        control.ms = 50;
        mcu_gpio_in(&gpio[CONTROL_PORT], control.bits, CONTROL_MASK);
    }
}

void machine_command (const char *line)
{
    put_line(&commands, line);
}

bool machine_get_event (char *text, size_t size)
{
    return get_line(&events, text, size);
}

// ===========================================================================
// STATE
// ===========================================================================

static const char *state_name (void)
{
    static const struct { sys_state_t state; const char *name; } names[] = {
        { STATE_ESTOP, "EStop" }, { STATE_ALARM, "Alarm" }, { STATE_HOMING, "Home" }, { STATE_HOLD, "Hold" },
        { STATE_SAFETY_DOOR, "Door" }, { STATE_TOOL_CHANGE, "Tool" }, { STATE_CYCLE, "Run" }, { STATE_JOG, "Jog" },
        { STATE_CHECK_MODE, "Check" }, { STATE_SLEEP, "Sleep" }
    };
    sys_state_t state = state_get();

    for(size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if(state & names[i].state)
            return names[i].name;
    }

    return "Idle";
}

// 1 ms timer, on the simulator thread
static void on_timer (void)
{
    char line[LINE_SIZE];

    while(get_line(&commands, line, sizeof(line)))
        execute(line);

    if(control.ms && --control.ms == 0)
        mcu_gpio_in(&gpio[CONTROL_PORT], 0, CONTROL_MASK);

    m.drawbar_cmd = aux_out[AUX_OUT_DRAWBAR];
    m.air_seal = aux_out[AUX_OUT_AIR_SEAL];
    m.taper_air = aux_out[AUX_OUT_TAPER_AIR];
    m.setter_air = aux_out[AUX_OUT_SETTER_AIR];

    if(machine_model->carousel)
        carousel_tick(&m.carousel);
    update_spindle();
    update_limits();
    update_probe();

    if(state_get() == STATE_HOMING)
        m.lost_steps = 0;

    if(machine_on_tick)
        machine_on_tick();

    static uint32_t count = 0;
    if(++count % 8 == 0) {
        coolant_state_t coolant = hal.coolant.get_state();
        m.flood = coolant.flood;
        m.mist = coolant.mist;
        m.controller_tool = gc_state.tool ? (int)gc_state.tool->tool_id : 0;
        strcpy(m.state, state_name());
        pthread_mutex_lock(&lock);
        published = m;
        pthread_mutex_unlock(&lock);
    }
}

void machine_get_state (machine_state_t *state)
{
    pthread_mutex_lock(&lock);
    *state = published;
    pthread_mutex_unlock(&lock);
}

// The machine stays as it is when the simulator is stopped, like a real one
void machine_save (void)
{
    static char saved[1024] = "";
    machine_state_t s;
    char text[1024], temp[sizeof(state_file) + 4];

    machine_get_state(&s);
    int n = snprintf(text, sizeof(text), "axes %.4f %.4f %.4f\nfixture %.3f %.3f %.3f\n", s.pos[0], s.pos[1], s.pos[2], s.fixture_x, s.fixture_y, s.fixture_angle);
    if(machine_model->carousel)
        n += snprintf(text + n, sizeof(text) - (size_t)n, "carousel %.3f %.3f\n", s.carousel.slide, s.carousel.angle);
    for(int i = 0; i < N_MACHINE_TOOLS; i++)
        n += snprintf(text + n, sizeof(text) - (size_t)n, "tool %d %d\n", machine_tools[i].id, s.tool_at[i]);

    if(!strcmp(text, saved))
        return;

    snprintf(temp, sizeof(temp), "%s.new", state_file);
    FILE *file = fopen(temp, "w");
    if(file) {
        bool ok = fputs(text, file) >= 0;
        if(fclose(file) == 0 && ok && rename(temp, state_file) == 0)
            strcpy(saved, text);
    }
}

static void load (void)
{
    float pos[M_AXES];
    float x, y, z;
    int id, place;
    char line[80];

    memcpy(pos, machine_model->start, sizeof(pos));
    m.fixture_x = machine_model->fixture_x;
    m.fixture_y = machine_model->fixture_y;
    for(int i = 0; i < N_MACHINE_TOOLS; i++)
        m.tool_at[i] = machine_model->pocket[i];

    FILE *file = fopen(state_file, "r");
    if(file) {
        while(fgets(line, sizeof(line), file)) {
            if(sscanf(line, "axes %f %f %f", &x, &y, &z) == 3) {
                pos[0] = x; pos[1] = y; pos[2] = z;
            } else if(sscanf(line, "fixture %f %f %f", &x, &y, &z) == 3) {
                m.fixture_x = x; m.fixture_y = y;
                set_angle(z);
            } else if(sscanf(line, "carousel %f %f", &x, &y) == 2) {
                m.carousel.slide = x;
                m.carousel.angle = y;
            } else if(sscanf(line, "tool %d %d", &id, &place) == 2) {
                for(int i = 0; i < N_MACHINE_TOOLS; i++) {
                    if(machine_tools[i].id == id && place >= TOOL_IN_SPINDLE && place <= machine_model->pockets)
                        m.tool_at[i] = place;
                }
            }
        }
        fclose(file);
    }

    for(int i = 0; i < M_AXES; i++) {
        steps_max[i] = (int32_t)((machine_model->switch_max + HARD_STOP) * (float)steps_per_mm[i]);
        steps_min[i] = (int32_t)(-(machine_model->travel[i] + machine_model->switch_min + HARD_STOP) * (float)steps_per_mm[i]);
        steps[i] = (int32_t)lroundf(pos[i] * (float)steps_per_mm[i]);
        steps[i] = steps[i] < steps_min[i] ? steps_min[i] : steps[i] > steps_max[i] ? steps_max[i] : steps[i];
        m.pos[i] = (float)steps[i] / (float)steps_per_mm[i];
    }

    m.tool = tool_in(TOOL_IN_SPINDLE);
}

void machine_init (const char *file)
{
    snprintf(state_file, sizeof(state_file), "%s", file);

    memset(m.forced, -1, sizeof(m.forced));
    m.air = m.probe_link = true;
    load();
    if(machine_model->carousel)
        carousel_power_cycle(&m.carousel);

    pulse_start = hal.stepper.pulse_start;
    hal.stepper.pulse_start = on_pulse_start;

    limits_enable_ = hal.limits.enable;
    hal.limits.enable = limits_enable;
    limits_interrupt = hal.limits.interrupt_callback;
    hal.limits.interrupt_callback = on_limits_interrupt;

    on_spindle_select = grbl.on_spindle_select;
    grbl.on_spindle_select = on_select;

    update_spindle();
    published = m;

    timer[1].load = F_CPU / 1000;
    timer[1].irq_enable = true;
    mcu_register_irq_handler(on_timer, Timer1_IRQ);
    mcu_timer_enable(1, true);
}
