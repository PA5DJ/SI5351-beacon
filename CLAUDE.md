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
- RAM is the tight resource (~78 % with 3 x 200 character texts): keep strings in F() / PROGMEM.
- `src\SI5351Beacon\` - WinForms .NET 10, layout in code (no designer). `SerialLink` (one command at a time),
  `Model.cs` (`BeaconProfile`, CFG? parsing, `Freq` parsing), `Morse.cs` (same table and timing as the firmware),
  `BeaconPage` (one tab per output), `MainForm` (frame, reference / calibration, terminal),
  `Flasher.cs` (Intel HEX reader + STK500v1 bootloader flasher, own code - no avrdude) with `FlashForm`.
- When a firmware command changes, change `PROTOCOL.md`, `Model.cs` and the UI together. The Morse table is in
  both `main.cpp` and `Morse.cs`.

## Version
`MainForm.Version` + `AssemblyVersion/FileVersion` in the csproj + `CHANGELOG.md` + `RELEASE_NOTES.txt`; firmware
version in `FW_VERSION` (main.cpp). Raise the version at every change.

## Build
`INNO\build_si5351beacon*.bat` (ensure_dotnet_sdk, ensure_inno_setup, publish to `INNO\build`, ISCC, ZIP with
RELEASE_NOTES.txt, SHA-256). The setup bat also runs `build_firmware.bat` and puts `SI5351-BEACON.hex` +
`PROTOCOL.md` in `{app}\Firmware`. Icon: `tools\make-icon.ps1`.
