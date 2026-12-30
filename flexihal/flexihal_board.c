/*
  flexihal_board.c - what the grblHAL Simulator lacks to run flexihal_atc:
  aux I/O ports, and the plugins started in the order of a FlexiHAL. With --web
  the ports are wired to the virtual machine, see machine/machine.h.

  The simulator has no hook for plugins. Its board_init() mounts the directory
  of the -d option, which the linker redirects here (--wrap=fs_posix_mount).
*/

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <stdatomic.h>

#include "driver.h"
#include "platform.h"

#include "grbl/hal.h"
#include "grbl/ioports.h"
#include "grbl/protocol.h"
#include "grbl/vfs.h"

#include "machine/machine.h"
#include "machine/web.h"

#define N_AUX 8

extern void tooltable_init (void);
extern void atc_init (void);
extern void atci_init (void);
#if ENABLE_PATH_BLENDING
extern void path_blending_init (void);
#endif
extern void machine_keep_running (void);
extern char machine_state_file[];
extern bool __real_fs_posix_mount (const char *path, const char *dir);

static xbar_t aux_in[N_AUX], aux_out[N_AUX];
static bool out_state[N_AUX];

static const char *mount_path, *mount_dir;
static driver_setup_ptr driver_setup;

static void digital_out (uint8_t port, bool on)
{
    if(port < N_AUX) {
        out_state[port] = on;
        if(machine_enabled)
            machine_aux_out(port, on);
    }
}

static float digital_out_state (xbar_t *pin)
{
    return pin->id < N_AUX ? (float)out_state[pin->id] : -1.0f;
}

// Without the virtual machine all inputs read low, as if nothing was wired
static bool input_state (uint8_t port)
{
    return machine_enabled && machine_aux_in(port);
}

static int32_t wait_on_input (uint8_t port, wait_mode_t wait_mode, float timeout)
{
    if(port >= N_AUX)
        return -1;

    bool state = input_state(port), previous = state;

    if(wait_mode == WaitMode_Immediate)
        return state;

    for(uint32_t ms = (uint32_t)(timeout * 1000.0f) + 1; ms; ms--) {
        state = input_state(port);
        switch(wait_mode) {
            case WaitMode_Rise: if(state && !previous) return state; break;
            case WaitMode_Fall: if(!state && previous) return state; break;
            case WaitMode_High: if(state) return state; break;
            case WaitMode_Low:  if(!state) return state; break;
            default: return -1;
        }
        previous = state;
        if(!protocol_execute_realtime() || sys.abort)
            break;
        hal.delay_ms(1, NULL);
    }

    return -1;
}

