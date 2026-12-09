// ============================================================================
//  SI5351 Beacon - CW beacon firmware for an Arduino Nano (ATmega328P)
//
//  Up to three independent CW beacons, one on each output of a Si5351A
//  (CLK0..CLK2), over I2C (A4 = SDA, A5 = SCL). Each beacon sends its own text
//  at its own speed, followed by an optional long carrier and a pause, over and
//  over, without a PC.
//
//  Keying:
//    FSK (F1A)  the carrier is always on: mark = the set frequency, space =
//               mark + shift. There is always a signal in the air.
//    OOK (A1A)  ordinary on / off keying of the mark frequency.
//
//  How the frequencies are made:
//    - PLL A runs at an even integer multiple of the crystal (about 900 MHz,
//      integer mode, lowest jitter). Every output up to 112.5 MHz divides it with
//      its own fractional multisynth (+ R divider below ~440 kHz). Mark and space
//      are two precomputed sets of multisynth registers: keying writes from the
//      first byte that differs to the last one of the block (the Si5351 takes the
//      new value over when that last register is written); nothing is recalculated
//      and the PLL is never reset.
//    - One output above 112.5 MHz (up to 200 MHz) gets PLL B for itself: integer
//      multisynth 6 or 4, and the fractional PLL B is switched between mark and space.
//    - The crystal correction (ppb) is applied in these calculations.
//
//  WSPR (MODE WSPR instead of CW): every output can send a WSPR-2 beacon
//  (type 1 message: call, 4 character locator, power) - 4-FSK, 1.4648 Hz tone
//  spacing, 162 symbols of 0.683 s, starting 1 s after an even UTC minute. The
//  four tones are four register sets with their own best fraction a + b/c
//  (c up to 2^20 - 1, chosen per tone), so every tone is far within 0.01 Hz
//  also on VHF. Between transmissions the output is off.
//  Time (and the locator, if wanted) come from a GPS module: NMEA 9600 baud on
//  D7 (own receive-only software UART: Timer2 + pin change interrupt, never
//  blocks interrupts) and optionally the PPS pulse on D8 for the exact second.
//
//  Timing: Timer1 ticks at 1 kHz and runs the Morse state machines (no I2C in the
//  interrupt). The main loop puts the key state on the chip; long serial output
//  and EEPROM writes keep doing that while they wait, so the keying stays clean
//  while a PC talks to the beacon.
//
//  Serial: 38400 baud (on a 16 MHz Nano 115200 is 2.1 % off and CH340 adapters
//  drop characters; 38400 is 0.2 % off), line based ASCII commands; every command is answered with
//  zero or more data lines and then exactly one "OK" or "ERR <reason>" line.
//  Frequencies are in 0.01 Hz (Hz * 100). See PROTOCOL.md.
// ============================================================================

#include <Arduino.h>
#include <Wire.h>
#include <EEPROM.h>
#include <avr/pgmspace.h>
#include <stddef.h>

#define FW_NAME    "SI5351-BEACON"
#define FW_VERSION "1.1.0"

#define NB         3          // beacons = outputs CLK0..CLK2
#define TEXT_MAX   200
#define LINE_MAX   48         // TEXT is not kept in the line: it streams into the beacon text
#define CFG_MAGIC  0xBEAC
#define CFG_LAYOUT 2
#define CFG_ADDR   0
#define SI_ADDR    0x60
#define LED_PIN    13

// key outputs: high while the beacon on CLKn sends mark (PA / sequencer / monitor)
const uint8_t keyPin[NB] = { 2, 3, 4 };

// all frequencies in 0.01 Hz
#define FRAC_C     1048575UL
#define VCO_MIN    60000000000ULL     // 600 MHz
#define VCO_MAX    90000000000ULL     // 900 MHz
#define FOUT_MIN   800000ULL          // 8 kHz
#define FOUT_MAX   20000000000ULL     // 200 MHz

#define MODE_FSK   0
#define MODE_OOK   1

#define OP_CW      0
#define OP_WSPR    1

#define GPS_RX_PIN 7          // PD7 = PCINT23: NMEA from the GPS (TX of the module)
#define PPS_PIN    8          // PB0 = PCINT0: PPS of the GPS (optional)
#define CALL_MAX   11

// Si5351 registers (AN619)
#define R_STATUS   0
#define R_OE       3
#define R_OEB_MASK 9
#define R_PLL_SRC  15
#define R_CLK_CTRL 16
#define R_DIS_LO   24
#define R_DIS_HI   25
#define R_PLLA     26
#define R_PLLB     34
#define R_MS0      42
#define R_SSC      149
#define R_PHASE0   165
#define R_PLL_RST  177
#define R_XTAL_CL  183

// Stack watermark: the free RAM is painted at start-up; MEM? counts what was never touched.
extern uint8_t __bss_end;
void paintStack()
{
  uint8_t here;
  for (uint8_t *p = &__bss_end; p < &here - 32; p++) *p = 0xA5;
}

uint16_t stackUntouched()
{
  uint16_t n = 0;
  for (const uint8_t *p = &__bss_end; p < (const uint8_t *)RAMEND && *p == 0xA5; p++) n++;
  return n;
}

// ---------------------------------------------------------------------------
//  Configuration (stored in EEPROM)
// ---------------------------------------------------------------------------

struct BeaconCfg
{
  uint64_t freq;      // mark frequency, 0.01 Hz
  int32_t  shift;     // space - mark, 0.01 Hz (FSK)
  uint8_t  enable;
  uint8_t  mode;      // MODE_FSK / MODE_OOK
  uint8_t  drive;     // 0..3 = 2 / 4 / 6 / 8 mA
  uint8_t  wpm;       // 5..60
  uint8_t  carrier;   // s of steady mark after the text
  uint8_t  pause;     // s of space (FSK) / silence (OOK) before the next round
  char     text[TEXT_MAX + 1];
};

struct WsprCfg
{
  uint32_t freq;      // centre of the WSPR signal, Hz (dial + audio, e.g. 14097100)
  uint8_t  enable;
  uint8_t  every;     // transmit in 1 of this many 2 minute slots (random, 1 = every slot)
  uint8_t  spread;    // Hz: each transmission on freq +- a random part of this (0 = fixed)
};

struct Config
{
  uint16_t  magic;
  uint8_t   layout;
  uint8_t   load;     // crystal load: 1 = 6 pF, 2 = 8 pF, 3 = 10 pF
  uint32_t  xtal;     // Hz
  int32_t   corr;     // ppb: the crystal runs this much fast (+) or slow (-)
  BeaconCfg b[NB];
  // ---- layout 1 ended here (with the crc) ----
  uint8_t   op;       // OP_CW / OP_WSPR
  char      call[CALL_MAX + 1];
  char      loc[7];   // fixed locator (4 or 6 characters)
  uint8_t   dbm;      // power in the message
  uint8_t   locGps;   // 1 = locator from the GPS
  WsprCfg   w[NB];
  uint8_t   crc;
};

Config cfg;

// ---------------------------------------------------------------------------
//  What the chip got for each beacon
// ---------------------------------------------------------------------------

#define PS_RUN   0   // on the air
#define PS_OFF   1   // switched off
#define PS_FREQ  2   // frequency not possible
#define PS_PLLB  3   // a second output above 112.5 MHz: PLL B is taken
#define PS_NODEV 4   // no Si5351 found

struct Plan
{
  uint8_t  state;
  uint8_t  pllB;      // keyed through PLL B
  uint8_t  base;      // first register of the 8 that are keyed
  uint8_t  first;     // first byte that differs between the tones
  uint8_t  count;     // bytes from there to the end of the block (the last one latches)
  uint8_t  rdiv;      // R divider (PLL A outputs) / integer multisynth (PLL B)
  uint8_t  tone[4][8];// CW: [T_SPACE], [T_MARK]; WSPR: tones 0..3
};

#define T_SPACE 0
#define T_MARK  1

Plan plan[NB];

bool deviceFound = false;
uint8_t i2cErr = 0;
uint16_t keyErrors = 0;     // I2C writes of the keying that failed
uint8_t oeShadow = 0xFF;     // register 3 (1 = output disabled)
uint8_t pllMult = 36;        // PLL A = crystal x pllMult
uint64_t xtalAct;            // crystal with correction, 0.01 Hz
uint64_t fpllA;              // PLL A, 0.01 Hz

// ---------------------------------------------------------------------------
//  Morse state machines (Timer1, 1 kHz)
// ---------------------------------------------------------------------------

struct Run
{
  volatile uint8_t active;   // the interrupt runs this beacon
  volatile uint8_t key;      // 1 = mark
  volatile uint8_t hold;     // 0 = run, 1 = hold mark, 2 = hold space
  uint8_t  stage;            // 0 = text, 1 = carrier, 2 = pause
  uint8_t  pos;              // next character of the text
  uint8_t  code;             // elements still to send (LSB first, 1 = dah, sentinel bit on top)
  uint8_t  gap;              // an element was just sent: a gap follows
  uint8_t  prosign;          // between < and >: letters without letter space
  uint16_t unit;             // dot length, ms
  uint32_t ticks;            // ms left of the current element
};

Run run[NB];
uint8_t applied[NB];         // key state that is on the chip

