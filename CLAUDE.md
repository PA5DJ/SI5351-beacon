# SI5351 Beacon - CLAUDE.md

## Language
- Chat with PA5DJ in Dutch. Everything in the repository is English (code, comments, UI, docs, commits).

## What it is
Up to three CW beacons on CLK0..CLK2 of a Si5351A, driven by an Arduino Nano. Set up from the Windows program,
then stand-alone (EEPROM). Same construction as `..\SI5351` (SI5351 Toolkit).

- `firmware\` - Nano firmware, built ONLY by batch files: `build_firmware.bat` / `flash_firmware.bat` in the
  project root call avr-gcc / avrdude directly with the Arduino IDE's Nano flags. `firmware\ensure_avr_toolchain.bat`
  fetches the toolchain once into `%LOCALAPPDATA%\SI5351Toolkit\avr-toolchain` (shared with SI5351 Toolkit).
- `firmware\src\main.cpp`: no Si5351 library - the registers are written directly with Wire (AN619).
  PLL A integer x crystal, fractional multisynth per output; mark and space are precomputed register sets,
  keying writes only the differing bytes. One output above 112.5 MHz keys PLL B. Morse state machines run in
  the Timer1 ISR (1 kHz, no I2C there); the main loop's `service()` puts the key on the chip and is also called
  while serial output waits (`KeyedSerial out`) and between EEPROM bytes - never print with `Serial` directly.
- **Libraries live in the repository**: Arduino AVR core 1.8.6 (Nano variant, Wire, EEPROM) in `firmware\arduino`,
  System.IO.Ports .nupkg files in `packages\` with `nuget.config` (local source only). Tools are NOT in the repository.
- Serial is **38400 baud**, not 115200: on a 16 MHz Nano 115200 is 2.1 % off and the CH340 Nano dropped ~1 character
  per 60 lines (measured; 38400 and 250000: 0 of 150). Keep `SerialLink.Baud` and `Serial.begin` equal.
- RAM is the tight resource (~78 % static) and the **stack** is what runs out: a stack overflow resets the
  Nano in the middle of an answer (a `READY` line appears). Check with `MEM?` (free / never-touched bytes;
  keep >= ~100 untouched after `CFG?`, `STATUS?` and `WSPR` commands on 3 outputs). Keep strings in F() / PROGMEM;
  every function in a deep chain costs ~20 bytes (18 saved registers): avoid 64 bit division deep down,
  keep CW / WSPR locals in separate functions. `build_firmware.bat` shrinks the core buffers
  (`BUFFER_LENGTH` / `TWI_BUFFER_LENGTH` 10 - max 9 bytes per I2C write, `SERIAL_TX_BUFFER_SIZE` 16; Wire.h got an
  `#ifndef` for it). `TEXT` streams into the beacon text, the line buffer is only 48. Flash is ~98 % full.
- WSPR + GPS (firmware 1.1): GPS NMEA 9600 on D7 by an own software UART (PCINT + Timer2; never blocks
  interrupts, Timer1 ISR is ISR_NOBLOCK), PPS on D8. WSPR encoding in the Nano (checked against
  WSJT-X `wsprd`); tones with the best fraction per tone (`bestFrac`, 32 bit continued fraction).
- `src\SI5351Beacon\` - WinForms .NET 10, layout in code (no designer). `SerialLink` (one command at a time),
  `Model.cs` (`BeaconProfile`, CFG? parsing, `Freq` parsing), `Morse.cs` (same table and timing as the firmware),
  `BeaconPage` (one tab per output), `MainForm` (frame, reference / calibration, terminal),
  `Flasher.cs` (Intel HEX reader + STK500v1 bootloader flasher, own code - no avrdude) with `FlashForm`.
- When a firmware command changes, change `PROTOCOL.md`, `Model.cs` and the UI together. The Morse table is in
  both `main.cpp` and `Morse.cs`.
- `esp32\` - ESP32 DevKit version, its **own git repository** (github.com/PA5DJ/SI5351-beacon-ESP32, own README /
  CHANGELOG / `docs\images`; screenshots from `web\mock_server.py --at` by headless Edge), ignored here (own firmware version `FW_VERSION` in `config.h`, CW + WSPR, web UI instead of
  the program). Built only by `esp32\build_esp32.bat` / `flash_esp32.bat`: arduino-cli 1.6.0 + esp32 core 3.3.13
  (pinned; 4.x not tested) in `%LOCALAPPDATA%\SI5351Beacon\esp32`, FQBN `esp32:esp32:esp32:PartitionScheme=min_spiffs`
  (OTA). `web\index.html` is gzipped into `web_ui.h` (generated, every build). Keying in a FreeRTOS task under
  `Lock` (recursive mutex): every access to cfg / plan / run from the loop or web takes `Lock`. Beacon settings
  from the page go through `/api/cmd` (the same text commands as USB), so checks live in `commands.cpp` only.
  `web\mock_server.py` serves the page with a fake API for UI work. Keep the protocol equal to the Nano's.
  ESP32 1.1: per output a sequence (`StepCfg`, NSTEP 16) picked by `seqPick` from UTC minutes modulo the round
  (`act[]` = what runs now; WSPR steps must start on an even minute), filter outputs on a PCF8574 / MCP23017
  (`filtUpdate`, mask of all outputs' active steps + `FTEST`). Config layout 3 (no migration: nothing was released).
  Credits on page / READMEs / serial banner: built by Björn Pasteuning PA5DJ, www.ham4life.com, www.pa5dj.nl.

## Version
`MainForm.Version` + `AssemblyVersion/FileVersion` in the csproj + `CHANGELOG.md` + `RELEASE_NOTES.txt`; firmware
version in `FW_VERSION` (main.cpp). Raise the version at every change.

## Build
`INNO\build_si5351beacon*.bat` (ensure_dotnet_sdk, ensure_inno_setup, publish to `INNO\build`, ISCC, ZIP with
RELEASE_NOTES.txt, SHA-256). The setup bat also runs `build_firmware.bat` and puts `SI5351-BEACON.hex` +
`PROTOCOL.md` in `{app}\Firmware`. Icon: `tools\make-icon.ps1`.