static float digital_in_state (xbar_t *pin)
{
    return pin->id < N_AUX ? (float)input_state(pin->id) : -1.0f;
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

// The stepper interrupt runs on a thread of its own. On a real board it can not
// be halfway while the core stops the steppers and clears the segment buffer in
// st_reset(), here it could: it then saw an empty buffer and reported the end of
// a motion that had not started, so homing failed with ALARM:8 or hung. Stopping
// waits for the interrupt, and keeps it off until the next start.
static atomic_bool steppers_on = false, in_stepper_isr = false;
static _Thread_local bool is_stepper_isr = false;
static void (*stepper_isr)(void), (*stepper_wake_up)(void), (*stepper_go_idle)(bool clear_signals);

static void on_stepper_isr (void)
{
    is_stepper_isr = true;
    atomic_store(&in_stepper_isr, true);
    if(atomic_load(&steppers_on))
        stepper_isr();
    atomic_store(&in_stepper_isr, false);
    is_stepper_isr = false;
}

static void on_stepper_wake_up (void)
{
    atomic_store(&steppers_on, true);
    stepper_wake_up();
}

static void on_stepper_go_idle (bool clear_signals)
{
    // The interrupt itself stops the steppers at the end of a motion
    if(!is_stepper_isr) {
        atomic_store(&steppers_on, false);
        while(atomic_load(&in_stepper_isr))
            sim_yield();
    }
    stepper_go_idle(clear_signals);
}

static void guard_stepper_isr (void)
{
    stepper_isr = hal.stepper.interrupt_callback;
    hal.stepper.interrupt_callback = on_stepper_isr;
    stepper_wake_up = hal.stepper.wake_up;
    hal.stepper.wake_up = on_stepper_wake_up;
    stepper_go_idle = hal.stepper.go_idle;
    hal.stepper.go_idle = on_stepper_go_idle;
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

    guard_stepper_isr();
    add_aux_ports();

    tooltable_init();
    atc_init();
    atci_init();
#if ENABLE_PATH_BLENDING
    path_blending_init();
#endif

    // Also while a new machine is set up: $N0 is only stored when P200 can run
    if(machine_model->carousel)
        carousel_init();

    // After the plugins, so that the spindle is set through them first
    if(machine_enabled) {
        machine_init(machine_state_file);
        web_start();
        machine_keep_running();
    }

    driver_setup = hal.driver_setup;
    hal.driver_setup = on_driver_setup;

    return true;
}

// The core splits startup lines ($N0) at '|' with strtok() while it executes
// them, and opening a macro file uses strtok() for the path. The core then goes
// on in freed memory: $N0=G65P200 is refused, and a startup line that is already
// stored ends with a random error. One state per separator avoids that.
char *__wrap_strtok (char *s, const char *separators)
{
    static _Thread_local char *paths, *others;

    return strtok_r(s, separators, *separators == '/' ? &paths : &others);
}

// FatFS on a real board returns the number of bytes, fs_posix.c the number of
// items. YMODEM counts bytes, so without this every upload is refused.
size_t __real_vfs_read (void *buffer, size_t size, size_t count, vfs_file_t *file);
size_t __real_vfs_write (const void *buffer, size_t size, size_t count, vfs_file_t *file);

size_t __wrap_vfs_read (void *buffer, size_t size, size_t count, vfs_file_t *file)
{
    return __real_vfs_read(buffer, 1, size * count, file);
}

size_t __wrap_vfs_write (const void *buffer, size_t size, size_t count, vfs_file_t *file)
{
    return __real_vfs_write(buffer, 1, size * count, file);
}

// Names on the SD card of a real board are not case sensitive: G65 P201 opens
// P201.macro, and the plugin has it as p201.macro. Changes the name of a file in
// the root to that of the file that is there, one with the same case first.
void sd_file_name (char *name)
{
    struct dirent *entry;
    char *leaf = name + (*name == '/'), found[256] = "";
    DIR *dir;

    if(mount_dir == NULL || strchr(leaf, '/') || (dir = opendir(mount_dir)) == NULL)
        return;

    while((entry = readdir(dir))) {
        if(!strcasecmp(entry->d_name, leaf) && (*found == '\0' || !strcmp(entry->d_name, leaf)))
            strcpy(found, entry->d_name);
    }
    closedir(dir);

    if(*found)
        strcpy(leaf, found); // same length
}

vfs_file_t *__real_vfs_open (const char *filename, const char *mode);
int __real_vfs_stat (const char *filename, vfs_stat_t *st);

vfs_file_t *__wrap_vfs_open (const char *filename, const char *mode)
{
    char name[256];

    if(strlen(filename) >= sizeof(name))
        return NULL;
    sd_file_name(strcpy(name, filename));

    return __real_vfs_open(name, mode);
}

int __wrap_vfs_stat (const char *filename, vfs_stat_t *st)
{
    char name[256];

    if(strlen(filename) >= sizeof(name))
        return -1;
    sd_file_name(strcpy(name, filename));

    return __real_vfs_stat(name, st);
}

const char *__real_vfs_locate_file (const char *filename);

// Used by G65
const char *__wrap_vfs_locate_file (const char *filename)
{
    static char name[256];

    if(strlen(filename) >= sizeof(name))
        return NULL;
    sd_file_name(strcpy(name, filename));

    return __real_vfs_locate_file(name);
}