// Morse for ASCII 32..95 ('<' and '>' are the prosign brackets, "" = not sent)
const char m20[] PROGMEM = "";        const char m21[] PROGMEM = "-.-.--";
const char m22[] PROGMEM = ".-..-.";  const char m24[] PROGMEM = "...-..-";
const char m26[] PROGMEM = ".-...";   const char m27[] PROGMEM = ".----.";
const char m28[] PROGMEM = "-.--.";   const char m29[] PROGMEM = "-.--.-";
const char m2B[] PROGMEM = ".-.-.";   const char m2C[] PROGMEM = "--..--";
const char m2D[] PROGMEM = "-....-";  const char m2E[] PROGMEM = ".-.-.-";
const char m2F[] PROGMEM = "-..-.";
const char m30[] PROGMEM = "-----";   const char m31[] PROGMEM = ".----";
const char m32[] PROGMEM = "..---";   const char m33[] PROGMEM = "...--";
const char m34[] PROGMEM = "....-";   const char m35[] PROGMEM = ".....";
const char m36[] PROGMEM = "-....";   const char m37[] PROGMEM = "--...";
const char m38[] PROGMEM = "---..";   const char m39[] PROGMEM = "----.";
const char m3A[] PROGMEM = "---...";  const char m3B[] PROGMEM = "-.-.-.";
const char m3D[] PROGMEM = "-...-";   const char m3F[] PROGMEM = "..--..";
const char m40[] PROGMEM = ".--.-.";
const char mA[] PROGMEM = ".-";   const char mB[] PROGMEM = "-..."; const char mC[] PROGMEM = "-.-.";
const char mD[] PROGMEM = "-..";  const char mE[] PROGMEM = ".";    const char mF[] PROGMEM = "..-.";
const char mG[] PROGMEM = "--.";  const char mH[] PROGMEM = "...."; const char mI[] PROGMEM = "..";
const char mJ[] PROGMEM = ".---"; const char mK[] PROGMEM = "-.-";  const char mL[] PROGMEM = ".-..";
const char mM[] PROGMEM = "--";   const char mN[] PROGMEM = "-.";   const char mO[] PROGMEM = "---";
const char mP[] PROGMEM = ".--."; const char mQ[] PROGMEM = "--.-"; const char mR[] PROGMEM = ".-.";
const char mS[] PROGMEM = "...";  const char mT[] PROGMEM = "-";    const char mU[] PROGMEM = "..-";
const char mV[] PROGMEM = "...-"; const char mW[] PROGMEM = ".--";  const char mX[] PROGMEM = "-..-";
const char mY[] PROGMEM = "-.--"; const char mZ[] PROGMEM = "--..";
const char m5F[] PROGMEM = "..--.-";

const char *const morseTable[64] PROGMEM =
{
  m20, m21, m22, m20, m24, m20, m26, m27, m28, m29, m20, m2B, m2C, m2D, m2E, m2F,   // space .. /
  m30, m31, m32, m33, m34, m35, m36, m37, m38, m39, m3A, m3B, m20, m3D, m20, m3F,   // 0 .. ?
  m40, mA,  mB,  mC,  mD,  mE,  mF,  mG,  mH,  mI,  mJ,  mK,  mL,  mM,  mN,  mO,    // @ .. O
  mP,  mQ,  mR,  mS,  mT,  mU,  mV,  mW,  mX,  mY,  mZ,  m20, m20, m20, m20, m5F    // P .. _
};

// Elements of a character, LSB first (1 = dah) with a sentinel bit on top; <= 1 = nothing to send.
uint8_t morseCode(char c)
{
  if (c >= 'a' && c <= 'z') c -= 32;
  if (c < 32 || c > 95) return 0;
  const char *p = (const char *)pgm_read_word(&morseTable[c - 32]);
  uint8_t len = strlen_P(p);
  uint8_t code = 1;
  while (len) code = (uint8_t)((code << 1) | (pgm_read_byte(p + --len) == '-'));
  return code;
}

bool textCharOk(char c)
{
  return c == ' ' || c == '<' || c == '>' || morseCode(c) > 1;
}

inline void setKey(Run &r, uint8_t key, uint32_t ms)
{
  r.key = key;
  r.ticks = ms ? ms : 1;
}

// The next element of beacon i (in the interrupt).
void stepBeacon(uint8_t i)
{
  Run &r = run[i];
  const BeaconCfg &b = cfg.b[i];
  uint16_t u = r.unit;

  for (uint8_t guard = 0; guard < 8; guard++)   // characters that send nothing
  {
    if (r.gap)
    {
      r.gap = 0;
      // 1 unit between elements, 3 after the last element of a character
      setKey(r, 0, (r.code > 1 || r.prosign) ? u : 3UL * u);
      return;
    }
    if (r.code > 1)
    {
      uint8_t dah = r.code & 1;
      r.code >>= 1;
      r.gap = 1;
      setKey(r, 1, dah ? 3UL * u : u);
      return;
    }

    if (r.stage == 0)
    {
      if (r.pos < TEXT_MAX && b.text[r.pos])
      {
        char c = b.text[r.pos++];
        if (c == ' ') { setKey(r, 0, 4UL * u); return; }           // 3 + 4 = 7 units word space
        if (c == '<') { r.prosign = 1; continue; }
        if (c == '>') { r.prosign = 0; setKey(r, 0, 2UL * u); return; }  // 1 + 2 = letter space
        r.code = morseCode(c);
        continue;
      }
      r.stage = 1;
      r.prosign = 0;
      setKey(r, 0, 4UL * u);                                       // word space after the text
      return;
    }
    if (r.stage == 1)
    {
      r.stage = 2;
      if (b.carrier) { setKey(r, 1, b.carrier * 1000UL); return; }
      continue;
    }
    // stage 2: pause, then the text again
    r.stage = 0;
    r.pos = 0;
    uint32_t t = b.pause * 1000UL;
    if (b.carrier && t < 7UL * u) t = 7UL * u;                     // not straight from carrier into text
    if (t) { setKey(r, 0, t); return; }
  }
  setKey(r, 0, u);
}

// ISR_NOBLOCK: the GPS receiver (pin change + Timer2) may interrupt this one - its bit
// timing must not wait for a Morse step.
ISR(TIMER1_COMPA_vect, ISR_NOBLOCK)
{
  for (uint8_t i = 0; i < NB; i++)
  {
    Run &r = run[i];
    if (!r.active) continue;
    if (r.hold) { r.key = (r.hold == 1); continue; }
    if (r.ticks > 1) { r.ticks--; continue; }
    stepBeacon(i);
  }
}

void stopRun(uint8_t i)
{
  run[i].active = 0;
}

void startRun(uint8_t i)
{
  noInterrupts();
  Run &r = run[i];
  r.active = 0;
  r.stage = 0;
  r.pos = 0;
  r.code = 0;
  r.gap = 0;
  r.prosign = 0;
  uint8_t wpm = cfg.b[i].wpm;
  if (wpm < 5) wpm = 5;
  r.unit = 1200 / wpm;
  r.ticks = 1;
  r.key = 1;
  r.active = 1;
  interrupts();
}

void timerStart()
{
  // CTC, 16 MHz / 64 / 250 = 1 kHz
  TCCR1A = 0;
  TCCR1B = 0;
  TCNT1 = 0;
  OCR1A = 249;
  TCCR1B = (1 << WGM12) | (1 << CS11) | (1 << CS10);
  TIMSK1 = (1 << OCIE1A);
}

// ---------------------------------------------------------------------------
//  GPS: receive-only software UART on D7 (9600 baud, 8N1), PPS on D8
//
//  The falling edge of the start bit (pin change interrupt) starts Timer2, which
//  samples the middle of every bit. Interrupts stay enabled all the time, so the
//  keying timer and the PC serial port are never held up (SoftwareSerial would
//  block them for a whole character).
// ---------------------------------------------------------------------------

#define GPS_BUF 32
volatile uint8_t gpsBuf[GPS_BUF];
volatile uint8_t gpsHead = 0, gpsTail = 0;
volatile uint8_t rxBit, rxByte;
volatile uint32_t dollarMs;          // millis() when the last '$' came in
volatile uint32_t ppsMs;             // millis() at the last PPS edge
volatile uint8_t ppsCount = 0;
uint16_t gpsOverruns = 0;
volatile uint8_t gpsOverrun = 0;

// Timer2 ticks are 2 us (16 MHz / 32): one bit at 9600 baud = 104.17 us = 52 ticks.
#define BIT_TICKS   52
#define FIRST_TICKS 78                // 1.5 bits: the middle of data bit 0

ISR(PCINT2_vect)
{
  if (PIND & _BV(PD7)) return;        // only the falling edge of a start bit
  PCMSK2 &= ~_BV(PCINT23);            // no more edges until the stop bit
  TCNT2 = 0;
  OCR2A = FIRST_TICKS - 1;
  TIFR2 = _BV(OCF2A);
  rxBit = 0;
  rxByte = 0;
  TIMSK2 = _BV(OCIE2A);
}

ISR(TIMER2_COMPA_vect)
{
  OCR2A = BIT_TICKS - 1;
  uint8_t level = PIND & _BV(PD7);
  if (rxBit < 8)
  {
    rxByte >>= 1;
    if (level) rxByte |= 0x80;
    rxBit++;
    return;
  }
  TIMSK2 = 0;                         // stop bit
  if (level)
  {
    uint8_t c = rxByte;
    if (c == '$') dollarMs = millis();
    uint8_t next = (uint8_t)((gpsHead + 1) % GPS_BUF);
    if (next != gpsTail) { gpsBuf[gpsHead] = c; gpsHead = next; }
    else gpsOverrun = 1;
  }
  PCIFR = _BV(PCIF2);
  PCMSK2 |= _BV(PCINT23);
}

ISR(PCINT0_vect)
{
  if (PINB & _BV(PB0))                // rising edge = start of the second
  {
    ppsMs = millis();
    ppsCount++;
  }
}

void gpsStart()
{
  pinMode(GPS_RX_PIN, INPUT_PULLUP);
  pinMode(PPS_PIN, INPUT);
  TCCR2A = _BV(WGM21);                // CTC
  TCCR2B = _BV(CS21) | _BV(CS20);     // clk / 32
  TIMSK2 = 0;
  PCMSK2 = _BV(PCINT23);
  PCMSK0 = _BV(PCINT0);
  PCIFR = _BV(PCIF2) | _BV(PCIF0);
  PCICR |= _BV(PCIE2) | _BV(PCIE0);
}

// What the GPS told us
struct Gps
{
  uint8_t  data;        // NMEA sentences with a good checksum came in
  uint8_t  fix;         // RMC status A
  uint8_t  sats;        // GGA
  uint8_t  quality;     // GGA fix quality
  uint32_t utc;         // seconds of the day of the last fix
  uint32_t date;        // ddmmyy
  int32_t  lat;         // 1/1000 minute, north +
  int32_t  lon;         // 1/1000 minute, east +
  char     loc[7];      // 6 character locator from lat / lon ("" = none)
  uint32_t lastData;    // millis() of the last good sentence
  uint32_t lastFix;     // millis() of the last fix
  uint16_t bad;         // sentences with a wrong checksum
};
Gps gps;

