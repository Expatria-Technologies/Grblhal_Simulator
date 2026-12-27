/*
  carousel.c - simulates the PicoHAL of the carousel, see carousel.h

  It answers like https://github.com/Expatria-Technologies/grblhal_nmbs_plugin:
  a number written to register 1 runs <number>.gcode, coil 0 reads alarm and
  coil 1 idle. The moves are those of picohal_macros in flexihal_atc:

    1         $H: closes and goes to pocket 1
    98        closes, waits 1 s and homes
    99        opens
    101..114  opens and turns to the pocket, both at once

  As on the PicoHAL a number that is written while it is not idle, or that has
  no file, gets a normal answer and is ignored. In an alarm it is not idle, and
  only a reset helps.
*/

#include <math.h>
#include <stdatomic.h>

#include "driver.h"
#include "carousel.h"

#include "grbl/hal.h"
#include "grbl/modbus.h"
#include "grbl/protocol.h"

#define ADDRESS        3
#define REG_MACRO      1
#define N_SYSTEM_COILS 8

// Modbus RTU of the controller at 19200 baud, with the default settings
#define TRANSFER_MS    15
#define RX_TIMEOUT_MS  50

#define POCKET_ANGLE   (360.0f / CAROUSEL_POCKETS)
// Timed in a video of the machine: 3 s for the slide, and half a second from one
// pocket to the next. A longer turn may be faster on the real one
#define TURN_SPEED     52.0f // degrees per second
#define SLIDE_MS       3000.0f
#define HOMING_MS      600    // switches, after the move to them
#define DWELL_MS       1000   // g4p1 in 98.gcode
#define LATE_BUSY_MS   300

static atomic_int written = -1;                   // register 1, -1: nothing new
static atomic_bool coil_idle = true, coil_alarm;  // as read by the controller
static atomic_bool offline;

// Only the simulator thread uses these
static struct {
    enum { Step_None = 0, Step_Move, Step_Home, Step_HomeSwitch, Step_Dwell } step;
    bool closing;               // in 98: dwell and home after the move
    float slide, angle;         // target
    float slide_at0, angle_at0; // where its own zero is, wrong until it is homed
    uint32_t wait, late;
    bool stop;                  // the fault happens in this move
    float travelled;
} job;

// ===========================================================================
// MECHANICS
// ===========================================================================

static bool step_to (float *value, float target, float step)
{
    float d = target - *value;

    *value = fabsf(d) <= step ? target : *value + copysignf(step, d);

    return *value == target;
}

static void go (carousel_state_t *c, float slide, float angle)
{
    float target = job.slide_at0 + slide;

    job.step = Step_Move;
    job.slide = fmaxf(0.0f, fminf(1.0f, target));
    job.angle = job.angle_at0 + angle;
    job.travelled = 0.0f;
    if(job.slide != target)
        machine_event('c', "The carousel ran into the end of its slide: it was not homed");
}

static void home (void)
{
    job.step = Step_Home;
    job.slide = job.angle = job.travelled = 0.0f;
}

static void run (carousel_state_t *c, int number)
{
    if(!c->idle) {
        machine_event('i', "The carousel ignored command %d: it was %s", number, c->alarm ? "in alarm" : "still busy");
        return;
    }

    job.closing = false;
    if(number == 1)
        home();
    else if(number == 98) {
        go(c, 0.0f, c->angle - job.angle_at0);
        job.closing = true;
    } else if(number == 99)
        go(c, 1.0f, c->angle - job.angle_at0);
    else if(number > 100 && number <= 100 + CAROUSEL_POCKETS)
        go(c, 1.0f, (float)(number - 101) * POCKET_ANGLE);
    else {
        machine_event('i', "The carousel ignored command %d: there is no %d.gcode", number, number);
        return;
    }

    if(c->fault == CarouselFault_LateBusy)
        job.late = LATE_BUSY_MS;
    job.stop = c->fault == CarouselFault_Stuck || c->fault == CarouselFault_Alarm;
}

