# FlexiHAL with the ATC plugin

Builds the simulator with [flexihal_atc](https://github.com/Expatria-Technologies/flexihal_atc)
and the ATCi keepout plugin, to test senders against the real plugin code. Linux only.

```
git submodule update --init --recursive
cmake -S flexihal -B build-flexihal
cmake --build build-flexihal --target grblHAL_sim -j4
cd build-flexihal
./grblHAL_sim -n -b /dev/null -d sd -p 2300      # raw telnet on port 2300
```

`sd` is the simulated SD card: the plugin's `test_macros` with its tool table, and the real `P392` and
`P393` (hand loading). Building again restores it. Without `-d`
the plugins are not started. Settings are kept in `EEPROM.DAT`, or the file given with `-e`.

To try a change of the plugin, add `-DFLEXIHAL_ATC_DIR=<path to flexihal_atc>` to the first
cmake command.

## What is not simulated

- The carousel, drawbar and toolsetter. All 8 aux inputs read low, the 8 aux outputs do
  nothing, and there is no Modbus for `G65 P7`. This is why the test macros are used and not
  `controller_macros`.
- Limit switches. To home, use `$22=33` and `$44=0`, `$45=0`, `$46=0`: `$H` then only sets the position.
- Networking (WebSocket, FTP).

## How it works

`flexihal_board.c` adds the aux ports and starts the plugins in the order of a real board, with the
SD card mounted last. The files of the simulator are not changed, so upstream can be merged.
The commits of the plugins are pinned as submodules, update them together with `src/grbl`.