// The clock: second 'secUtc' of the day started at millis() 'secMs'.
bool     timeSet = false;
uint32_t secUtc, secMs;
bool     ppsUsed = false;
#define HOLDOVER_MS 120000UL          // keep going on the Nano clock this long without a fix

// TIME from the PC (no GPS): valid this long - the Nano clock drifts too much after that.
#define MANUAL_MS   3600000UL
bool     manualTime = false;
uint32_t manualMs;

bool timeValid()
{
  if (!timeSet) return false;
  if (gps.lastFix && millis() - gps.lastFix < HOLDOVER_MS) return true;
  return manualTime && millis() - manualMs < MANUAL_MS;
}

// ms of the UTC day now
uint32_t utcMs()
{
  uint32_t t = secUtc * 1000UL + (millis() - secMs);
  return t % 86400000UL;
}

// NMEA parser, one character at a time; a field is kept until the sentence checks out.
char     nf[12];
uint8_t  nfl, nfi, ncs, ncsRx, nstate, ntype;
uint32_t nDollar;
uint32_t pTime, pDate;
int32_t  pLat, pLon;
uint8_t  pValid, pSats, pQual;

uint8_t hexVal(char c)
{
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return 0xFF;
}

// "ddmm.mmmm" / "dddmm.mmmm" as 1/1000 minute
int32_t nmeaAngle(const char *f)
{
  uint32_t ip = 0, frac = 0;
  uint8_t fd = 0;
  bool dot = false;
  for (; *f; f++)
  {
    if (*f == '.') { dot = true; continue; }
    if (*f < '0' || *f > '9') break;
    if (!dot) ip = ip * 10 + (uint8_t)(*f - '0');
    else if (fd < 3) { frac = frac * 10 + (uint8_t)(*f - '0'); fd++; }
  }
  while (fd < 3) { frac *= 10; fd++; }
  return (int32_t)((ip / 100) * 60000UL + (ip % 100) * 1000UL + frac);
}

void nmeaField()
{
  nf[nfl] = 0;
  if (nfi == 0)
  {
    ntype = 0;
    if (nfl >= 5 && !strcmp(nf + nfl - 3, "RMC")) ntype = 1;
    if (nfl >= 5 && !strcmp(nf + nfl - 3, "GGA")) ntype = 2;
    pValid = 0;
  }
  else if (ntype == 1)
  {
    switch (nfi)
    {
      case 1:
        if (nfl >= 6)
        {
          uint8_t h = (nf[0] - '0') * 10 + (nf[1] - '0');
          uint8_t m = (nf[2] - '0') * 10 + (nf[3] - '0');
          uint8_t sc = (nf[4] - '0') * 10 + (nf[5] - '0');
          pTime = h * 3600UL + m * 60UL + sc;
          pValid = 1;
        }
        break;
      case 2: if (nf[0] != 'A') pValid = 0; break;
      case 3: pLat = nmeaAngle(nf); break;
      case 4: if (nf[0] == 'S') pLat = -pLat; break;
      case 5: pLon = nmeaAngle(nf); break;
      case 6: if (nf[0] == 'W') pLon = -pLon; break;
      case 9: pDate = 0; for (uint8_t k = 0; k < nfl && k < 6; k++) pDate = pDate * 10 + (nf[k] - '0'); break;
    }
  }
  else if (ntype == 2)
  {
    if (nfi == 6) pQual = (uint8_t)atoi(nf);
    if (nfi == 7) pSats = (uint8_t)atoi(nf);
  }
}

void makeLocator(int32_t lat, int32_t lon, char *l)
{
  uint32_t x = (uint32_t)(lon + 180L * 60000L);
  uint32_t y = (uint32_t)(lat + 90L * 60000L);
  l[0] = 'A' + (char)(x / 1200000UL);
  l[1] = 'A' + (char)(y / 600000UL);
  l[2] = '0' + (char)((x % 1200000UL) / 120000UL);
  l[3] = '0' + (char)((y % 600000UL) / 60000UL);
  l[4] = 'A' + (char)((x % 120000UL) / 5000UL);
  l[5] = 'A' + (char)((y % 60000UL) / 2500UL);
  l[6] = 0;
}

void locatorChanged();

void nmeaDone()
{
  gps.data = 1;
  gps.lastData = millis();
  if (ntype == 2) { gps.sats = pSats; gps.quality = pQual; return; }
  if (ntype != 1) return;
  if (!pValid) { gps.fix = 0; return; }
  gps.fix = 1;
  gps.lastFix = millis();
  gps.utc = pTime;
  gps.date = pDate;
  gps.lat = pLat;
  gps.lon = pLon;
  // The RMC tells the time of the second that started at the last PPS edge (if a PPS came
  // in shortly before this sentence), otherwise the sentence itself marks the second.
  noInterrupts();
  uint32_t pm = ppsMs;
  uint8_t pc = ppsCount;
  interrupts();
  static uint8_t lastPc = 0;
  ppsUsed = (pc != lastPc) && (nDollar - pm < 1000UL);
  lastPc = pc;
  secMs = ppsUsed ? pm : nDollar;
  secUtc = pTime;
  timeSet = true;
  manualTime = false;
  char l[7];
  makeLocator(pLat, pLon, l);
  if (strncmp(l, gps.loc, 4)) { memcpy(gps.loc, l, 7); locatorChanged(); }
  else memcpy(gps.loc, l, 7);
}

void nmeaChar(char c)
{
  if (c == '$')
  {
    nstate = 1; ncs = 0; nfl = 0; nfi = 0; ntype = 0;
    noInterrupts();
    nDollar = dollarMs;
    interrupts();
    return;
  }
  switch (nstate)
  {
    case 1:
      if (c == '*') { nmeaField(); nstate = 2; return; }
      if (c == '\r' || c == '\n') { nstate = 0; return; }
      ncs ^= (uint8_t)c;
      if (c == ',') { nmeaField(); nfi++; nfl = 0; }
      else if (nfl < sizeof(nf) - 1) nf[nfl++] = c;
      return;
    case 2:
      ncsRx = (uint8_t)(hexVal(c) << 4);
      nstate = 3;
      return;
    case 3:
      ncsRx |= hexVal(c);
      nstate = 0;
      if (ncsRx == ncs) nmeaDone(); else gps.bad++;
      return;
  }
}

void gpsPoll()
{
  while (gpsTail != gpsHead)
  {
    char c = (char)gpsBuf[gpsTail];
    gpsTail = (uint8_t)((gpsTail + 1) % GPS_BUF);
    nmeaChar(c);
  }
  if (gpsOverrun) { gpsOverrun = 0; gpsOverruns++; }
}

// ---------------------------------------------------------------------------
//  Si5351 over I2C
// ---------------------------------------------------------------------------

void siWrite(uint8_t reg, const uint8_t *d, uint8_t n)
{
  Wire.beginTransmission(SI_ADDR);
  Wire.write(reg);
  Wire.write(d, n);
  uint8_t e = Wire.endTransmission();
  if (e) i2cErr = e;
}

void siWrite1(uint8_t reg, uint8_t v)
{
  siWrite(reg, &v, 1);
}

uint8_t siRead(uint8_t reg)
{
  Wire.beginTransmission(SI_ADDR);
  Wire.write(reg);
  uint8_t e = Wire.endTransmission();
  if (e) { i2cErr = e; return 0; }
  if (Wire.requestFrom((uint8_t)SI_ADDR, (uint8_t)1) != 1) { i2cErr = 4; return 0; }
  return Wire.read();
}

// a + b/c as the eight P1 / P2 / P3 registers of a PLL or multisynth (AN619).
void encodeDiv(uint8_t *r, uint32_t a, uint32_t b, uint32_t c, uint8_t rdiv, uint8_t divBy4)
{
  uint32_t t = (128UL * b) / c;
  uint32_t p1 = 128UL * a + t - 512;
  uint32_t p2 = 128UL * b - c * t;
  uint32_t p3 = c;
  if (divBy4) { p1 = 0; p2 = 0; p3 = 1; }
  r[0] = (uint8_t)(p3 >> 8);
  r[1] = (uint8_t)p3;
  r[2] = (uint8_t)((rdiv << 4) | (divBy4 ? 0x0C : 0) | ((p1 >> 16) & 0x03));
  r[3] = (uint8_t)(p1 >> 8);
  r[4] = (uint8_t)p1;
  r[5] = (uint8_t)(((p3 >> 12) & 0xF0) | ((p2 >> 16) & 0x0F));
  r[6] = (uint8_t)(p2 >> 8);
  r[7] = (uint8_t)p2;
}

// num / den as a + b / FRAC_C (rounded)
void splitFrac(uint64_t num, uint64_t den, uint32_t *a, uint32_t *b)
{
  uint64_t q = num / den;
  uint64_t rem = num - q * den;
  uint64_t f = (rem * FRAC_C + den / 2) / den;
  if (f >= FRAC_C) { q++; f = 0; }
  *a = (uint32_t)q;
  *b = (uint32_t)f;
}

// Output divider from PLL A for frequency f with R divider 2^rdiv.
bool planMs(uint64_t f, uint8_t rdiv, uint8_t *regs, uint64_t *act)
{
  uint32_t a, b;
  splitFrac(fpllA, f << rdiv, &a, &b);
  if (a < 8 || a > 2047) return false;
  encodeDiv(regs, a, b, FRAC_C, rdiv, 0);
  *act = (fpllA * FRAC_C / ((uint64_t)a * FRAC_C + b)) >> rdiv;
  return true;
}

// PLL B for frequency f behind an integer multisynth n (6 or 4).
bool planPll(uint64_t f, uint8_t n, uint8_t *regs, uint64_t *act)
{
  uint64_t vco = f * n;
  if (vco < VCO_MIN || vco > VCO_MAX) return false;
  uint32_t a, b;
  splitFrac(vco, xtalAct, &a, &b);
  encodeDiv(regs, a, b, FRAC_C, 0, 0);
  *act = xtalAct * ((uint64_t)a * FRAC_C + b) / FRAC_C / n;
  return true;
}

