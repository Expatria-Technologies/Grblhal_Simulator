/*
  carousel.h - the tool carousel of the Bill Mill: a PicoHAL that runs the
  nanoMODBUS plugin as Modbus device 3, with a slide and a rotary axis
*/

#pragma once

#include <stdint.h>
#include <stdbool.h>

#define CAROUSEL_POCKETS 14

typedef enum {
    CarouselFault_None = 0,
    CarouselFault_NoReply,  // RS485 cable off, or no power
    CarouselFault_Stuck,    // stops in the next move, never reads idle
    CarouselFault_Alarm,    // alarm in the next move
    CarouselFault_LateBusy, // still reads idle for a while after a command
    N_CAROUSEL_FAULTS
} carousel_fault_t;

typedef struct {
    float slide;  // where it is, 0: closed .. 1: open
    float angle;  // degrees, pocket 1 at the spindle is 0
    bool moving, idle, alarm, homed;
    carousel_fault_t fault;
} carousel_state_t;

void carousel_init (void); // grbl thread, puts it on the Modbus of the controller

// Simulator thread
void carousel_tick (carousel_state_t *c); // every ms
void carousel_power_cycle (carousel_state_t *c);

// From machine.c: 'i' info, 'c' crash
void machine_event (char level, const char *format, ...);
