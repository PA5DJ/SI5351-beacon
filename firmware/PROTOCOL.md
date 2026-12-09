# SI5351 Beacon - serial protocol (firmware 1.1.0)

USB serial, **38400 baud, 8N1** (115200 is 2.1 % off on a 16 MHz Nano and CH340 adapters then drop
characters; 38400 is 0.2 % off). One command per line (`\n` or `\r\n`), not case sensitive, arguments
separated by spaces or commas (not in `TEXT`, see below). Each command gets zero or more data lines and then
exactly **one** final line: `OK` or `ERR <reason>`. At start-up the Nano sends
`READY SI5351-BEACON <version> <found 0|1>`.

Frequencies and the shift are in **0.01 Hz** (Hz x 100): 10.368 MHz = `1036800000`, -250 Hz = `-25000`
(except the WSPR frequency, in Hz).
`n` = beacon number 0..2 = output CLK0..CLK2.

| Command | Meaning |
|---|---|
| `ID?` | `ID SI5351-BEACON <version> <found> <beacons> <textMax>` |
| `PING` | `OK` |
| `HELP` | short command list (`#` lines) |
| `CFG?` | `REF xtal load corr pllMult pllA`, `MODE CW\|WSPR`, `WMSG ...`, per output `WSPR n ...` (as the commands), then per beacon `BCN ...` (as the command), `TEXT n <text>` and `PLAN n state pllB markActual spaceActual` |
| `STATUS?` | `STATUS found sysInit lolA lolB losXtal keyErrors` (I2C writes of the keying that failed since start-up), per beacon `RUN n state hold key stage pos`, the `GPS` line (see `GPS?`) and in WSPR mode per output `WRUN n state wstate hold sym offsetHz secondsToNextSlot sent` |
| `REF xtalHz load corrPpb` | crystal 10..40 MHz; load 1 = 6 pF, 2 = 8 pF, 3 = 10 pF; correction -1000000..1000000 ppb (+ = the crystal runs fast). Restarts the chip and all beacons |
| `BCN n on mode freq shift drive wpm carrier pause` | one beacon: on 0/1; mode 0 = FSK, 1 = on/off; mark frequency 8 kHz..200 MHz; shift = space - mark (FSK); drive 0..3 = 2/4/6/8 mA; 5..60 WPM; carrier = seconds of steady mark after the text (0..255); pause = seconds of space / silence before the next round (0..255). Answers with the `BCN`, `TEXT` and `PLAN` lines of that beacon. Restarts that beacon |
| `TEXT n <text>` | the text, everything after the one space behind `n` (spaces kept). At most 200 characters: `A-Z 0-9 . , ? / = + - ( ) ' : ; " @ ! & $ _` and space. `<` and `>` around letters send them as one prosign (`<AR>`, `<SK>`). Restarts that beacon. The text goes straight into the beacon (no line buffer): with `ERR CHAR` / `ERR LONG` the text is empty |
| `KEY n 0/1/2` | CW: 0 = run (start the text again), 1 = hold mark, 2 = hold space. Not stored |
| `KEY n 0..5` | WSPR: 0 = run (the schedule), 1..4 = hold tone 0..3 (for measuring), 5 = send in the next slot |
| `MODE CW\|WSPR` | what all outputs do (also `0` / `1`). Restarts all beacons |
| `WSPR n on freqHz every spreadHz` | WSPR on output n: on 0/1; freq = centre of the signal in Hz (dial + audio, e.g. `14097100`); every = send in 1 of this many 2 minute slots (1..99, chosen at random); spread = each transmission on freq + a random -spread..+spread Hz (0..100). Drive from `BCN`. Answers with `WSPR`, `BCN`, `TEXT` and `PLAN` of that output |
| `WMSG call locator dBm gps` | the WSPR message (type 1): call (3..6 characters, digit on the 2nd or 3rd place, no `/`), locator 4 or 6 characters (the first 4 are sent), power 0..60 dBm ending in 0, 3 or 7, gps 1 = locator from the GPS when it has a position. Answers `WMSG call locator dBm gps ok locatorSent` |
| `WSYM?` | the 162 channel symbols (`0`..`3`) of the current message, or `-` |
| `GPS?` | `GPS data fix sats hhmmss ddmmyy lat lon locator pps timeValid badSentences overruns`: data / fix in the last 3 s, satellites, the UTC time of the beacon clock (`-` = not set), date, lat / lon in 1/1000 minute (north / east +), 6 character locator (`-`), PPS in use, the time is good enough to send, NMEA checksum errors, receive buffer overruns |
| `TIME hhmmss[.sss]` | UTC from the PC for a beacon without GPS; valid 1 hour (`ERR GPS` while the GPS has a fix) |
| `MEM?` | `MEM free untouched`: bytes free now and never used by the stack since start-up |
| `RD reg` | read one Si5351 register: `REG reg value` (decimal) |
| `SAVE` | store everything in EEPROM (only changed bytes; the beacons keep keying meanwhile) |
| `LOAD` | back to the settings stored in EEPROM |
| `DEFAULTS` | factory settings (not stored until `SAVE`) |