// The bytes keying has to write for tones 0..n-1: from the first one that differs up to
// and including the LAST register of the block. The Si5351 takes new divider values over
// only when that last register (P2[7:0]) is written - a change in an earlier byte alone is
// ignored (seen with a correction where only P2[15:8] differed: stuck on mark).
void setSpan(Plan &p, uint8_t n)
{
  uint8_t first = 8;
  for (uint8_t t = 1; t < n; t++)
    for (uint8_t k = 0; k < first; k++)
      if (p.tone[t][k] != p.tone[0][k]) { first = k; break; }
  p.first = first == 8 ? 0 : first;
  p.count = first == 8 ? 0 : 8 - first;
}

// Best fraction b / c for x / y (0 <= x < y) with c <= FRAC_C: continued fraction, the
// last convergent that fits or the semiconvergent after it, whichever is closer. x and y
// are scaled below 2^31 first: 32 bit arithmetic (small, fast); the fraction is then
// still known to 5e-10, far below 0.01 Hz on any output.
__attribute__((noinline)) void bestFrac(uint64_t x64, uint64_t y64, uint32_t *pb, uint32_t *pc)
{
  while (y64 >= 0x80000000ULL) { x64 >>= 1; y64 >>= 1; }
  uint32_t x = (uint32_t)x64, y = (uint32_t)y64;
  uint32_t h0 = 0, k0 = 1, h1 = 1, k1 = 0, n = x, d = y;
  while (d)
  {
    uint32_t q = n / d;
    if (k1 && q > FRAC_C / k1 + 1) q = FRAC_C / k1 + 1;    // past the limit anyway
    uint32_t k2 = q * k1 + k0;
    if (k2 > FRAC_C)
    {
      uint32_t t = (FRAC_C - k0) / k1;
      uint32_t hs = t * h1 + h0, ks = t * k1 + k0;
      int64_t e1 = (int64_t)h1 * y - (int64_t)k1 * x;
      int64_t es = (int64_t)hs * y - (int64_t)ks * x;
      if (e1 < 0) e1 = -e1;
      if (es < 0) es = -es;
      if ((uint64_t)es * k1 < (uint64_t)e1 * ks) { h1 = hs; k1 = ks; }
      break;
    }
    uint32_t h2 = q * h1 + h0;
    h0 = h1; k0 = k1; h1 = h2; k1 = k2;
    uint32_t rm = n - q * d;
    n = d;
    d = rm;
  }
  *pb = h1;
  *pc = k1;
}

// WSPR tone frequencies are in 0.01 Hz / 512: the tone spacing 12000 / 8192 Hz is then exact.
#define TONE_U     37500UL            // half a tone spacing = 375 / 512 Hz in these units

// Tone fu (0.01 Hz / 512) as registers with the best a + b / c: from PLL A with R divider
// 2^r, or (pllB) PLL B behind integer multisynth r. No 64 bit division (stack: this runs
// deep), the integer part is found bit by bit.
__attribute__((noinline)) bool planTone(uint64_t fu, uint8_t pllB, uint8_t r, uint8_t *regs)
{
  uint64_t num, den;
  uint16_t lo, hi;
  if (pllB)
  {
    num = fu * r;
    den = xtalAct << 9;
    lo = 15; hi = 90;
    if ((num >> 9) < VCO_MIN || (num >> 9) > VCO_MAX) return false;
  }
  else
  {
    num = fpllA << 9;
    den = fu << r;
    lo = 8; hi = 2048;
  }
  uint16_t a = 0;
  for (uint16_t bit = 2048; bit; bit >>= 1)
    if ((uint64_t)(a | bit) * den <= num) a |= bit;
  uint32_t b, c;
  bestFrac(num - (uint64_t)a * den, den, &b, &c);
  if (b >= c) { a++; b = 0; c = 1; }
  if (a < lo || a > hi || (a == hi && b)) return false;
  encodeDiv(regs, a, b, c, pllB ? 0 : r, 0);
  return true;
}

// What tone t of a plan makes, 0.01 Hz: the divider read back from its registers.
uint64_t toneAct(const Plan &p, uint8_t t)
{
  if (p.state != PS_RUN) return 0;
  const uint8_t *r = p.tone[t];
  uint64_t c = ((uint32_t)(r[5] & 0xF0) << 12) | ((uint16_t)r[0] << 8) | r[1];
  uint64_t p1 = ((uint32_t)(r[2] & 0x03) << 16) | ((uint16_t)r[3] << 8) | r[4];
  uint64_t p2 = ((uint32_t)(r[5] & 0x0F) << 16) | ((uint16_t)r[6] << 8) | r[7];
  uint64_t d = (p1 + 512) * c + p2;          // (a + b / c) * 128 c
  uint64_t m = 128 * c;
  if (!c || !d) return 0;
  if (p.pllB)
  {
    uint64_t q = d / m, rm = d % m;
    return (xtalAct * q + xtalAct * rm / m) / p.rdiv;
  }
  return (fpllA * m / d) >> p.rdiv;
}

void setKeyPins(uint8_t i, uint8_t k)
{
  digitalWrite(keyPin[i], k ? HIGH : LOW);
  // the LED follows the first beacon that is on the air
  for (uint8_t j = 0; j < NB; j++)
    if (plan[j].state == PS_RUN)
    {
      if (j == i) digitalWrite(LED_PIN, k ? HIGH : LOW);
      break;
    }
}

void outputOff(uint8_t i)
{
  oeShadow |= (1 << i);
  if (deviceFound)
  {
    siWrite1(R_OE, oeShadow);
    siWrite1(R_CLK_CTRL + i, 0x80);    // power down
  }
  digitalWrite(keyPin[i], LOW);
}

// Puts the key state of beacon i on the chip.
void applyKey(uint8_t i, uint8_t k)
{
  Plan &p = plan[i];
  uint8_t before = i2cErr;
  i2cErr = 0;
  if (cfg.b[i].mode == MODE_OOK)
  {
    if (k) oeShadow &= ~(1 << i); else oeShadow |= (1 << i);
    siWrite1(R_OE, oeShadow);
  }
  else if (p.count)
  {
    siWrite(p.base + p.first, p.tone[k ? T_MARK : T_SPACE] + p.first, p.count);
  }
  if (i2cErr) keyErrors++;
  else i2cErr = before;
  setKeyPins(i, k);
}

void wsprService(bool full);

// The main loop's half of the keying: called often, also while waiting for serial / EEPROM.
// full = false while printing or saving: deep in the stack, so no tone planning then.
void service(bool full = true)
{
  gpsPoll();
  if (cfg.op == OP_WSPR) { wsprService(full); return; }
  for (uint8_t i = 0; i < NB; i++)
  {
    if (plan[i].state != PS_RUN || !run[i].active) continue;
    uint8_t k = run[i].key;
    if (k != applied[i])
    {
      applied[i] = k;
      applyKey(i, k);
    }
  }
}

// ---------------------------------------------------------------------------
//  WSPR
// ---------------------------------------------------------------------------

// sync vector, bit k = sync bit of symbol k
const uint8_t wsprSync[21] PROGMEM = { 0x03, 0x71, 0xA4, 0x07, 0xA4, 0x40, 0xB3, 0x58, 0x58, 0x95, 0x34, 0x56, 0x04, 0xC9, 0xCD, 0xE2, 0xA0, 0x0C, 0x58, 0x63, 0x00 };

uint8_t wsym[41];              // the 162 channel symbols (0..3), 2 bits each
bool    wmsgOk = false;        // wsym holds a valid message
bool    wmsgDirty = false;     // the locator changed: encode again between transmissions
char    wlocUsed[5];           // the locator that is in wsym

struct WRun
{
  uint8_t  state;              // 0 idle, 1 waiting for the start of the slot, 2 sending
  uint8_t  sym;                // symbol on the air
  uint8_t  hold;               // 0 = run, 1..4 = hold tone 0..3
  uint8_t  force;              // send in the next slot whatever 'every' says
  uint16_t slot;               // slot of the transmission
  int16_t  offs;               // Hz offset of this transmission
};
WRun wrun[NB];
uint16_t wsprSent = 0;

uint32_t rngState = 0x12345678UL;
uint32_t rnd()
{
  uint32_t x = rngState;
  x ^= x << 13; x ^= x >> 17; x ^= x << 5;
  return rngState = x;
}

uint8_t wsymAt(uint8_t k)
{
  return (uint8_t)((wsym[k >> 2] >> ((k & 3) * 2)) & 3);
}

uint8_t wsprChar(char c)
{
  if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
  if (c >= 'A' && c <= 'Z') return (uint8_t)(c - 'A' + 10);
  return 36;                   // space
}

// The call as the six positions of a type 1 message; false if it does not fit.
bool callNorm(const char *in, char *c)
{
  uint8_t n = strlen(in);
  if (n < 3 || n > 6) return false;
  uint8_t k = 0;
  bool d1 = in[1] >= '0' && in[1] <= '9', d2 = in[2] >= '0' && in[2] <= '9';
  if (!d2 && d1) { if (n > 5) return false; c[k++] = ' '; }
  for (uint8_t j = 0; j < n; j++) c[k++] = in[j];
  while (k < 6) c[k++] = ' ';
  for (uint8_t j = 0; j < 6; j++)
  {
    char x = c[j];
    bool dig = x >= '0' && x <= '9', let = x >= 'A' && x <= 'Z', sp = x == ' ';
    if (j == 0 && !(dig || let || sp)) return false;
    if (j == 1 && !(dig || let)) return false;
    if (j == 2 && !dig) return false;
    if (j >= 3 && !(let || sp)) return false;
  }
  return true;
}

bool locOk(const char *l)
{
  return l[0] >= 'A' && l[0] <= 'R' && l[1] >= 'A' && l[1] <= 'R' &&
         l[2] >= '0' && l[2] <= '9' && l[3] >= '0' && l[3] <= '9';
}

bool dbmOk(int32_t d)
{
  uint8_t r = (uint8_t)(d % 10);
  return d >= 0 && d <= 60 && (r == 0 || r == 3 || r == 7);
}

// The locator for the message: from the GPS when wanted and known, else the fixed one.
const char *wsprLocator()
{
  if (cfg.locGps && gps.loc[0]) return gps.loc;
  return cfg.loc;
}

