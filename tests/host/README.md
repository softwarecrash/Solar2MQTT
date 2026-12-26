# Host regression tests

Run `node tests/host/run.cjs all` with Node.js 24, a C++17 compiler in `CXX`, and ArduinoJson 7.4.3 in `ARDUINOJSON_INCLUDE`. Assertions are always enabled.

Use a current native GCC or Clang toolchain, not the ESP32 cross-compiler or
PlatformIO's legacy MinGW GCC 5.1. The latter accepts `-std=c++17` but cannot
compile the C++17 initializer syntax used by the production MQTT code.
On Windows, set `CXX` to the full path of `clang++.exe` or `g++.exe` and add its
`bin` directory to `PATH` so the test executables can load the compiler's runtime
DLLs. The firmware compiler does not need to be changed.

Portable groups: `pi-transport`, `pi-queries`, `powmr-pv2`, `pv-total`, `qpigs2`, `pv2-polling`, `ha-discovery`, `status-led`, `modbus-blocks`, `modbus`.

`modbus` includes the serial-response regressions contributed in PR #46:
confirmed Aninerel profile selection, generic/unidentified SMG fallback,
one-time identification retry, malformed/short/delayed replies and PowMr recovery.

`modbus-blocks` compiles the production Modbus parser and SMG tables to check
signed battery current, SUB, complete-block updates, failed/short replies,
retry behavior and unchanged single-register polling.

The existing production code is compiled by each regression. UART, clock, HTTP, RTOS or flash adapters replace the host-unavailable interfaces only where needed. Fault cases are deliberately modified fixtures, not additional claimed hardware measurements.

CI also builds wemos_d1_mini32, esp32c3_supermini, esp32s3_supermini, waveshare_esp32_s3_eth and m5stack_atom_lite.

## Modbus profiles and replies

Run `node tests/host/run.cjs modbus` to exercise the production Modbus poller
and ModbusMaster with a simulated serial port and clock. The cases cover signed
SMG battery current, the confirmed Aninerel profile and its identification retry,
invalid and delayed replies, and recovery of PowMr PV2 readings and settings.
The current cases include the reported discharge examples from PR #44 and an
inferred `0xFFE4` (-2.8 A) case for Issue #49 on a generic SMG device. Device
replies and faults are simulated. The raw capture for Issue #49 is still pending.

## Home Assistant discovery switch

`node tests/host/run_ha_discovery.cjs` replays the production MQTT reconnect,
polling, discovery dispatch and cleanup callback paths with a recording transport.
It checks that disabled discovery sends neither configurations nor empty retained
HA messages, including manual requests, queued work, reconnects and in-flight
cleanup replies. Enabled discovery must still publish and clean up normally.
This suite is also included in `node tests/host/run.cjs all` and `portable`.

Firmware-update coverage checks the update discovery schema/template, periodic
checks without automatic installs, explicit command handling, stale-command
rejection after reconnect, progress/error attributes, non-retained state refresh,
disabled discovery and timer wrap. `node tests/host/run_github_ota.cjs` separately
exercises the actual GitHub updater, board asset selection, retry/concurrency
guards, shared status snapshots and restart handling.

## Status LED backends

`node tests/host/run_status_led.cjs` compiles the production status LED service
with PWM and addressable backends. It checks pulse mapping, brightness, disabling,
pin changes, RMT initialization failure and release, frame deduplication, and a
five-second simulated pulse cycle. GPIO/RMT functions and task timing are mocked;
frame counts are scheduling checks, not hardware CPU or heap measurements.
