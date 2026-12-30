/*
  steplog.c - writes every step pulse with its simulated time to a file (--steps), see plot.py

  A line is "<time> <axes> <negative axes>": the time in ticks of F_CPU, and a bit per axis. This is what the
  motors get, after the planner, the stepper code of the core and AMASS.
  Taken from the step port with --wrap=mcu_gpio_set, so the simulator itself is not changed.
*/

#include <inttypes.h>
#include <stdio.h>

#include "steplog.h"
#include "driver.h"
#include "mcu.h"
#include "simulator.h"
#include "grbl/grbl.h"

static FILE *steps;

extern void __real_mcu_gpio_set (gpio_port_t *port, uint16_t pins, uint16_t mask);

void __wrap_mcu_gpio_set (gpio_port_t *port, uint16_t pins, uint16_t mask)
{
    __real_mcu_gpio_set(port, pins, mask);

    if(steps && port == &gpio[STEP_PORT0]) {
        unsigned axes = (pins ^ settings.steppers.step_invert.bits) & AXES_BITMASK;
        unsigned negative = (gpio[DIR_PORT].state.value ^ settings.steppers.dir_invert.bits) & AXES_BITMASK;
        if(axes)
            fprintf(steps, "%" PRIu64 " %u %u\n", (uint64_t)sim.masterclock, axes, negative);
    }
}

bool steplog_open (const char *name)
{
    if((steps = fopen(name, "w"))) {
        setvbuf(steps, NULL, _IOLBF, 0); // nothing is lost when the simulator is killed
        fprintf(steps, "# %lu ticks per second\n", (unsigned long)F_CPU);
    }

    return steps != NULL;
}

void steplog_close (void)
{
    if(steps) {
        fclose(steps);
        steps = NULL;
    }
}