// Encodes call, locator and power into wsym (type 1 message).
bool wsprEncode()
{
  char c[6];
  const char *l = wsprLocator();
  wmsgOk = false;
  wmsgDirty = false;
  if (!callNorm(cfg.call, c) || !locOk(l) || !dbmOk(cfg.dbm)) return false;
  memcpy(wlocUsed, l, 4);
  wlocUsed[4] = 0;

  uint32_t n = wsprChar(c[0]);
  n = n * 36 + wsprChar(c[1]);
  n = n * 10 + wsprChar(c[2]);
  for (uint8_t k = 3; k < 6; k++) n = n * 27 + wsprChar(c[k]) - 10;
  uint32_t m = (179UL - 10UL * (uint8_t)(l[0] - 'A') - (uint8_t)(l[2] - '0')) * 180UL +
               10UL * (uint8_t)(l[1] - 'A') + (uint8_t)(l[3] - '0');
  m = m * 128 + cfg.dbm + 64;

  // convolutional code K = 32, rate 1/2 over 50 bits + 31 zero bits = 162 bits
  uint8_t cb[21];
  memset(cb, 0, sizeof(cb));
  uint32_t reg = 0;
  uint8_t o = 0;
  for (uint8_t k = 0; k < 81; k++)
  {
    uint8_t bit = 0;
    if (k < 28) bit = (uint8_t)((n >> (27 - k)) & 1);
    else if (k < 50) bit = (uint8_t)((m >> (49 - k)) & 1);
    reg = (reg << 1) | bit;
    if (__builtin_parityl(reg & 0xF2D05351UL)) cb[o >> 3] |= (uint8_t)(1 << (o & 7));
    o++;
    if (__builtin_parityl(reg & 0xE4613C47UL)) cb[o >> 3] |= (uint8_t)(1 << (o & 7));
    o++;
  }
  // interleave (bit reversed index) and merge with the sync vector
  memset(wsym, 0, sizeof(wsym));
  uint8_t pi = 0;
  for (uint16_t i = 0; i < 256 && pi < 162; i++)
  {
    uint8_t j = 0, x = (uint8_t)i;
    for (uint8_t b = 0; b < 8; b++) { j = (uint8_t)((j << 1) | (x & 1)); x >>= 1; }
    if (j >= 162) continue;
    uint8_t data = (cb[pi >> 3] >> (pi & 7)) & 1;
    pi++;
    uint8_t sy = (uint8_t)(((pgm_read_byte(&wsprSync[j >> 3]) >> (j & 7)) & 1) | (data << 1));
    wsym[j >> 2] |= (uint8_t)(sy << ((j & 3) * 2));
  }
  wmsgOk = true;
  return true;
}

void locatorChanged()
{
  if (cfg.locGps) wmsgDirty = true;
}

// The four tones of beacon i with an offset in Hz into p.tone[0..3].
bool wsprTones(uint8_t i, int16_t offs)
{
  Plan &p = plan[i];
  int64_t fc = ((int64_t)cfg.w[i].freq * 100 + (int32_t)offs * 100) * 512;
  for (uint8_t t = 0; t < 4; t++)
  {
    uint64_t fu = (uint64_t)(fc + (int32_t)(2 * t - 3) * (int32_t)TONE_U);
    if (!planTone(fu, p.pllB, p.rdiv, p.tone[t])) return false;
    gpsPoll();
  }
  setSpan(p, 4);
  return true;
}

void applyTone(uint8_t i, uint8_t t)
{
  Plan &p = plan[i];
  uint8_t before = i2cErr;
  i2cErr = 0;
  if (p.count) siWrite(p.base + p.first, p.tone[t] + p.first, p.count);
  if (i2cErr) keyErrors++;
  else i2cErr = before;
}

void wsprOutput(uint8_t i, bool on)
{
  if (on) oeShadow &= ~(1 << i); else oeShadow |= (1 << i);
  siWrite1(R_OE, oeShadow);
  setKeyPins(i, on);
}

void wsprStop(uint8_t i)
{
  wrun[i].state = 0;
  wsprOutput(i, false);
}

// Holds tone t (0..3) for measuring, or back to the schedule (t = 0xFF).
void wsprHold(uint8_t i, uint8_t t)
{
  WRun &w = wrun[i];
  w.state = 0;
  if (t == 0xFF)
  {
    w.hold = 0;
    wsprOutput(i, false);
    return;
  }
  if (w.offs) { w.offs = 0; wsprTones(i, 0); }
  w.hold = (uint8_t)(t + 1);
  applyTone(i, t);
  wsprOutput(i, true);
}

// Plans the WSPR beacon on output i; the output stays off until its slot comes.
void setupWspr(uint8_t i)
{
  Plan &p = plan[i];
  WsprCfg &w = cfg.w[i];
  if (!w.enable) return;
  if (!deviceFound) { p.state = PS_NODEV; return; }
  uint64_t fc = (uint64_t)w.freq * 100;
  uint64_t span = (uint64_t)w.spread * 100 + 300;
  if (fc < FOUT_MIN + span || fc + span > FOUT_MAX) { p.state = PS_FREQ; return; }
  uint64_t fhi = fc + span, flo = fc - span;
  uint8_t ctrl = 0x0C | (cfg.b[i].drive & 3);
  wrun[i].offs = 0;

  if (fhi * 8 <= fpllA)
  {
    uint8_t rdiv = 0;
    while (rdiv < 7 && fpllA / (flo << rdiv) > 2047) rdiv++;
    p.rdiv = rdiv;
    p.base = R_MS0 + 8 * i;
    if (!wsprTones(i, 0)) { p.state = PS_FREQ; return; }
    siWrite(p.base, p.tone[0], 8);
    siWrite1(R_CLK_CTRL + i, ctrl);
  }
  else
  {
    for (uint8_t j = 0; j < NB; j++)
      if (j != i && plan[j].state == PS_RUN && plan[j].pllB) { p.state = PS_PLLB; return; }
    p.pllB = 1;
    p.base = R_PLLB;
    p.rdiv = 6;
    if (!wsprTones(i, 0))
    {
      p.rdiv = 4;
      if (!wsprTones(i, 0)) { p.pllB = 0; p.state = PS_FREQ; return; }
    }
    uint8_t ms[8];
    encodeDiv(ms, p.rdiv, 0, 1, 0, p.rdiv == 4);
    siWrite(R_MS0 + 8 * i, ms, 8);
    siWrite(R_PLLB, p.tone[0], 8);
    siWrite1(R_CLK_CTRL + i, ctrl | 0x40 | 0x20);
    siWrite1(R_PLL_RST, 0x80);
  }
  p.state = PS_RUN;
}

// The schedule: called from service().
void wsprService(bool full)
{
  if (!timeSet) return;
  uint32_t now = utcMs();
  uint16_t slot = (uint16_t)(now / 120000UL);
  uint32_t within = now % 120000UL;

  bool busy = false;
  for (uint8_t i = 0; i < NB; i++)
  {
    Plan &p = plan[i];
    WRun &w = wrun[i];
    if (p.state != PS_RUN || w.hold) continue;
    if (w.state == 2)
    {
      if (slot != w.slot || within < 1000 || within - 1000 >= 110592UL) { wsprStop(i); wsprSent++; continue; }
      uint8_t sym = (uint8_t)((within - 1000) * 3UL / 2048UL);
      if (sym > w.sym && sym < 162) { w.sym = sym; applyTone(i, wsymAt(sym)); }
      busy = true;
      continue;
    }
    if (w.state == 1)
    {
      if (slot != w.slot) { wsprStop(i); continue; }
      if (within >= 1000)
      {
        w.state = 2;
        w.sym = 0;
        applyTone(i, wsymAt(0));
        wsprOutput(i, true);
      }
      busy = true;
      continue;
    }
    if (!full) continue;               // the slot start is checked again next time
    if (within < 900 && w.slot != slot && wmsgOk && timeValid())
    {
      uint8_t every = cfg.w[i].every ? cfg.w[i].every : 1;
      w.slot = slot;                    // decided for this slot
      if (w.force || rnd() % every == 0)
      {
        w.force = 0;
        int16_t offs = 0;
        uint8_t sp = cfg.w[i].spread;
        if (sp) offs = (int16_t)(rnd() % (2U * sp + 1)) - sp;
        if (offs != w.offs) { w.offs = offs; wsprTones(i, offs); }
        w.state = 1;
        w.sym = 0;
        setKeyPins(i, 1);               // key / PTT pin up to 1 s before the RF
        busy = true;
      }
    }
  }
  if (wmsgDirty && !busy && full) wsprEncode();
}

// Plans beacon i, writes it to the chip and starts it.
void setupCw(uint8_t i);

void setupBeacon(uint8_t i)
{
  stopRun(i);
  Plan &p = plan[i];
  p.state = PS_OFF;
  p.pllB = 0;
  p.count = 0;
  outputOff(i);
  wrun[i].state = 0;
  wrun[i].hold = 0;
  wrun[i].slot = 0xFFFF;
  if (cfg.op == OP_WSPR) setupWspr(i); else setupCw(i);
}

