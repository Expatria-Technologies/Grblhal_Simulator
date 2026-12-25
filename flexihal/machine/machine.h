/*
  machine.h - the virtual CNC machine: a gantry router with limit switches, a
  tool rack, an ATC spindle, a toolsetter and a wireless touch probe

  All positions are machine coordinates in mm: 0 is the home position, at the
  right (X), the back (Y) and the top (Z). Heights are above the table. The browser page gets these values from the simulator, so this is the
  only place to change them. sd/P200.macro and setup.nc have to match.
*/

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define M_AXES 3

// Travel. The home switch is $27 further than 0, as homing sets 0 after the pull-off
#define TRAVEL_X 600.0f
#define TRAVEL_Y 400.0f
#define TRAVEL_Z 160.0f
#define HOME_SWITCH       2.0f
#define SWITCH_OVERTRAVEL 3.0f // the far switch trips this much after the travel
#define HARD_STOP         3.0f // the axis stalls this much after a switch
#define SWITCH_HYSTERESIS 0.1f

// Motors: steps per mm. $100-$102 have to be the same for the machine to move as told
#define STEPS_X 200
#define STEPS_Y 200
#define STEPS_Z 400

#define NOSE_HEIGHT 200.0f // spindle nose above the table at Z0

// Tool rack at the left end. The forks are open towards X+
#define N_POCKETS     8
#define RACK_X        -580.0f
#define RACK_Y        -45.0f // pocket 1
#define RACK_PITCH    -45.0f
#define RACK_Z        -130.0f // Z with a tool seated in the fork
#define TAPER_LENGTH  40.0f

#define SETTER_X      -45.0f
#define SETTER_Y      -350.0f
#define SETTER_HEIGHT 50.0f
#define SETTER_RADIUS 8.0f
#define SETTER_STROKE 5.0f

// Fixture plate for the probing routines, positions are from its centre
#define FIXTURE_X      -290.0f
#define FIXTURE_Y      -200.0f
#define FIXTURE_W      200.0f
#define FIXTURE_D      160.0f
#define FIXTURE_H      25.0f
#define FEATURE_H      12.0f // height of the bosses
#define FEATURE_DEPTH  15.0f // depth of the pockets
#define ROUND_D        25.0f
#define SQUARE_W       50.0f
#define ROUND_X        -50.0f
#define SQUARE_X       45.0f
#define BOSS_Y         38.0f
#define POCKET_Y       -38.0f

#define DRAWBAR_STROKE_MS 200
#define SPINDLE_RAMP      8000.0f // rpm per second

typedef enum { ToolKind_Endmill = 0, ToolKind_Ball, ToolKind_Vbit, ToolKind_Drill, ToolKind_Facemill, ToolKind_Probe } tool_kind_t;

typedef struct {
    int id;
    tool_kind_t kind;
    float diameter;
    float length; // from the spindle nose to the tip
    int pocket;   // where it is on a new machine, 0: in the drawer
    const char *name;
} machine_tool_t;

#define N_MACHINE_TOOLS 12
extern const machine_tool_t machine_tools[N_MACHINE_TOOLS];

// Where a tool is: 1..N_POCKETS in the rack or one of these
#define TOOL_IN_DRAWER  0
#define TOOL_IN_SPINDLE -1

// Inputs to the controller that can be forced from the page
typedef enum {
    Sensor_LimitX = 0, Sensor_LimitY, Sensor_LimitZ,
    Sensor_Probe, Sensor_Toolsetter, Sensor_DrawbarClosed, Sensor_ToolPresent,
    N_SENSORS
} machine_sensor_t;

typedef struct {
    float pos[M_AXES];
    int tool_at[N_MACHINE_TOOLS];
    int tool;              // index of the tool in the spindle, -1: none
    bool tool_loose;
    bool sensor[N_SENSORS];
    int8_t forced[N_SENSORS]; // -1: not forced
    float drawbar;         // 0: clamped .. 1: released
    bool drawbar_cmd, air, button, probe_link, air_seal, taper_air, setter_air, flood, mist;
    float rpm;             // actual, negative: CCW
    float fixture_x, fixture_y, fixture_angle;
    uint32_t lost_steps;
    int controller_tool;
    char state[8];
} machine_state_t;

// Digital I/O as wired to the FlexiHAL
#define AUX_OUT_SETTER_AIR 0
#define AUX_OUT_TAPER_AIR  5
#define AUX_OUT_AIR_SEAL   6
#define AUX_OUT_DRAWBAR    7
#define AUX_IN_DRAWBAR     5 // high: closed
#define AUX_IN_TOOL        6 // low: the drawbar went past the clamping position because there is no tool
#define AUX_IN_BUTTON      7 // low: pressed

extern bool machine_enabled;

void machine_init (const char *state_file); // called by the grbl thread at startup, after the drivers and plugins
bool machine_aux_in (uint8_t port);
void machine_aux_out (uint8_t port, bool on);

// Any thread
void machine_get_state (machine_state_t *state);
void machine_command (const char *line);       // from the page, see machine.c
bool machine_get_event (char *text, size_t size);
void machine_save (void);

// Called every ms on the simulator thread, in interrupt context
extern void (*machine_on_tick)(void);
