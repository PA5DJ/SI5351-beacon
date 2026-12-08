# Changelog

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
