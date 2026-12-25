/*
  driver.h - in front of the simulator's own driver.h for the SD card plugin,
  to add YMODEM: FlexiSender uploads its probing scripts and macros with it
*/

#pragma once

#include_next "driver.h"

#undef FS_ENABLE
#define FS_ENABLE (FS_POSIX|FS_YMODEM)