`PLAN` / `RUN` / `WRUN` state: 0 = on the air (WSPR: ready), 1 = off, 2 = frequency not possible, 3 = a second output above
112.5 MHz (PLL B is taken), 4 = no Si5351. `stage`: 0 = text, 1 = carrier, 2 = pause; `pos` = next character
of the text. `markActual` / `spaceActual` are what the Si5351 makes with the dividers that were found
(0.01 Hz), with the correction applied; in WSPR mode tone 0 and tone 3. `wstate`: 0 = idle, 1 = waiting for the
start of the slot (key pin already high), 2 = sending symbol `sym`.

Errors: `ARGS` (missing value), `VALUE` (out of range), `BCN` (beacon number), `LONG` (text or line too long; a
line other than `TEXT` holds at most 48 characters), `CALL`, `LOC`, `DBM` (WSPR message), `GPS`,
`CHAR` (character that cannot be sent), `OFF` (`KEY` on a beacon that is not on the air), `NODEV`
(no Si5351 on I2C 0x60), `NOCFG` (nothing stored), `I2C`, `UNKNOWN`.

## Keying

- **FSK (F1A):** the output is always on. Mark = the set frequency, space = mark + shift. Text, carrier and
  pause all keep a signal in the air.
- **On / off (A1A):** the output is switched on (mark) and off (space / pause).

Morse timing (PARIS): dot = 1200 / WPM ms, dash = 3 dots, 1 dot between elements, 3 between letters, 7 between
words. One round: the text, a word space, the carrier (if any), the pause (at least 7 dots after a carrier),
then the text again.

## WSPR

- WSPR-2: 162 symbols of 8192 / 12000 s (0.683 s), 4-FSK with 12000 / 8192 Hz (1.465 Hz) between the tones,
  starting 1 s after an even UTC minute; 110.6 s on the air. `freq` is the centre: tone k =
  freq + (k - 1.5) x 1.465 Hz. Between transmissions the output is off; the key pin goes high when the slot
  starts (up to 1 s before the RF) and low after the last symbol.
- Every tone is its own register set with the best fraction a + b / c (c up to 1048575 chosen per tone,
  continued fraction): far within 0.01 Hz, also on 6 m and 2 m.
- The message (type 1) is encoded in the Nano, again when the GPS locator moves to another square.
- Time: GPS (below) or `TIME`. Without a fix the GPS time is used 2 more minutes, then the beacon waits.

## GPS

NMEA 0183 at **9600 baud** from the module's TX on **D7** (only `RMC` and `GGA` are used; `GP` / `GN` / ... all
work). The optional **PPS** on **D8** marks the exact start of the second; without it the start of the `RMC`
sentence does (some 0.1..0.5 s late - WSPR decoders allow about 2 s). The receiver is a software UART that
never blocks interrupts (pin change + Timer2), so the keying is not disturbed.

## How the frequencies are made

- PLL A = crystal x an even integer (about 900 MHz, integer mode). Every output up to 112.5 MHz has its own
  fractional multisynth from PLL A (plus the R divider below about 440 kHz). Mark and space are two
  precomputed register sets; keying writes from the first byte that differs up to the last register of
  the block - the Si5351 only takes new divider values over when that last register is written. No PLL reset while keying.
- One output above 112.5 MHz (up to 200 MHz) uses PLL B: an integer multisynth of 6 or 4, and the
  fractional PLL B is switched between mark and space.
- CW: resolution about 0.01..0.1 Hz on HF, about 1 Hz on 6 m and 2 m; `PLAN` shows the exact result.
  WSPR: see above.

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
| D7 | GPS TX (NMEA, 9600 baud) |
| D8 | GPS PPS (optional) |