// The CW part of setupBeacon (own function: its locals are not on the stack for WSPR).
__attribute__((noinline)) void setupCw(uint8_t i)
{
  Plan &p = plan[i];
  BeaconCfg &b = cfg.b[i];
  if (!b.enable) return;
  if (!deviceFound) { p.state = PS_NODEV; return; }

  int64_t sp = (b.mode == MODE_OOK) ? (int64_t)b.freq : (int64_t)b.freq + b.shift;
  if (b.freq < FOUT_MIN || b.freq > FOUT_MAX || sp < (int64_t)FOUT_MIN || sp > (int64_t)FOUT_MAX)
  {
    p.state = PS_FREQ;
    return;
  }
  uint64_t fm = b.freq, fs = (uint64_t)sp;
  uint64_t fhi = fm > fs ? fm : fs, flo = fm > fs ? fs : fm;
  uint64_t act;
  uint8_t ctrl = 0x0C | (b.drive & 3);     // own multisynth, powered up, PLL A, fractional

  if (fhi * 8 <= fpllA)
  {
    uint8_t rdiv = 0;
    while (rdiv < 7 && fpllA / (flo << rdiv) > 2047) rdiv++;
    p.rdiv = rdiv;
    if (!planMs(fm, rdiv, p.tone[T_MARK], &act) || !planMs(fs, rdiv, p.tone[T_SPACE], &act))
    {
      p.state = PS_FREQ;
      return;
    }
    p.base = R_MS0 + 8 * i;
    siWrite(p.base, p.tone[T_MARK], 8);
    siWrite1(R_CLK_CTRL + i, ctrl);
  }
  else
  {
    for (uint8_t j = 0; j < NB; j++)
      if (j != i && plan[j].state == PS_RUN && plan[j].pllB) { p.state = PS_PLLB; return; }
    uint8_t n = 6;
    if (!planPll(fm, 6, p.tone[T_MARK], &act) || !planPll(fs, 6, p.tone[T_SPACE], &act))
    {
      n = 4;
      if (!planPll(fm, 4, p.tone[T_MARK], &act) || !planPll(fs, 4, p.tone[T_SPACE], &act))
      {
        p.state = PS_FREQ;
        return;
      }
    }
    uint8_t ms[8];
    encodeDiv(ms, n, 0, 1, 0, n == 4);
    siWrite(R_MS0 + 8 * i, ms, 8);
    p.pllB = 1;
    p.rdiv = n;
    p.base = R_PLLB;
    siWrite(R_PLLB, p.tone[T_MARK], 8);
    siWrite1(R_CLK_CTRL + i, ctrl | 0x40 | 0x20);   // integer multisynth, PLL B
    siWrite1(R_PLL_RST, 0x80);
  }

  // The bytes keying has to write: from the first one that differs up to and including
  // the LAST register of the block. The Si5351 takes new divider values over only when
  // that last register (P2[7:0]) is written - a change in an earlier byte alone is
  // ignored (seen with a correction where only P2[15:8] differed: stuck on mark).
  setSpan(p, 2);

  oeShadow &= ~(1 << i);
  siWrite1(R_OE, oeShadow);
  applied[i] = 1;                            // the mark registers are in
  p.state = PS_RUN;
  startRun(i);
}

void setupAll()
{
  for (uint8_t i = 0; i < NB; i++) stopRun(i);
  for (uint8_t i = 0; i < NB; i++) plan[i].state = PS_OFF;
  for (uint8_t i = 0; i < NB; i++) setupBeacon(i);
}

// Crystal with correction and PLL A from the configuration.
void calcReference()
{
  int64_t x = (int64_t)cfg.xtal * 100;
  xtalAct = (uint64_t)(x + x * cfg.corr / 1000000000LL);
  pllMult = (uint8_t)(900000000UL / cfg.xtal);
  if (pllMult & 1) pllMult--;               // even integer: integer mode PLL
  fpllA = xtalAct * pllMult;
}

// Starts the chip from scratch: all outputs off, PLL A on the crystal.
bool chipInit()
{
  for (uint8_t i = 0; i < NB; i++) { stopRun(i); plan[i].state = PS_OFF; }
  calcReference();
  Wire.beginTransmission(SI_ADDR);
  deviceFound = (Wire.endTransmission() == 0);
  if (!deviceFound) return false;

  for (uint16_t t = 0; t < 1000 && (siRead(R_STATUS) & 0x80); t++) delay(1);   // SYS_INIT
  oeShadow = 0xFF;
  siWrite1(R_OE, oeShadow);
  for (uint8_t r = 0; r < 8; r++) siWrite1(R_CLK_CTRL + r, 0x80);
  siWrite1(R_OEB_MASK, 0xFF);           // the OEB pin does not switch outputs
  siWrite1(R_PLL_SRC, 0x00);            // both PLLs from the crystal
  siWrite1(R_DIS_LO, 0x00);             // disabled outputs are low
  siWrite1(R_DIS_HI, 0x00);
  uint8_t load = cfg.load < 1 || cfg.load > 3 ? 3 : cfg.load;
  siWrite1(R_XTAL_CL, (uint8_t)((load << 6) | 0x12));
  siWrite1(R_SSC, siRead(R_SSC) & 0x7F); // spread spectrum off
  for (uint8_t r = 0; r < 6; r++) siWrite1(R_PHASE0 + r, 0);

  uint8_t regs[8];
  encodeDiv(regs, pllMult, 0, 1, 0, 0);
  siWrite(R_PLLA, regs, 8);
  siWrite(R_PLLB, regs, 8);
  siWrite1(R_CLK_CTRL + 6, 0xC0);       // CLK6 off, PLL A integer mode (FBA_INT)
  siWrite1(R_PLL_RST, 0xA0);
  return true;
}

// ---------------------------------------------------------------------------
//  Serial output that keeps the keying going while the buffer is full
// ---------------------------------------------------------------------------

class KeyedSerial : public Print
{
public:
  size_t write(uint8_t c)
  {
    while (Serial.availableForWrite() == 0) service(false);
    return Serial.write(c);
  }
};
KeyedSerial out;

void printU64(uint64_t v)
{
  char buf[21];
  uint8_t i = sizeof(buf) - 1;
  buf[i] = 0;
  do
  {
    buf[--i] = '0' + (uint8_t)(v % 10);
    v /= 10;
  } while (v && i);
  out.print(&buf[i]);
}

bool parseU64(const char *s, uint64_t *v)
{
  if (!s || !*s) return false;
  uint64_t x = 0;
  for (; *s; s++)
  {
    if (*s < '0' || *s > '9') return false;
    if (x > 1000000000000000000ULL) return false;
    x = x * 10 + (uint8_t)(*s - '0');
  }
  *v = x;
  return true;
}

bool parseI32(const char *s, int32_t lo, int32_t hi, int32_t *v)
{
  if (!s || !*s) return false;
  bool neg = false;
  if (*s == '-' || *s == '+') { neg = (*s == '-'); s++; }
  uint64_t x;
  if (!parseU64(s, &x) || x > 2147483647ULL) return false;
  int32_t r = neg ? -(int32_t)x : (int32_t)x;
  if (r < lo || r > hi) return false;
  *v = r;
  return true;
}

void ok() { out.println(F("OK")); }

void err(const __FlashStringHelper *why)
{
  out.print(F("ERR "));
  out.println(why);
}

// ---------------------------------------------------------------------------
//  EEPROM
// ---------------------------------------------------------------------------

uint8_t crc8(const uint8_t *p, uint16_t n)
{
  uint8_t crc = 0;
  while (n--)
  {
    crc ^= *p++;
    for (uint8_t i = 0; i < 8; i++)
      crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
  }
  return crc;
}

// The part that came with layout 2 (WSPR).
void wsprDefaults()
{
  cfg.op = OP_CW;
  strcpy_P(cfg.call, PSTR("NOCALL"));
  strcpy_P(cfg.loc, PSTR("JO22"));
  cfg.dbm = 10;
  cfg.locGps = 1;
  for (uint8_t i = 0; i < NB; i++)
  {
    cfg.w[i].freq = 14097100UL;      // 20 m, dial 14.0956 MHz + 1500 Hz
    cfg.w[i].enable = 0;
    cfg.w[i].every = 5;
    cfg.w[i].spread = 0;
  }
}

void cfgDefaults()
{
  memset(&cfg, 0, sizeof(cfg));
  cfg.magic = CFG_MAGIC;
  cfg.layout = CFG_LAYOUT;
  cfg.load = 2;                    // 8 pF, the usual Si5351 module crystal
  cfg.xtal = 25000000UL;
  for (uint8_t i = 0; i < NB; i++)
  {
    BeaconCfg &b = cfg.b[i];
    b.freq = 1000000000ULL;        // 10 MHz
    b.shift = -25000;              // -250 Hz
    b.mode = MODE_FSK;
    b.drive = 3;
    b.wpm = 12;
    b.carrier = 5;
    b.pause = 3;
    strcpy_P(b.text, PSTR("VVV DE NOCALL"));
  }
  wsprDefaults();
}

// Reads the EEPROM into cfg; false (and defaults) when there is nothing valid.
bool cfgLoad()
{
  for (uint16_t i = 0; i < sizeof(Config); i++) ((uint8_t *)&cfg)[i] = EEPROM.read(CFG_ADDR + i);
  bool good = false;
  if (cfg.magic == CFG_MAGIC && cfg.layout == CFG_LAYOUT &&
      crc8((const uint8_t *)&cfg, sizeof(Config) - 1) == cfg.crc) good = true;
  else if (cfg.magic == CFG_MAGIC && cfg.layout == 1)
  {
    // layout 1 (firmware 1.0.x): the CW part is the same, its crc sat where 'op' is now
    const uint16_t n1 = offsetof(Config, op);
    if (crc8((const uint8_t *)&cfg, n1) == ((const uint8_t *)&cfg)[n1])
    {
      wsprDefaults();
      cfg.layout = CFG_LAYOUT;
      good = true;
    }
  }
  if (good)
  {
    for (uint8_t i = 0; i < NB; i++) cfg.b[i].text[TEXT_MAX] = 0;
    cfg.call[CALL_MAX] = 0;
    cfg.loc[6] = 0;
    if (cfg.op > OP_WSPR) cfg.op = OP_CW;
    return true;
  }
  cfgDefaults();
  return false;
}

// Writes only the bytes that changed (3.3 ms each) and keeps keying meanwhile.
void cfgSave()
{
  cfg.crc = crc8((const uint8_t *)&cfg, sizeof(Config) - 1);
  for (uint16_t i = 0; i < sizeof(Config); i++)
  {
    uint8_t v = ((const uint8_t *)&cfg)[i];
    if (EEPROM.read(CFG_ADDR + i) != v) EEPROM.write(CFG_ADDR + i, v);
    service(false);
  }
}

// ---------------------------------------------------------------------------
//  Commands
// ---------------------------------------------------------------------------

#define MAX_TOK 11
char *tok[MAX_TOK];
uint8_t ntok;

char line[LINE_MAX + 1];
uint8_t lineLen = 0;
bool lineLong = false;

bool needArgs(uint8_t n)
{
  if (ntok < n + 1) { err(F("ARGS")); return false; }
  return true;
}

