/*
  mpg_port.h - second serial port on a TCP socket, for a MPG/pendant

  Part of grblHAL Simulator

  grblHAL is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  grblHAL is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with grblHAL. If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef _MPG_PORT_H_
#define _MPG_PORT_H_

#include "grbl/stream.h"

// Installs the interrupt handler and returns the stream to register with the core.
const io_stream_t *mpg_port_init (void);

#endif
