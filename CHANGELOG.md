# Changelog

## ESP32 1.1.0
- Moved to its own repository: https://github.com/PA5DJ/SI5351-beacon-ESP32 (manual with screenshots and examples).
- Sequences: per output up to 16 steps, each CW or WSPR on its own frequency, own filter output, own length
  (CW, minutes) and optional own CW text. Steps follow UTC (minutes since 1970 modulo the round); WSPR steps are
  one 2 minute slot on an even minute; without time CW steps run on a timer. CW and WSPR now per output and per
  step: the global CW / WSPR mode is gone (`MODE` / `WSPR` still work and make sequences).
- Filter outputs: PCF8574 (8) or MCP23017 (16) port expander on the I2C bus, active high or low, settle time,
  names and a test per output (tab *Filters*).
- New commands `SEQ`, `STEP?`, `FILT`, `FILT?`, `FSCAN?`, `FNAME`, `FTEST`; `CFG?` gives `FILT`, `SEQ` and `STP` lines.
- Fix: *Apply* on the Time tab always switched the DS3231 off (two elements with the same id).
- The access point name comes from the factory MAC (was SI5351-Beacon-0000 on the air).
- Credits: built by Björn Pasteuning PA5DJ - www.ham4life.com - www.pa5dj.nl (page, README, serial banner).

## ESP32 1.0.0
- New: ESP32 version in `esp32\` (ESP32 DevKit / WROOM-32): the beacon core of the Nano (CW + WSPR) in a 1 ms
  keyer task, set up from a web page with live view (keying, text position, WSPR symbol and tone, time, GPS,
  WiFi), calibration, profiles, terminal and firmware update over WiFi. WiFi with access point fallback
  (captive portal) and mDNS; time from GPS (+ PPS), NTP and / or a DS3231 RTC. Same USB protocol as the Nano
  (38400), plus `TIME?` and `NET?`. Built with arduino-cli by `esp32\build_esp32.bat`.

## v1.1.0 (firmware done, program follows)
- Firmware 1.1.0: WSPR beacon mode (`MODE WSPR`): WSPR-2 type 1 message encoded in the Nano, per output
  frequency, 1-in-N random slots and random frequency spread; four tones with the best fraction per tone
  (within 0.003 Hz up to 2 m). Time and locator from a GPS module (NMEA 9600 on D7, optional PPS on D8) or
  `TIME` from the PC (valid 1 hour). New commands `MODE`, `WSPR`, `WMSG`, `WSYM?`, `GPS?`, `TIME`, `MEM?`.
- Firmware: `TEXT` streams into the beacon text (RAM); core buffers made smaller. The CW settings of
  firmware 1.0.x are taken over from the EEPROM.

## v1.0.2
- Program: *Beacon > Flash firmware to a Nano...* flashes the firmware from the program itself (Arduino bootloader,
  STK500v1, old 57600 or new / Optiboot 115200 baud, automatic), with verify. The setup ships
  `Firmware\SI5351-BEACON.hex`; any other Intel HEX file can be chosen. The settings in the EEPROM are kept.
  Firmware unchanged (1.0.1).

## v1.0.1
- Fix: with some corrections (after a calibration) FSK keying stayed on mark. Mark and space then differed only in
  P2[15:8]; the Si5351 takes new divider values over only when the last register of the block (P2[7:0]) is
  written. Keying now always writes up to that register.
- Firmware: `RD reg` reads a Si5351 register; `STATUS?` also gives the number of failed keying I2C writes (shown in
  the status bar when not 0).

## v1.0.0
- First version: Nano firmware (built by `build_firmware.bat` with avr-gcc; Arduino core in `firmware\`) with up
  to three CW beacons on CLK0..CLK2 of a Si5351A - FSK (mark / space, always a carrier) or on / off keying,
  own text, speed, carrier and pause per output, frequency correction, stand-alone from EEPROM - and the WinForms
  program SI5351 Beacon (.NET 10) to set it up, calibrate and watch it key.