bool argBeacon(uint8_t idx, uint8_t *i)
{
  const char *s = tok[idx];
  if (s[0] < '0' || s[0] >= '0' + NB || s[1]) { err(F("BCN")); return false; }
  *i = (uint8_t)(s[0] - '0');
  return true;
}

bool argNum(uint8_t idx, int32_t lo, int32_t hi, int32_t *v)
{
  if (!parseI32(tok[idx], lo, hi, v)) { err(F("VALUE")); return false; }
  return true;
}

void printBeacon(uint8_t i)
{
  BeaconCfg &b = cfg.b[i];
  Plan &p = plan[i];
  out.print(F("BCN "));
  out.print(i);            out.print(' ');
  out.print(b.enable);     out.print(' ');
  out.print(b.mode);       out.print(' ');
  printU64(b.freq);        out.print(' ');
  out.print(b.shift);      out.print(' ');
  out.print(b.drive);      out.print(' ');
  out.print(b.wpm);        out.print(' ');
  out.print(b.carrier);    out.print(' ');
  out.println(b.pause);
  out.print(F("TEXT "));
  out.print(i);
  out.print(' ');
  out.println(b.text);
  out.print(F("PLAN "));
  out.print(i);            out.print(' ');
  out.print(p.state);      out.print(' ');
  out.print(p.pllB);       out.print(' ');
  bool w = cfg.op == OP_WSPR;
  printU64(toneAct(p, w ? 0 : T_MARK));   out.print(' ');
  printU64(toneAct(p, w ? 3 : T_SPACE));  out.println();
}

void printWspr(uint8_t i)
{
  WsprCfg &w = cfg.w[i];
  out.print(F("WSPR "));
  out.print(i);            out.print(' ');
  out.print(w.enable);     out.print(' ');
  out.print(w.freq);       out.print(' ');
  out.print(w.every);      out.print(' ');
  out.println(w.spread);
}

void printWmsg()
{
  out.print(F("WMSG "));
  out.print(cfg.call);     out.print(' ');
  out.print(cfg.loc);      out.print(' ');
  out.print(cfg.dbm);      out.print(' ');
  out.print(cfg.locGps);   out.print(' ');
  out.print(wmsgOk ? 1 : 0); out.print(' ');
  out.println(wmsgOk ? wlocUsed : "-");
}

void print2(uint8_t v)
{
  if (v < 10) out.print('0');
  out.print(v);
}

void printGps()
{
  out.print(F("GPS "));
  out.print(gps.data && millis() - gps.lastData < 3000 ? 1 : 0);    out.print(' ');
  out.print(gps.fix && millis() - gps.lastFix < 3000 ? 1 : 0);      out.print(' ');
  out.print(gps.sats);     out.print(' ');
  if (timeSet)
  {
    uint32_t t = utcMs() / 1000;
    print2((uint8_t)(t / 3600)); print2((uint8_t)(t / 60 % 60)); print2((uint8_t)(t % 60));
  }
  else out.print('-');
  out.print(' ');
  out.print(gps.date);     out.print(' ');
  out.print(gps.lat);      out.print(' ');
  out.print(gps.lon);      out.print(' ');
  out.print(gps.loc[0] ? gps.loc : "-"); out.print(' ');
  out.print(ppsUsed && millis() - ppsMs < 3000 ? 1 : 0);           out.print(' ');
  out.print(timeValid() ? 1 : 0); out.print(' ');
  out.print(gps.bad);      out.print(' ');
  out.println(gpsOverruns);
}

void printConfig()
{
  out.print(F("REF "));
  out.print(cfg.xtal);     out.print(' ');
  out.print(cfg.load);     out.print(' ');
  out.print(cfg.corr);     out.print(' ');
  out.print(pllMult);      out.print(' ');
  printU64(fpllA);         out.println();
  out.print(F("MODE "));
  out.println(cfg.op == OP_WSPR ? F("WSPR") : F("CW"));
  printWmsg();
  for (uint8_t i = 0; i < NB; i++) printWspr(i);
  for (uint8_t i = 0; i < NB; i++) printBeacon(i);
}

void printStatus()
{
  uint8_t s = deviceFound ? siRead(R_STATUS) : 0;
  out.print(F("STATUS "));
  out.print(deviceFound ? 1 : 0);    out.print(' ');
  out.print((s >> 7) & 1);           out.print(' ');   // SYS_INIT
  out.print((s >> 5) & 1);           out.print(' ');   // LOL_A
  out.print((s >> 6) & 1);           out.print(' ');   // LOL_B
  out.print((s >> 3) & 1);           out.print(' ');   // LOS_XTAL
  out.println(keyErrors);
  for (uint8_t i = 0; i < NB; i++)
  {
    Run &r = run[i];
    out.print(F("RUN "));
    out.print(i);                  out.print(' ');
    out.print(plan[i].state);      out.print(' ');
    out.print(r.hold);             out.print(' ');
    out.print(r.key);              out.print(' ');
    out.print(r.stage);            out.print(' ');
    out.println(r.pos);
  }
  printGps();
  if (cfg.op == OP_WSPR)
  {
    // WRUN i planState state(0 idle,1 waiting,2 sending) hold sym offsetHz secondsToNextSlot sent
    uint32_t next = 0;
    if (timeSet) next = (120000UL - utcMs() % 120000UL) / 1000UL;
    for (uint8_t i = 0; i < NB; i++)
    {
      WRun &w = wrun[i];
      out.print(F("WRUN "));
      out.print(i);                  out.print(' ');
      out.print(plan[i].state);      out.print(' ');
      out.print(w.state);            out.print(' ');
      out.print(w.hold);             out.print(' ');
      out.print(w.sym);              out.print(' ');
      out.print(w.offs);             out.print(' ');
      out.print(next);               out.print(' ');
      out.println(wsprSent);
    }
  }
}

// TEXT i <text>: everything after "TEXT i " is the text, spaces included.
void cmdText(char *s)
{
  // s points behind "TEXT"
  while (*s == ' ' || *s == '\t' || *s == ',') s++;
  if (*s < '0' || *s >= '0' + NB || (s[1] && s[1] != ' ' && s[1] != '\t' && s[1] != ','))
  {
    err(F("BCN"));
    return;
  }
  uint8_t i = (uint8_t)(*s - '0');
  s++;
  if (*s) s++;                         // the one separator after the number
  uint8_t n = 0;
  for (const char *p = s; *p; p++, n++)
  {
    if (n >= TEXT_MAX) { err(F("LONG")); return; }
    if (!textCharOk(*p)) { err(F("CHAR")); return; }
  }
  stopRun(i);
  memcpy(cfg.b[i].text, s, n);
  cfg.b[i].text[n] = 0;
  if (plan[i].state == PS_RUN) startRun(i);
  ok();
}

// "TEXT n " + text: the text goes straight into the beacon text, character by character
// (no 200 character line buffer - RAM). A bad character empties the text and gives ERR.
int8_t  textTo = -1;
uint8_t textN;
uint8_t textErr;               // 0, 1 = CHAR, 2 = LONG

bool isSep(char c) { return c == ' ' || c == '\t' || c == ','; }

void textStart()
{
  char t0 = line[0] & 0xDF, t1 = line[1] & 0xDF, t2 = line[2] & 0xDF, t3 = line[3] & 0xDF;
  if (t0 != 'T' || t1 != 'E' || t2 != 'X' || t3 != 'T' || !isSep(line[4]) ||
      line[5] < '0' || line[5] >= '0' + NB || !isSep(line[6])) return;
  textTo = (int8_t)(line[5] - '0');
  textN = 0;
  textErr = 0;
  stopRun((uint8_t)textTo);
  lineLen = 0;
}

void textChar(char c)
{
  uint8_t i = (uint8_t)textTo;
  char *t = cfg.b[i].text;
  if (c != '\r' && c != '\n')
  {
    if (c >= 'a' && c <= 'z') c -= 32;
    if (textN >= TEXT_MAX) textErr = 2;
    else if (!textCharOk(c)) { if (!textErr) textErr = 1; }
    else if (!textErr) t[textN++] = c;
    return;
  }
  textTo = -1;
  if (textErr) textN = 0;
  t[textN] = 0;
  if (plan[i].state == PS_RUN && cfg.op == OP_CW) startRun(i);
  if (textErr == 1) err(F("CHAR"));
  else if (textErr == 2) err(F("LONG"));
  else ok();
}

