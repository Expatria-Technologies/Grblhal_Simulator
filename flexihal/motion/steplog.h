#pragma once
#include <stdbool.h>

// Write every step pulse to this file, for plot.py
bool steplog_open (const char *name);
void steplog_close (void);