void carousel_tick (carousel_state_t *c)
{
    int number = atomic_exchange(&written, -1);

    if(number >= 0)
        run(c, number);

    float slide = c->slide, angle = c->angle;

    if(job.stop && job.travelled > 100.0f) { // ms, a move that is shorter gets it at the end

        if(c->fault == CarouselFault_Alarm) {
            machine_event('i', "The carousel went into alarm");
            c->alarm = true;
            c->homed = job.stop = false;
            c->fault = CarouselFault_None;
            job.step = Step_None;
        } else if(c->fault != CarouselFault_Stuck)
            job.stop = false; // released, goes on

    } else switch(job.step) {

        case Step_Move:
        case Step_Home:;
            bool there = step_to(&c->slide, job.slide, 1.0f / SLIDE_MS);
            there = step_to(&c->angle, job.angle, TURN_SPEED / 1000.0f) && there;
            job.travelled++;
            if(there && job.stop)
                job.travelled = 1000.0f;
            else if(there) {
                job.wait = job.step == Step_Home ? HOMING_MS : DWELL_MS;
                job.step = job.step == Step_Home ? Step_HomeSwitch : job.closing ? Step_Dwell : Step_None;
            }
            break;

        case Step_HomeSwitch:
            if(--job.wait == 0) {
                job.step = Step_None;
                job.slide_at0 = job.angle_at0 = 0.0f;
                c->homed = true;
            }
            break;

        case Step_Dwell:
            if(--job.wait == 0)
                home();
            break;

        default:
            break;
    }

    if(job.late)
        job.late--;

    c->moving = slide != c->slide || angle != c->angle;
    // grblHAL is idle in a dwell, so 98 reads idle before it homes
    c->idle = !c->alarm && (job.step == Step_None || job.step == Step_Dwell);

    atomic_store(&coil_alarm, c->alarm);
    atomic_store(&coil_idle, c->idle || job.late);
    atomic_store(&offline, c->fault == CarouselFault_NoReply);
}

// It takes the place where it is for closed and pocket 1
void carousel_power_cycle (carousel_state_t *c)
{
    job.step = Step_None;
    job.stop = false;
    job.late = 0;
    job.slide_at0 = c->slide;
    job.angle_at0 = c->angle;
    c->alarm = c->homed = c->moving = false;
    c->idle = true;
    c->fault = CarouselFault_None;
    atomic_store(&written, -1);
}

// ===========================================================================
// MODBUS
// ===========================================================================

// Changes the request into the reply
static modbus_exception_t reply (modbus_message_t *msg)
{
    uint8_t *adu = msg->adu;
    uint16_t address = modbus_read_u16(&adu[2]), value = modbus_read_u16(&adu[4]);

    switch(adu[1]) {

        case ModBus_ReadCoils:
        case ModBus_ReadDiscreteInputs:
            if(value == 0 || address + value > N_SYSTEM_COILS)
                return ModBus_IllegalDataAddress;
            uint8_t coils = (uint8_t)(atomic_load(&coil_alarm) | atomic_load(&coil_idle) << 1);
            adu[2] = 1;
            adu[3] = (uint8_t)((coils >> address) & ((1 << value) - 1));
            break;

        case ModBus_WriteRegisters:
            if(value != 1)
                return ModBus_IllegalDataAddress;
            value = modbus_read_u16(&adu[7]);
            // fall through
        case ModBus_WriteRegister:
            if(address != REG_MACRO)
                return ModBus_IllegalDataAddress;
            atomic_store(&written, value);
            break;

        default:
            return ModBus_IllegalFunction;
    }

    return ModBus_NoException;
}

// Not hal.delay_ms(): the motion that is still running needs new segments, the
// simulator stops the clock until it gets them
static void wait (uint32_t ms)
{
    uint32_t start = hal.get_elapsed_ticks();

    while(hal.get_elapsed_ticks() - start < ms && protocol_execute_realtime());
}

// Like the RTU driver: several tries, only the last one reports the failure
static bool send (modbus_message_t *msg, const modbus_callbacks_t *callbacks, bool block)
{
    for(uint_fast8_t tries = callbacks->retries + 1; tries && !sys.abort; tries--) {

        modbus_exception_t exception = ModBus_Timeout;

        if(msg->adu[0] == ADDRESS && !atomic_load(&offline)) {
            wait(TRANSFER_MS);
            modbus_message_t answer = *msg;
            if((exception = reply(&answer)) == ModBus_NoException) {
                if(callbacks->on_rx_packet)
                    callbacks->on_rx_packet(&answer);
                return true;
            }
        } else
            wait(RX_TIMEOUT_MS);

        if(tries > 1)
            wait(callbacks->retry_delay);
        else if(exception == ModBus_Timeout && callbacks->on_rx_timeout)
            callbacks->on_rx_timeout(exception, msg->context);
        else if(callbacks->on_rx_exception)
            callbacks->on_rx_exception(exception, msg->context);
    }

    return !block;
}

static bool is_up (void)
{
    return true;
}

static void flush_queue (void)
{
}

static void set_silence (const modbus_silence_timeout_t *timeout)
{
}

void carousel_init (void)
{
    static const modbus_api_t api = {
        .interface = Modbus_InterfaceRTU,
        .is_up = is_up,
        .flush_queue = flush_queue,
        .set_silence = set_silence,
        .send = send
    };

    modbus_register_api(&api);
}
