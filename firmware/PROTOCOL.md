# SI5351 Beacon - serial protocol (firmware 1.0.1)

USB serial, **38400 baud, 8N1** (115200 is 2.1 % off on a 16 MHz Nano and CH340 adapters then drop
characters; 38400 is 0.2 % off). One command per line (`\n` or `\r\n`), not case sensitive, arguments
separated by spaces or commas (not in `TEXT`, see below). Each command gets zero or more data lines and then
exactly **one** final line: `OK` or `ERR <reason>`. At start-up the Nano sends
`READY SI5351-BEACON <version> <found 0|1>`.

Frequencies and the shift are in **0.01 Hz** (Hz x 100): 10.368 MHz = `1036800000`, -250 Hz = `-25000`.
`n` = beacon number 0..2 = output CLK0..CLK2.

| Command | Meaning |
|---|---|
| `ID?` | `ID SI5351-BEACON <version> <found> <beacons> <textMax>` |
| `PING` | `OK` |
| `HELP` | short command list (`#` lines) |
| `CFG?` | `REF xtal load corr pllMult pllA`, then per beacon `BCN ...` (as the command), `TEXT n <text>` and `PLAN n state pllB markActual spaceActual` |
| `STATUS?` | `STATUS found sysInit lolA lolB losXtal keyErrors` (I2C writes of the keying that failed since start-up), then per beacon `RUN n state hold key stage pos` |
| `REF xtalHz load corrPpb` | crystal 10..40 MHz; load 1 = 6 pF, 2 = 8 pF, 3 = 10 pF; correction -1000000..1000000 ppb (+ = the crystal runs fast). Restarts the chip and all beacons |
| `BCN n on mode freq shift drive wpm carrier pause` | one beacon: on 0/1; mode 0 = FSK, 1 = on/off; mark frequency 8 kHz..200 MHz; shift = space - mark (FSK); drive 0..3 = 2/4/6/8 mA; 5..60 WPM; carrier = seconds of steady mark after the text (0..255); pause = seconds of space / silence before the next round (0..255). Answers with the `BCN`, `TEXT` and `PLAN` lines of that beacon. Restarts that beacon |
| `TEXT n <text>` | the text, everything after the one space behind `n` (spaces kept). At most 200 characters: `A-Z 0-9 . , ? / = + - ( ) ' : ; " @ ! & $ _` and space. `<` and `>` around letters send them as one prosign (`<AR>`, `<SK>`). Restarts that beacon |
| `KEY n 0/1/2` | 0 = run (start the text again), 1 = hold mark, 2 = hold space. Not stored |
| `RD reg` | read one Si5351 register: `REG reg value` (decimal) |
| `SAVE` | store everything in EEPROM (only changed bytes; the beacons keep keying meanwhile) |
| `LOAD` | back to the settings stored in EEPROM |
| `DEFAULTS` | factory settings (not stored until `SAVE`) |

`PLAN` / `RUN` state: 0 = on the air, 1 = off, 2 = frequency not possible, 3 = a second output above
112.5 MHz (PLL B is taken), 4 = no Si5351. `stage`: 0 = text, 1 = carrier, 2 = pause; `pos` = next character
of the text. `markActual` / `spaceActual` are what the Si5351 makes with the dividers that were found
(0.01 Hz), with the correction applied.

Errors: `ARGS` (missing value), `VALUE` (out of range), `BCN` (beacon number), `LONG` (text or line too long),
`CHAR` (character that cannot be sent), `OFF` (`KEY` on a beacon that is not on the air), `NODEV`
(no Si5351 on I2C 0x60), `NOCFG` (nothing stored), `I2C`, `UNKNOWN`.

## Keying

- **FSK (F1A):** the output is always on. Mark = the set frequency, space = mark + shift. Text, carrier and
  pause all keep a signal in the air.
- **On / off (A1A):** the output is switched on (mark) and off (space / pause).

Morse timing (PARIS): dot = 1200 / WPM ms, dash = 3 dots, 1 dot between elements, 3 between letters, 7 between
words. One round: the text, a word space, the carrier (if any), the pause (at least 7 dots after a carrier),
then the text again.

## How the frequencies are made

- PLL A = crystal x an even integer (about 900 MHz, integer mode). Every output up to 112.5 MHz has its own
  fractional multisynth from PLL A (plus the R divider below about 440 kHz). Mark and space are two
  precomputed register sets; keying writes from the first byte that differs up to the last register of
  the block - the Si5351 only takes new divider values over when that last register is written. No PLL reset while keying.
- One output above 112.5 MHz (up to 200 MHz) uses PLL B: an integer multisynth of 6 or 4, and the
  fractional PLL B is switched between mark and space.
- Resolution about 0.01..0.1 Hz on HF, about 1 Hz on 6 m and 2 m; `PLAN` shows the exact result.

## Stand-alone use

The beacon starts with the settings stored in EEPROM at every power-up, without a PC. Without stored
settings all beacons are off.

## Wiring

| Nano | |
|---|---|
| 5V (or 3V3, see the module) / GND | Si5351 module VIN / GND |
| A4 / A5 | SDA / SCL |
| D2 / D3 / D4 | key output of CLK0 / CLK1 / CLK2: high during mark (PA, sequencer, LED) |
| D13 (LED) | follows the first beacon that is on the air |