void handleLine(char *s)
{
  for (char *p = s; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
  while (*s == ' ' || *s == '\t') s++;
  if (!*s) return;

  if (!strncmp(s, "TEXT", 4) && (s[4] == ' ' || s[4] == '\t' || s[4] == ','))
  {
    cmdText(s + 4);
    return;
  }

  ntok = 0;
  char *p = strtok(s, " \t,");
  while (p && ntok < MAX_TOK) { tok[ntok++] = p; p = strtok(NULL, " \t,"); }
  if (ntok == 0) return;
  const char *cmd = tok[0];
  uint8_t i;
  int32_t v;

  if (!strcmp(cmd, "ID?") || !strcmp(cmd, "ID"))
  {
    out.print(F("ID " FW_NAME " " FW_VERSION " "));
    out.print(deviceFound ? 1 : 0);
    out.print(' ');
    out.print(NB);
    out.print(' ');
    out.println(TEXT_MAX);
    ok();
  }
  else if (!strcmp(cmd, "PING")) ok();
  else if (!strcmp(cmd, "HELP") || !strcmp(cmd, "?"))
  {
    out.println(F("# ID? PING CFG? STATUS? SAVE LOAD DEFAULTS"));
    out.println(F("# REF xtalHz load(1=6pF,2=8pF,3=10pF) corrPpb"));
    out.println(F("# BCN n on mode(0=FSK,1=OOK) freq shift drive(0..3) wpm carrierS pauseS"));
    out.println(F("#     freq and shift in 0.01 Hz, n = 0..2 (CLK0..CLK2)"));
    out.println(F("# TEXT n text   (<AR> = prosign)"));
    out.println(F("# KEY n 0=run,1=hold mark,2=hold space (CW)"));
    out.println(F("# KEY n 0=run,1..4=hold tone 0..3,5=send next slot (WSPR)"));
    out.println(F("# MODE CW|WSPR   WSPR n on freqHz every spreadHz"));
    out.println(F("# WMSG call locator dBm locFromGps(0/1)   WSYM?   GPS?"));
    out.println(F("# TIME hhmmss[.sss] (UTC, without GPS: valid 1 hour)   MEM?"));
    ok();
  }
  else if (!strcmp(cmd, "CFG?") || !strcmp(cmd, "CFG"))
  {
    printConfig();
    ok();
  }
  else if (!strcmp(cmd, "STATUS?") || !strcmp(cmd, "STATUS"))
  {
    i2cErr = 0;
    printStatus();
    ok();
  }
  else if (!strcmp(cmd, "REF"))
  {
    int32_t x, l, c;
    if (!needArgs(3) || !argNum(1, 10000000L, 40000000L, &x) || !argNum(2, 1, 3, &l) ||
        !argNum(3, -1000000L, 1000000L, &c)) return;
    cfg.xtal = (uint32_t)x;
    cfg.load = (uint8_t)l;
    cfg.corr = c;
    i2cErr = 0;
    chipInit();
    setupAll();
    if (!deviceFound) err(F("NODEV")); else if (i2cErr) err(F("I2C")); else ok();
  }
  else if (!strcmp(cmd, "BCN"))
  {
    uint64_t f;
    int32_t en, mode, shift, drv, wpm, car, pau;
    if (!needArgs(9) || !argBeacon(1, &i) || !argNum(2, 0, 1, &en) || !argNum(3, 0, 1, &mode)) return;
    if (!parseU64(tok[4], &f) || f > FOUT_MAX) { err(F("VALUE")); return; }
    if (!argNum(5, -10000000L, 10000000L, &shift) || !argNum(6, 0, 3, &drv) || !argNum(7, 5, 60, &wpm) ||
        !argNum(8, 0, 255, &car) || !argNum(9, 0, 255, &pau)) return;
    BeaconCfg &b = cfg.b[i];
    b.enable = (uint8_t)en;
    b.mode = (uint8_t)mode;
    b.freq = f;
    b.shift = shift;
    b.drive = (uint8_t)drv;
    b.wpm = (uint8_t)wpm;
    b.carrier = (uint8_t)car;
    b.pause = (uint8_t)pau;
    i2cErr = 0;
    setupBeacon(i);
    printBeacon(i);
    if (i2cErr) err(F("I2C")); else ok();
  }
  else if (!strcmp(cmd, "KEY"))
  {
    if (!needArgs(2) || !argBeacon(1, &i) || !argNum(2, 0, cfg.op == OP_WSPR ? 5 : 2, &v)) return;
    if (plan[i].state != PS_RUN) { err(F("OFF")); return; }
    if (cfg.op == OP_WSPR)
    {
      if (v == 5) { wsprHold(i, 0xFF); wrun[i].force = 1; }
      else wsprHold(i, v ? (uint8_t)(v - 1) : 0xFF);
      ok();
      return;
    }
    if (v == 0)
    {
      run[i].hold = 0;
      startRun(i);
    }
    else run[i].hold = (uint8_t)v;
    ok();
  }
  else if (!strcmp(cmd, "MODE"))
  {
    if (!needArgs(1)) return;
    uint8_t op;
    if (!strcmp(tok[1], "CW") || !strcmp(tok[1], "0")) op = OP_CW;
    else if (!strcmp(tok[1], "WSPR") || !strcmp(tok[1], "1")) op = OP_WSPR;
    else { err(F("VALUE")); return; }
    cfg.op = op;
    i2cErr = 0;
    setupAll();
    if (i2cErr) err(F("I2C")); else ok();
  }
  else if (!strcmp(cmd, "WSPR"))
  {
    uint64_t f;
    int32_t en, every, spread;
    if (!needArgs(5) || !argBeacon(1, &i) || !argNum(2, 0, 1, &en)) return;
    if (!parseU64(tok[3], &f) || f < 8000 || f > 200000000ULL) { err(F("VALUE")); return; }
    if (!argNum(4, 1, 99, &every) || !argNum(5, 0, 100, &spread)) return;
    WsprCfg &w = cfg.w[i];
    w.enable = (uint8_t)en;
    w.freq = (uint32_t)f;
    w.every = (uint8_t)every;
    w.spread = (uint8_t)spread;
    i2cErr = 0;
    if (cfg.op == OP_WSPR) setupBeacon(i);
    printWspr(i);
    printBeacon(i);
    if (i2cErr) err(F("I2C")); else ok();
  }
  else if (!strcmp(cmd, "WMSG"))
  {
    char c[6];
    int32_t d, g;
    if (!needArgs(4)) return;
    if (strlen(tok[1]) > CALL_MAX || !callNorm(tok[1], c)) { err(F("CALL")); return; }
    uint8_t ll = strlen(tok[2]);
    if ((ll != 4 && ll != 6) || !locOk(tok[2])) { err(F("LOC")); return; }
    if (!argNum(3, 0, 60, &d)) return;
    if (!dbmOk(d)) { err(F("DBM")); return; }
    if (!argNum(4, 0, 1, &g)) return;
    for (uint8_t k = 0; k < NB; k++) if (wrun[k].state) wsprStop(k);
    strcpy(cfg.call, tok[1]);
    strcpy(cfg.loc, tok[2]);
    cfg.dbm = (uint8_t)d;
    cfg.locGps = (uint8_t)g;
    wsprEncode();
    printWmsg();
    ok();
  }
  else if (!strcmp(cmd, "WSYM?") || !strcmp(cmd, "WSYM"))
  {
    out.print(F("WSYM "));
    if (!wmsgOk) out.print('-');
    else for (uint8_t k = 0; k < 162; k++) out.print((char)('0' + wsymAt(k)));
    out.println();
    ok();
  }
  else if (!strcmp(cmd, "GPS?") || !strcmp(cmd, "GPS"))
  {
    printGps();
    ok();
  }
  else if (!strcmp(cmd, "TIME"))
  {
    // TIME hhmmss[.sss] UTC from the PC, for a beacon without GPS (valid 1 hour)
    if (!needArgs(1)) return;
    const char *t = tok[1];
    uint8_t n = 0;
    while (t[n] >= '0' && t[n] <= '9') n++;
    if (n != 6) { err(F("VALUE")); return; }
    uint8_t h = (t[0] - '0') * 10 + (t[1] - '0');
    uint8_t m = (t[2] - '0') * 10 + (t[3] - '0');
    uint8_t sc = (t[4] - '0') * 10 + (t[5] - '0');
    if (h > 23 || m > 59 || sc > 59) { err(F("VALUE")); return; }
    uint16_t ms = 0;
    if (t[6] == '.')
      for (uint8_t k = 7, d = 100; k < 10 && t[k] >= '0' && t[k] <= '9'; k++, d /= 10) ms += (t[k] - '0') * d;
    if (gps.lastFix && millis() - gps.lastFix < HOLDOVER_MS) { err(F("GPS")); return; }
    secUtc = h * 3600UL + m * 60UL + sc;
    secMs = millis() - ms;
    timeSet = true;
    manualTime = true;
    manualMs = millis();
    ok();
  }
  else if (!strcmp(cmd, "MEM?") || !strcmp(cmd, "MEM"))
  {
    uint8_t here;
    out.print(F("MEM "));
    out.print((uint16_t)(&here - &__bss_end));
    out.print(' ');
    out.println(stackUntouched());
    ok();
  }
  else if (!strcmp(cmd, "RD"))
  {
    if (!needArgs(1) || !argNum(1, 0, 255, &v)) return;
    i2cErr = 0;
    uint8_t val = siRead((uint8_t)v);
    out.print(F("REG "));
    out.print(v);
    out.print(' ');
    out.println(val);
    if (i2cErr) err(F("I2C")); else ok();
  }
  else if (!strcmp(cmd, "SAVE"))
  {
    cfgSave();
    ok();
  }
  else if (!strcmp(cmd, "LOAD"))
  {
    bool stored = cfgLoad();
    wsprEncode();
    i2cErr = 0;
    chipInit();
    setupAll();
    if (!stored) err(F("NOCFG")); else if (!deviceFound) err(F("NODEV")); else ok();
  }
  else if (!strcmp(cmd, "DEFAULTS"))
  {
    cfgDefaults();
    wsprEncode();
    chipInit();
    setupAll();
    ok();
  }
  else
  {
    err(F("UNKNOWN"));
  }
}

// ---------------------------------------------------------------------------

void setup()
{
  paintStack();
  pinMode(LED_PIN, OUTPUT);
  for (uint8_t i = 0; i < NB; i++) pinMode(keyPin[i], OUTPUT);
  Serial.begin(38400);
  Wire.begin();
  Wire.setClock(400000);
  Wire.setWireTimeout(25000, true);     // a stuck bus must not hang the beacon

  cfgLoad();
  wsprEncode();
  rngState ^= ((uint32_t)analogRead(A0) << 16) ^ ((uint32_t)analogRead(A1) << 8) ^ analogRead(A2) ^ micros();
  if (!rngState) rngState = 1;
  chipInit();
  setupAll();
  timerStart();
  gpsStart();

  out.print(F("READY " FW_NAME " " FW_VERSION " "));
  out.println(deviceFound ? 1 : 0);
}

void loop()
{
  service();

  // a Si5351 that comes (back) later, e.g. powered separately: check every 2 s
  static uint32_t lastProbe = 0;
  if (!deviceFound && millis() - lastProbe > 2000)
  {
    lastProbe = millis();
    Wire.beginTransmission(SI_ADDR);
    if (Wire.endTransmission() == 0)
    {
      chipInit();
      setupAll();
    }
  }

  while (Serial.available())
  {
    char ch = (char)Serial.read();
    if (textTo >= 0)
    {
      textChar(ch);
      service();
      continue;
    }
    if (ch == '\r' || ch == '\n')
    {
      if (lineLen || lineLong)
      {
        line[lineLen] = 0;
        if (lineLong) err(F("LONG"));
        else handleLine(line);
        lineLen = 0;
        lineLong = false;
      }
    }
    else if (lineLen < LINE_MAX)
    {
      line[lineLen++] = ch;
      if (lineLen == 7) textStart();
    }
    else lineLong = true;
    service();
  }
}
