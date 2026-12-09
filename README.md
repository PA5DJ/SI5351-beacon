# SI5351 Beacon

Built by **Björn Pasteuning PA5DJ** - [www.ham4life.com](https://www.ham4life.com) - [www.pa5dj.nl](https://www.pa5dj.nl)

Up to **three CW beacons** on the outputs of a **Si5351A** clock generator, driven by an **Arduino Nano**.
Set them up from Windows once; the Nano keeps the settings in its EEPROM and beacons **stand-alone** from then
on - the PC is only needed to configure it.

![SI5351 Beacon](docs/images/beacon.png)

## Features

- **FSK (F1A) with real mark and space:** the carrier is always on - mark on the set frequency, space on
  frequency + shift. There is always a signal in the air. On / off keying (A1A) is there as well.
- **One beacon per output** (CLK0, CLK1, CLK2), each with its own frequency (8 kHz .. 200 MHz), shift, drive,
  speed (5..60 WPM), free text (200 characters, prosigns as `<AR>`), long carrier after the text and pause.
- **Clean keying:** mark and space are precomputed Si5351 register sets; keying only rewrites the bytes that
  differ - no PLL resets, no clicks from recalculation. Morse timing comes from a 1 kHz timer interrupt.
- **Frequency calibration:** crystal frequency, load capacitance and a correction in ppb. The program holds a
  steady carrier, you type what you measure, it works out the correction.
- **Firmware flasher built in:** *Beacon > Flash firmware to a Nano...* - old and new (Optiboot) bootloader,
  with verify. No Arduino IDE or avrdude needed; the beacon settings in the EEPROM are kept.
- **Live display** of what each beacon is sending, profiles on the PC, and a terminal for the raw protocol.

## ESP32 version

There is also an **ESP32 version** (ESP32 DevKit) in its own repository,
**[SI5351-beacon-ESP32](https://github.com/PA5DJ/SI5351-beacon-ESP32)** (manual with screenshots and examples there).
It is set up from a **web page** with live view instead of the Windows program: per output a **sequence** of up to
16 steps, each **CW or WSPR** on its own frequency with its own **filter output** (PCF8574 / MCP23017 relay board),
WiFi with access point fallback, time from GPS, NTP and / or a DS3231 RTC, firmware updates over WiFi.

![ESP32 web page](https://raw.githubusercontent.com/PA5DJ/SI5351-beacon-ESP32/main/docs/images/clk0-sequence.png)

## Hardware

- **Arduino Nano** (ATmega328P; old or new bootloader, CH340 clones work).
- **Si5351A module**, e.g. the common purple breakout (25 MHz crystal, outputs CLK0 / CLK1 / CLK2).

| Arduino Nano | Si5351 module / other |
|---|---|
| 5V (or 3V3 for a 3.3 V-only module) | VIN / VCC |
| GND | GND |
| A4 | SDA |
| A5 | SCL |
| D2 / D3 / D4 | key output of CLK0 / CLK1 / CLK2 - high during mark (PA, sequencer, LED) |

The Si5351 output is a 3.3 V square wave: **use a low-pass filter** before an antenna or PA.
Outputs up to 112.5 MHz all share PLL A; **one** output may be above 112.5 MHz (e.g. 2 m), it gets PLL B.

## Quick start

1. **Install** `SI5351BeaconSetup_vX.Y.Z.exe` from the
   [releases](https://github.com/PA5DJ/SI5351-beacon/releases) (Windows 10 / 11, x64). The setup fetches the
   .NET 10 Desktop Runtime when it is missing.
2. **Flash the Nano:** start **SI5351 Beacon**, *Beacon > Flash firmware to a Nano...*, choose the COM port,
   *Flash*. (From the source tree `flash_firmware.bat` does the same.)
3. Choose the COM port and press **Connect**. The settings in the Nano are read.
4. Per output tab: tick *Beacon on output CLKn*, type the frequency (`10.368` = MHz, `136.5k`, `10368000 Hz`),
   the keying, shift, speed and text.
5. **Write all to beacon** (with *Store in the Nano after writing* ticked). Done - unplug the PC; at power-up
   the Nano starts beaconing on its own.
6. **Calibration:** tab *Reference / calibration*, *Hold mark*, measure the frequency, type the measurement,
   *Calculate*, *Send reference to beacon*.

## Build

Everything is built by batch files; the tools are fetched once when missing (.NET 10 SDK, Inno Setup,
avr-gcc / avrdude in `%LOCALAPPDATA%\SI5351Toolkit\avr-toolchain`). The Arduino AVR core (Nano variant, Wire,
EEPROM) and the NuGet packages are in the repository.

| What | How |
|---|---|
| Firmware | `build_firmware.bat` -> `firmware\hex\SI5351-BEACON.hex` |
| Flash | `flash_firmware.bat [COMx] [old\|new]` |
| Program | `INNO\build_si5351beacon.bat` (or `_and_run`) |
| Setup | `INNO\build_si5351beacon_setup.bat` -> `INNO\SI5351BeaconSetup_vX.Y.Z.exe` + ZIP + SHA-256 |

Serial: 38400 baud. Protocol: [firmware/PROTOCOL.md](firmware/PROTOCOL.md).
Changes: [CHANGELOG.md](CHANGELOG.md).

## Related

[SI5351 Toolkit](https://github.com/PA5DJ/si5351-toolkit) - every function of the Si5351 from Windows, same hardware.

## License

GPL-3.0 (see [LICENSE](LICENSE)). The firmware is built on the Arduino AVR core (LGPL-2.1).

Björn Pasteuning - PA5DJ - [pa5dj.nl](https://www.pa5dj.nl)
