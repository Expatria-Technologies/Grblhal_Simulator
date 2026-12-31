# FlexiHAL with the ATC plugin

Builds the simulator with [our core](https://github.com/Expatria-Technologies/core/tree/expatria-dev),
[flexihal_atc](https://github.com/Expatria-Technologies/flexihal_atc),
[path blending](https://github.com/Expatria-Technologies/grblhal_g64)
and the ATCi keepout plugin, to test senders against the code that runs on our boards. Linux only (WSL works too).

```
git submodule sync
git submodule update --init --recursive
cmake -S flexihal -B build-flexihal
cmake --build build-flexihal --target grblHAL_sim -j4
cd build-flexihal
```

There are two ways to run it:

- [A virtual machine](#the-virtual-machine) with limit switches, a tool rack and a probe, shown in 3D in a browser
- [Only the controller](#only-the-controller) on a raw telnet port, with macros that print what the real ones do

To try a change of the plugin, add `-DFLEXIHAL_ATC_DIR=<path to flexihal_atc>` to the first
cmake command.

## The virtual machine

```
./grblHAL_sim --web 8080
```

Then open two tabs:

- <http://localhost:8080/>: the machine in 3D
- <http://localhost:8080/sender/>: FlexiSender, with its WebSocket address already set. Press CONNECT, then HOME

![The virtual machine during a tool change](machine/screenshot.png)

There are two machines, each with its own folder for its settings and SD card:

- The AltMill, a router with a tool rack. It is the one above
- [The Bill Mill](#the-bill-mill), with a tool carousel on RS485: `./grblHAL_sim --web 8080 --machine billmill`

`demo.nc` on the SD card is a first job with three tools. Its zero is already set.
Any other sender can connect to `ws://localhost:8080`.

| Option | |
| --- | --- |
| `--machine <name>` | `altmill` or `billmill`. `altmill` by default |
| `--data <folder>` | Where the settings, the SD card and the places of the tools are kept. `machine` by default, or `billmill` for that machine |
| `--reset` | Start again with a new machine |
| `--sender <folder>` | Use the `flexisender.html` in this folder |
| `--steps <file>` | Write every step pulse to this file, to [plot the motion](#plotting-the-motion) |
| `--public` | Accept connections from other computers. Without it only this computer can connect |

CMake downloads the published FlexiSender. To test a change of it, use `--sender`, or
`-DFLEXISENDER_DIR=<clone of FlexiSender>` for the first cmake command.

### The AltMill

| | |
| --- | --- |
| Travel | X 600, Y 400, Z 160 mm. Home is at X+ Y+ Z+, so all positions are negative |
| Limit switches | On both ends of X and Y and at the top of Z, normally open. After a switch there is 3 mm to the hard stop |
| Rack | 8 pockets at the left. T1 to T6 in pockets 1 to 6, pocket 7 empty, the probe T99 in pocket 8 |
| Other tools | T10 to T14 in a drawer, to load by hand |
| Toolsetter | At G59.3, X-45 Y-350. It shares the probe input with the probe |
| Probe | T99, wireless, 2 mm tip |
| Fixture | A 200 × 160 mm plate with a round and a square boss, and a round and a square pocket. The sizes are the defaults of FlexiSender's PROBING tab: 25 mm and 50 mm. G54 is its front left top corner |

| Aux port | |
| --- | --- |
| Out 7, 6, 5 | Drawbar, air seal, taper air |
| Out 0 | Air of the toolsetter |
| In 7 | Drawbar button |
| In 6 | Tool present: high when a tool holder is all the way in the spindle, clamped or not |
| In 5 | Drawbar closed |

The machine only follows the step and direction pulses, the outputs and the spindle speed, and only
answers with its inputs. So it can be somewhere else than the controller thinks, as in reality:
after a restart, or after it ran into a hard stop. The SD card has the real `tc.macro`, `ts.macro`, `P392`, `P393` and
`P394` of the plugin. `P200`, `P390` and `P391` in [machine/sd](machine/sd) are made for this rack.

Home the machine before a tool change: `P390` and `P391` refuse it otherwise (error 253). A machine folder
that already exists keeps its old macros, start it once with `--reset` to get the new ones.

### The Bill Mill

![The Bill Mill during a tool change](machine/billmill/screenshot.png)

[See its tool changes](https://expatria-technologies.github.io/Grblhal_Simulator/billmill.html) in a browser, recorded, without building anything.

It runs all macros in `controller_macros` of the plugin as they are, `P200`, `p201`, `P390` and `P391` too. To test your
own, copy them to `billmill/sd` or upload them with the sender.

| | |
| --- | --- |
| Travel | X 620, Y 320, Z 160 mm. X homes at the left, away from the carousel, so home is X-618 Y-2 Z-2. Homing is required after a start (`$22=7`): until then jogs are refused, and `$X` too, with error 46. A machine folder made before this keeps `$22=3`: send `$22=7`, or start with `--reset`. Hard limits are off (`$21=0`), as the macros go to Z0, where the switch is. The table moves in Y. The carousel and the toolsetter are on the frame, so they are reached from any Y |
| Carousel | An upright wheel at the right end of X. T1 to T6, T10, T11 and T13 are in pockets 1 to 9, the probe T99 in pocket 14 |
| Other tools | T12 and T14 in a drawer, to load by hand |
| Toolsetter | At G59.3, X-140 |

The carousel is Modbus device 3 and answers `G65 P7` like a PicoHAL with the
[nanoMODBUS plugin](https://github.com/Expatria-Technologies/grblhal_nmbs_plugin) and the files in `picohal_macros`:

| Register 1 | |
| --- | --- |
| 1 | Home: to the back and to pocket 1 |
| 98 | Close: move to the back, then home |
| 99 | Open: move to the front, under the spindle |
| 101 to 114 | Open and turn to pocket 1 to 14 |

Coil 0 reads alarm and coil 1 idle. As on the PicoHAL, a number that is written while it is not idle is ignored
without an error, the log on the page tells when that happens. Its G-code, the RS485 line and the plugin itself are not simulated.

Faults under Carousel on the page: no reply, a move that never ends, an alarm, and a PicoHAL that reads idle too long.
The cover of the wheel can be hidden there too.

The frame and the table have the main dimensions of [the CAD](https://github.com/Expatria-Technologies/bootstrap-bill-mill),
and the positions at the carousel are those of `P200`. The time to open or close (3 s) and to turn by
one pocket (0.5 s) are from a video of the machine. Estimated are the travels, where X0 is on the frame, the toolsetter,
the diameter of the wheel and the length of its slide. Change them in `machine_models` in
`machine/machine.c`, `machine/carousel.c` and `machine/billmill/setup.nc`.

### Jerk control, G64 and the arc limit

Both machines are built with all three, which are off by default in the core:

| | |
| --- | --- |
| Jerk control | Always on for G-code moves. `$800` to `$802` are the jerk of X, Y and Z in mm/s³, set to 10 times the acceleration, an estimate. They do not follow a change of `$120` to `$122` |
| `G64 P0.05` | Rounds corners, up to 0.05 mm from the programmed path, until `G61`. The machine starts in `G61`, exact path, so a program has to ask for it. See the [plugin](https://github.com/Expatria-Technologies/grblhal_g64) |
| Arc limit | Always on, has no setting. The speed of `G2` and `G3` stays below √(acceleration × radius), e.g. 40 mm/s for a radius of 2 mm at 800 mm/s² |

A machine folder made before this has a jerk of 100 mm/s³, which is very slow. Send `$800=8000`, `$801=8000`, `$802=5000`
and `G4 P0` once, or start with `--reset`.

To compare with a build without one of them, add `-DENABLE_JERK_ACCELERATION=OFF`, `-DENABLE_PATH_BLENDING=OFF` or
`-DENABLE_ARC_RADIUS_LIMIT=OFF` to the first cmake command, with another folder after `-B`.

### Automatic tests

```
python3 flexihal/machine/test.py
```

Runs tool changes on new machines, with faults like no air, a missing tool, or a carousel that is stuck, in alarm or does
not reply. A test fails when the machine crashes, or when the wrong tool is in the spindle. `--macros <folder>` tests other
macros on the Bill Mill, `-v` shows what the controller reports, and the names of tests run only those. Tests marked `known`
show a problem of the macros or the plugin as they are now.

### What to try

- **Homing**: the AltMill starts unlocked and can jog without homing, up to the limit switches. `$22=15` makes homing required after a start, `$X` is then refused with error 46. The Bill Mill is set up this way. Also try a switch that is stuck on or off, under Sensors. The other end of X and Y trips the hard limit with `$20=0`.
- **Drawbar and tool detection**: a tool change without air, or with a tool taken out of its pocket under Tools.
  A sensor that is stuck. `M3` with the drawbar open, or the drawbar button while the spindle turns.
- **Loading by hand**: `T12 M6` waits. Press the drawbar button, choose Spindle for T12 under Tools, release the
  button and continue.
- **Probing**: `T99 M6`, then install the scripts in FlexiSender's PROBING tab. Move or turn the plate under Probing
  fixture and compare the result. Clear "Probe in radio range" to lose the connection.
- **Crashes**: the page tells when a tool hits the table, the plate or the rack, when the probe is bent too far or
  turned on, and when a tool falls out.

### Limits

- The probe touches the plate, the table and nothing else. Milling does not remove material.
- There is no FTP. Only the Bill Mill has Modbus.
- The simulator keeps one processor core busy.

## Only the controller

```
./grblHAL_sim -n -b /dev/null -d sd -p 2300      # raw telnet on port 2300
```

`sd` is the simulated SD card: the plugin's `test_macros` with its tool table, and the real `P392` and
`P393` (hand loading). Building again restores it. Without `-d`
the plugins are not started. Settings are kept in `EEPROM.DAT`, or the file given with `-e`.

There is no machine here:

- All 8 aux inputs read low, the 8 aux outputs do nothing, and there is no Modbus for `G65 P7`. This is why the
  test macros are used and not `controller_macros`.
- There are no limit switches. To home, use `$22=33` and `$44=0`, `$45=0`, `$46=0`: `$H` then only sets the position.
- There is no WebSocket or FTP.

## Plotting the motion

[motion/plot.py](motion/plot.py) plots position, velocity, acceleration and jerk of an axis over time. It runs
G-code on the simulator and works them out from the step pulses, so it shows what the motors get. Use it to test
the jerk control of the core, here next to a build without it:

```
cmake -S flexihal -B build-no-jerk -DENABLE_JERK_ACCELERATION=OFF
cmake --build build-no-jerk --target grblHAL_sim -j4
pip install numpy matplotlib

python3 flexihal/motion/plot.py --sim build-flexihal/grblHAL_sim --compare build-no-jerk/grblHAL_sim \
    --set 110=10000 --set 120=500 --set 800=5000 "G1 X50 F6000"
```

- The G-code can also be a file. `--overlay` draws all four in one chart, each at its own scale, `--from` and `--to` show a part of it.
- `$800` to `$802` are the jerk of X, Y and Z in mm/s³. The core does not
  use jerk control for jogs, homing and spindle synchronized moves.
- `plot.py` starts the controller without an SD card and so without the plugins: `G64` is refused there.
- To plot a job of the virtual machine, start it with `--steps steps.log` and use
  `plot.py --log steps.log --steps-per-mm 200` (`$100` of that machine).
- The core changes the speed every 1 ms. Velocity and acceleration are differences over 10 ms, as the rounding to
  whole steps hides shorter ones, and jerk is an average over 30 ms. So a short peak is higher in reality than in the plot.

## How it works

`flexihal_board.c` adds the aux ports and starts the plugins in the order of a real board, with the
SD card mounted last. The files of the simulator itself are not changed, so
[upstream](https://github.com/grblHAL/Simulator) can be merged.

The core in `src/grbl` is not the one of upstream but branch `expatria-dev` of
[Expatria-Technologies/core](https://github.com/Expatria-Technologies/core). Core updates come from there:
when a merge of upstream changes `src/grbl` or its URL in `.gitmodules`, keep ours. To take in a newer core:

```
git submodule update --remote src/grbl
```

The commits of the core and the plugins are pinned as submodules, update them together. This build has rotated
coordinate systems (`G10 L2 P1 R30`) turned on, as the board firmware has. They change how the work offsets are
stored, so start a machine folder made before that once with `--reset`.

The virtual machine is in [machine](machine):

- `machine.h`, `machine.c`: sizes, tools and physics
- `carousel.h`, `carousel.c`: the carousel of the Bill Mill and its Modbus replies
- `test.py`: the automatic tests
- `web.c`: HTTP and WebSocket server, for the page and for the sender
- `main.c`: the options. A new machine is set up by running `setup.nc` once
- `web`: the 3D page. `billmill.js` draws the Bill Mill after a photo and the main dimensions of [Bill the Bootstrap Mill](https://github.com/Expatria-Technologies/bootstrap-bill-mill) by Expatria Technologies (CERN-OHL-S-2.0), it is not their CAD. `altmill.js` draws the body of the machine after the [AltMill](https://sienci.com) by Sienci Labs, whose CAD is published under CC BY-SA. It is drawn from pictures, is not their CAD and does not have its size: the travels are those of `machine.h`
- `preview`: a recorded run in the same 3D view, without the simulator. `.github/workflows/preview.yml` publishes it on GitHub Pages as `index.html`, with the tool changes of the Bill Mill on `billmill.html`. `python3 flexihal/machine/preview/record.py` records those again, after a change of the macros or the motion

`motion` has the log of the step pulses (`steplog.c`, `--steps`) and `plot.py`, which plots it.

Five things of the core and the simulator got in the way. They are worked around from outside with
the linker's `--wrap` and by wrapping HAL functions, see the comments in the code:

- `$N0=G65P200` was refused with a random error, as `strtok()` is used for the startup line and, while that
  runs, for the path of the macro.
- YMODEM uploads were refused, as `fs_posix.c` returns the number of items and not of bytes.
- The stepper interrupt could be halfway while the core stopped the steppers, which can not happen on a board. Homing
  then failed at times with alarm 8.
- Hard limits could trip during homing, and reported the wrong alarm.
- `G65 P201` did not find `p201.macro`, as names on a FAT card are not case sensitive and those of Linux are.
