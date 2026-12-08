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

#define FW_NAME    "SI5351-BEACON"
#define FW_VERSION "1.0.1"

#define NB         3          // beacons = outputs CLK0..CLK2
#define TEXT_MAX   200
#define LINE_MAX   (TEXT_MAX + 16)
#define CFG_MAGIC  0xBEAC
#define CFG_LAYOUT 1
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

struct Config
{
  uint16_t  magic;
  uint8_t   layout;
  uint8_t   load;     // crystal load: 1 = 6 pF, 2 = 8 pF, 3 = 10 pF
  uint32_t  xtal;     // Hz
  int32_t   corr;     // ppb: the crystal runs this much fast (+) or slow (-)
  BeaconCfg b[NB];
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
  uint8_t  first;     // first byte that differs between mark and space
  uint8_t  count;     // bytes from there to the end of the block (the last one latches)
  uint8_t  mark[8];
  uint8_t  space[8];
  uint64_t markAct;   // what comes out, 0.01 Hz
  uint64_t spaceAct;
};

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

ISR(TIMER1_COMPA_vect)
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
    siWrite(p.base + p.first, (k ? p.mark : p.space) + p.first, p.count);
  }
  if (i2cErr) keyErrors++;
  else i2cErr = before;
  setKeyPins(i, k);
}

// The main loop's half of the keying: called often, also while waiting for serial / EEPROM.
void service()
{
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

// Plans beacon i, writes it to the chip and starts it.
void setupBeacon(uint8_t i)
{
  stopRun(i);
  Plan &p = plan[i];
  BeaconCfg &b = cfg.b[i];
  p.state = PS_OFF;
  p.pllB = 0;
  p.count = 0;
  p.markAct = p.spaceAct = 0;
  outputOff(i);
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
  uint8_t ctrl = 0x0C | (b.drive & 3);     // own multisynth, powered up, PLL A, fractional

  if (fhi * 8 <= fpllA)
  {
    uint8_t rdiv = 0;
    while (rdiv < 7 && fpllA / (flo << rdiv) > 2047) rdiv++;
    if (!planMs(fm, rdiv, p.mark, &p.markAct) || !planMs(fs, rdiv, p.space, &p.spaceAct))
    {
      p.state = PS_FREQ;
      return;
    }
    p.base = R_MS0 + 8 * i;
    siWrite(p.base, p.mark, 8);
    siWrite1(R_CLK_CTRL + i, ctrl);
  }
  else
  {
    for (uint8_t j = 0; j < NB; j++)
      if (j != i && plan[j].state == PS_RUN && plan[j].pllB) { p.state = PS_PLLB; return; }
    uint8_t n = 6;
    if (!planPll(fm, 6, p.mark, &p.markAct) || !planPll(fs, 6, p.space, &p.spaceAct))
    {
      n = 4;
      if (!planPll(fm, 4, p.mark, &p.markAct) || !planPll(fs, 4, p.space, &p.spaceAct))
      {
        p.state = PS_FREQ;
        return;
      }
    }
    uint8_t ms[8];
    encodeDiv(ms, n, 0, 1, 0, n == 4);
    siWrite(R_MS0 + 8 * i, ms, 8);
    p.pllB = 1;
    p.base = R_PLLB;
    siWrite(R_PLLB, p.mark, 8);
    siWrite1(R_CLK_CTRL + i, ctrl | 0x40 | 0x20);   // integer multisynth, PLL B
    siWrite1(R_PLL_RST, 0x80);
  }

  // The bytes keying has to write: from the first one that differs up to and including
  // the LAST register of the block. The Si5351 takes new divider values over only when
  // that last register (P2[7:0]) is written - a change in an earlier byte alone is
  // ignored (seen with a correction where only P2[15:8] differed: stuck on mark).
  uint8_t first = 8;
  for (uint8_t k = 0; k < 8; k++)
    if (p.mark[k] != p.space[k]) { first = k; break; }
  p.first = first == 8 ? 0 : first;
  p.count = first == 8 ? 0 : 8 - first;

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
    while (Serial.availableForWrite() == 0) service();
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
}

// Reads the EEPROM into cfg; false (and defaults) when there is nothing valid.
bool cfgLoad()
{
  for (uint16_t i = 0; i < sizeof(Config); i++) ((uint8_t *)&cfg)[i] = EEPROM.read(CFG_ADDR + i);
  if (cfg.magic == CFG_MAGIC && cfg.layout == CFG_LAYOUT &&
      crc8((const uint8_t *)&cfg, sizeof(Config) - 1) == cfg.crc)
  {
    for (uint8_t i = 0; i < NB; i++) cfg.b[i].text[TEXT_MAX] = 0;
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
    service();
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
  printU64(p.markAct);     out.print(' ');
  printU64(p.spaceAct);    out.println();
}

void printConfig()
{
  out.print(F("REF "));
  out.print(cfg.xtal);     out.print(' ');
  out.print(cfg.load);     out.print(' ');
  out.print(cfg.corr);     out.print(' ');
  out.print(pllMult);      out.print(' ');
  printU64(fpllA);         out.println();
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
    out.println(F("# KEY n 0=run,1=hold mark,2=hold space"));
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
    if (!needArgs(2) || !argBeacon(1, &i) || !argNum(2, 0, 2, &v)) return;
    if (plan[i].state != PS_RUN) { err(F("OFF")); return; }
    if (v == 0)
    {
      run[i].hold = 0;
      startRun(i);
    }
    else run[i].hold = (uint8_t)v;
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
    i2cErr = 0;
    chipInit();
    setupAll();
    if (!stored) err(F("NOCFG")); else if (!deviceFound) err(F("NODEV")); else ok();
  }
  else if (!strcmp(cmd, "DEFAULTS"))
  {
    cfgDefaults();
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
  pinMode(LED_PIN, OUTPUT);
  for (uint8_t i = 0; i < NB; i++) pinMode(keyPin[i], OUTPUT);
  Serial.begin(38400);
  Wire.begin();
  Wire.setClock(400000);
  Wire.setWireTimeout(25000, true);     // a stuck bus must not hang the beacon

  cfgLoad();
  chipInit();
  setupAll();
  timerStart();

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
    else if (lineLen < LINE_MAX) line[lineLen++] = ch;
    else lineLong = true;
    service();
  }
}
