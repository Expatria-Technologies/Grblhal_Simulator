# FlexiHAL with the ATC plugin

Builds the simulator with [flexihal_atc](https://github.com/Expatria-Technologies/flexihal_atc)
and the ATCi keepout plugin, to test senders against the real plugin code. Linux only (WSL works too).

```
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

`demo.nc` on the SD card is a first job with three tools. Its zero is already set.
Any other sender can connect to `ws://localhost:8080`.

| Option | |
| --- | --- |
| `--data <folder>` | Where the settings, the SD card and the places of the tools are kept. `machine` by default |
| `--reset` | Start again with a new machine |
| `--sender <folder>` | Use the `flexisender.html` in this folder |
| `--public` | Accept connections from other computers. Without it only this computer can connect |

CMake downloads the published FlexiSender. To test a change of it, use `--sender`, or
`-DFLEXISENDER_DIR=<clone of FlexiSender>` for the first cmake command.

### The machine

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
| In 6 | Tool present: low when the drawbar closed without a tool |
| In 5 | Drawbar closed |

The machine only follows the step and direction pulses, the outputs and the spindle speed, and only
answers with its inputs. So it can be somewhere else than the controller thinks, as in reality:
after a restart, or after it ran into a hard stop. The SD card has the real `tc.macro`, `ts.macro`, `P392`, `P393` and
`P394` of the plugin. `P200`, `P390` and `P391` in [machine/sd](machine/sd) are made for this rack.

Home the machine before a tool change: `P390` and `P391` refuse it otherwise (error 253). A machine folder
that already exists keeps its old macros, start it once with `--reset` to get the new ones.

### What to try

- **Homing**: the machine starts unlocked and can jog without homing, up to the limit switches. `$22=15` makes homing required after a start, `$X` is then refused with error 46. Also try a switch that is stuck on or off, under Sensors. The other end of X and Y trips the hard limit with `$20=0`.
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
- There is no FTP and no Modbus.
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

## How it works

`flexihal_board.c` adds the aux ports and starts the plugins in the order of a real board, with the
SD card mounted last. The files of the simulator are not changed, so upstream can be merged.
The commits of the plugins are pinned as submodules, update them together with `src/grbl`.

The virtual machine is in [machine](machine):

- `machine.h`, `machine.c`: sizes, tools and physics
- `web.c`: HTTP and WebSocket server, for the page and for the sender
- `main.c`: the options. A new machine is set up by running `setup.nc` once
- `web`: the 3D page. `altmill.js` draws the body of the machine after the [AltMill](https://sienci.com) by Sienci Labs, whose CAD is published under CC BY-SA. It is drawn from pictures, is not their CAD and does not have its size: the travels are those of `machine.h`
- `preview`: a recorded run in the same 3D view, without the simulator. `.github/workflows/preview.yml` publishes it on GitHub Pages

Three things of the core and the simulator got in the way. They are worked around from outside with
the linker's `--wrap` and by wrapping HAL functions, see the comments in the code:

- `$N0=G65P200` was refused with a random error, as `strtok()` is used for the startup line and, while that
  runs, for the path of the macro.
- YMODEM uploads were refused, as `fs_posix.c` returns the number of items and not of bytes.
- Hard limits could trip during homing, and reported the wrong alarm.
