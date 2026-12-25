/*
  flexihal_board.c - what the grblHAL Simulator lacks to run flexihal_atc:
  aux I/O ports, and the plugins started in the order of a FlexiHAL.

  The simulator has no hook for plugins. Its board_init() mounts the directory
  of the -d option, which the linker redirects here (--wrap=fs_posix_mount).
*/

#include <stdio.h>
#include <string.h>

#include "driver.h"

#include "grbl/hal.h"
#include "grbl/ioports.h"

#define N_AUX 8

extern void tooltable_init (void);
extern void atc_init (void);
extern void atci_init (void);
extern bool __real_fs_posix_mount (const char *path, const char *dir);

static xbar_t aux_in[N_AUX], aux_out[N_AUX];
static bool out_state[N_AUX];

static const char *mount_path, *mount_dir;
static driver_setup_ptr driver_setup;

static void digital_out (uint8_t port, bool on)
{
    if(port < N_AUX)
        out_state[port] = on;
}

static float digital_out_state (xbar_t *pin)
{
    return pin->id < N_AUX ? (float)out_state[pin->id] : -1.0f;
}

// All inputs read low, as if nothing was wired
static int32_t wait_on_input (uint8_t port, wait_mode_t wait_mode, float timeout)
{
    return port < N_AUX && wait_mode == WaitMode_Immediate ? 0 : -1;
}

static float digital_in_state (xbar_t *pin)
{
    return 0.0f;
}

static xbar_t *get_pin_info (io_port_direction_t dir, uint8_t port)
{
    return port < N_AUX ? (dir == Port_Input ? &aux_in[port] : &aux_out[port]) : NULL;
}

static void set_pin_description (io_port_direction_t dir, uint8_t port, const char *s)
{
    if(port < N_AUX)
        get_pin_info(dir, port)->description = s;
}

static void add_aux_ports (void)
{
    static io_ports_data_t ports = {
        .in.n_ports = N_AUX,
        .out.n_ports = N_AUX
    };

    for(uint8_t i = 0; i < N_AUX; i++) {
        aux_in[i] = (xbar_t){
            .id = i, .pin = i,
            .function = (pin_function_t)(Input_Aux0 + i),
            .group = PinGroup_AuxInput,
            .cap.input = On, .mode.input = On,
            .get_value = digital_in_state
        };
        aux_out[i] = (xbar_t){
            .id = i, .pin = i,
            .function = (pin_function_t)(Output_Aux0 + i),
            .group = PinGroup_AuxOutput,
            .cap.output = On, .mode.output = On,
            .get_value = digital_out_state
        };
    }

    io_digital_t digital = {
        .ports = &ports,
        .digital_out = digital_out,
        .wait_on_input = wait_on_input,
        .set_pin_description = set_pin_description,
        .get_pin_info = get_pin_info
    };

    ioports_add_digital(&digital);
}

// The SD card is mounted once the plugins are up and the settings are loaded,
// like sdcard_early_mount() does: tc.macro is attached last.
static bool on_driver_setup (settings_t *settings)
{
    bool ok = driver_setup(settings);

    if(!__real_fs_posix_mount(mount_path, mount_dir))
        fprintf(stderr, "No such directory: %s\n", mount_dir);

    return ok;
}

// Called by driver_init(), after fs_stream_init(). Same order as grbl/plugins_init.h
bool __wrap_fs_posix_mount (const char *path, const char *dir)
{
    mount_path = path;
    mount_dir = dir;

    add_aux_ports();

    tooltable_init();
    atc_init();
    atci_init();

    driver_setup = hal.driver_setup;
    hal.driver_setup = on_driver_setup;

    return true;
}
