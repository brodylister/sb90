/*
  STEP 2 - An accurate beat                    (paper first, then code; 2 to 3 hours)

  GOAL
    One short pulse per beat on CLICK_PIN, at any tempo from 30.0 to 999.9 BPM,
    with drift inside 0.1 BPM and jitter you have measured. No display, no
    buttons, no subdivisions yet. Tempo is typed into the Serial Monitor.

  DO THE PAPER EXERCISE IN THE BUILD-STEPS DOC BEFORE WRITING ANY CODE.
  The numbers you work out there go into the TODOs below.

  RULES
    - Tempo is an integer in tenths of a BPM (1200 means 120.0). No floats in
      timing code. (The test harness uses one float to parse what you type.
      That is fine: it is not timing code.)
    - No division inside a handler.
    - Schedule each beat from the previous IDEAL beat time, never from "now".
    - Do not touch Timer0.

  NAMES YOU MAY NEED (depends on the method you chose on paper)
    Everything from step 1, plus:
    Normal mode (WGM = 0), TCNTn, OCRnA / OCRnB / OCRnC
    COMnx1:0 and the "Compare Output Mode, non-PWM" table
    TIFRn and OCFnA (how do you clear a flag?)
    uint32_t arithmetic and the UL suffix on constants

  PASS CHECK
    See the build-steps doc. In short: correct period on the scope at 30.0,
    120.0 and 999.9; no hiccup when the tempo changes; a drift log over 20
    minutes; a jitter number from the scope.
*/

#include <util/atomic.h>

// ---------- your design decisions (from the paper exercise) ----------

#define LAP_MIN_CYCLES_LOOKAHEAD 10000   // if the next beat is less than MAX + this many cycles away, the scheduler will split 
                                        // the interval into two laps. This is to avoid a too-short lap that might get missed. 
                                        // handler will not schedule a lap for less than this many cycles (10000 = 40 ms)
#define LAP_MIN_CYCLES_SPLIT 32768      // if the lookahead is too small, the next lap will be this value. the lap afterwards (last lap) will be the remainder.
#define FIRST_LAP_CYCLES 5000           // the very first lap after setup will be this many cycles, so the first click is close to immediate. (5000 = 20 ms)
#define CLICK_LAP_CYCLES 500            // the lap during which the click is playing will be this many cycles (500 = 2 ms)


const uint32_t TIMER_HZ = 250000;        // TODO: counts per second of the timer you chose
const uint16_t TEMPO_MIN = 1;       // tenths of a BPM
const uint16_t TEMPO_MAX = 9999;

const uint8_t CLICK_PIN = 11;       // scope channel 1. OC1A
const uint8_t PROBE_PIN = 22;       // scope channel 2: high while your handler runs (PINA0)

// ---------- shared between main code and the handler ----------

// TODO: declare what the handler needs in order to schedule the next beat.
//       Mark each one volatile. Put a comment beside every one that is wider
//       than one byte.
volatile uint32_t currCountsToNextBeat = 125000;  // (wider than one byte)
volatile uint32_t tempoCounts = 0;      // number of timer counts per beat (wider than one byte)
volatile uint8_t  nextMatchIsBeat = 0;      // handler sets it when the next beat is near (the compare value is less than max)

volatile uint8_t  beatFlag  = 0;    // handler sets it, loop() clears it
volatile uint32_t beatCount = 0;    // handler increments it once per beat

// ---------- tempo to timing numbers (main code only) ----------

// TODO: write a function that turns a tempo in tenths of a BPM into the
//       number or numbers your method needs. This is where the division lives.
//       Watch for 32-bit overflow in the intermediate product.


void setTempo(uint16_t tempoTenths) {
  // TODO 1: clamp to TEMPO_MIN .. TEMPO_MAX
  if (tempoTenths < TEMPO_MIN) tempoTenths = TEMPO_MIN;
  if (tempoTenths > TEMPO_MAX) tempoTenths = TEMPO_MAX;
  // TODO 2: compute the new timing numbers (interrupts stay ON for this)
  uint32_t temp = TIMER_HZ * 600UL + ( tempoTenths / 2 );    // 600 = 60 * 10, to convert tenths of a BPM into seconds per beat
  temp /= tempoTenths;                // prescaler lower than 64 would need 64 bit arithmetic
  // TODO 3: hand them to the handler so it can never see half of an update
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
    tempoCounts = temp - 1; // the handler counts from 0 to OCR1A, inclusive, so subtract 1
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(CLICK_PIN, OUTPUT);
  pinMode(PROBE_PIN, OUTPUT);

  // TODO 4: timer setup. Decide what the very first beat should do:
  //         click at once, or one interval after start?
  

  noInterrupts();
  // Configure timer1:
  // CS1[2:0] = 0b011 for prescale 64. This gives us 250kHz clock.
  // For mode 4 (Clear Timer on Compare (CTC)) WGM1[3:0] = 0b0100
  TCCR1B = 0; // Stops timer. CS = 0, WGM13 = 0
  TCCR1A = 0; // clears default. WGM11 = 0, WGM10 = 0
  TCNT1 = 0; // timer starts at zero
  OCR1A = FIRST_LAP_CYCLES; // will click after defined value.
  TCCR1A |=  (1 << COM1A1) | (1 << COM1A0); // COM1A1 = 1, COM1A0 = 1 (last lap behavior so it clicks now)
  TCCR1B |=  (1 << WGM12); // wgm12 = 1
  TIMSK1 |=  (1 << OCIE1A); // interrupt enable for compare match A
  TIFR1 =  (1 << OCF1A); // clear the compare match A flag
  interrupts();
  setTempo(1200);

  // start the clock!
  TCCR1B |=  (1 << CS11) | (1 << CS10); // cs11 = 1, cs10 = 1
}

/*
Lap sequence (for the handler to schedule the next beat):
  1. first lap: FIRST_LAP_CYCLES
  2. click lap: CLICK_LAP_CYCLES
  3. last lap: tempoCounts - CLICK_LAP_CYCLES - 1
  4. repeat from step 2
*/

// TODO 5: the handler. Raise PROBE_PIN on entry and lower it on exit.
//         It must: produce or arm the click, work out when the next beat is
//         due, increment beatCount, and set beatFlag.
//         How does the click pulse END? Decide who is responsible for that.

ISR(TIMER1_COMPA_vect) {  // runs every time the timer reaches the compare value (usually 65536 unless tempo > 228)
  PINA = (1 << PINA0);    // toggle PROBE_PIN

  if (nextMatchIsBeat) {
    nextMatchIsBeat = 0;
    beatFlag = 1;
    beatCount += 1;
    TCCR1A &= ~(1 << COM1A0);                                   // disarm the click (the timer hardware will drive the pin low)
    OCR1A = CLICK_LAP_CYCLES;                                   // schedule the next interval
    currCountsToNextBeat = tempoCounts - CLICK_LAP_CYCLES - 1;  // decrement the remaining counts to the next beat
                                                                // tempoCounts is one less, CLICK is 1 less, so subtract 1 more to account for the current interval
  } else if (currCountsToNextBeat > (65535 + LAP_MIN_CYCLES_LOOKAHEAD)) {  // the next beat is more than one interval + lookahead away, so schedule the next interval
    OCR1A = 65535;                                              // schedule the next interval
    currCountsToNextBeat -= 65536;                              // decrement the remaining counts to the next beat
  } else if (currCountsToNextBeat > 65535) {                    // SPLIT: calculated lap would be too small, split the next two
    OCR1A = LAP_MIN_CYCLES_SPLIT;                               // schedule the next interval
    currCountsToNextBeat -= LAP_MIN_CYCLES_SPLIT + 1;           // decrement the remaining counts to the next beat
  } else {                                                      // the next beat is less than one interval away
    OCR1A = currCountsToNextBeat - 1;                           // schedule the next beat
    nextMatchIsBeat = 1;                                        // set the beat flag, next handler run will click
    TCCR1A |= (1 << COM1A0);                                    // arm the click (the timer hardware will drive the pin high)
  }

  PINA = (1 << PINA0);  // toggle PROBE_PIN
}

void loop() {
  // ----- deliberately slow main code: leave it in while you test -----
  delay(37);

  // ----- test harness (provided): type 120.0 or 999.9 and press Enter -----
  if (Serial.available()) {
    float bpm = Serial.parseFloat();
    while (Serial.available()) Serial.read();
    if (bpm > 0) {
      uint16_t t = (uint16_t)(bpm * 10.0 + 0.5);
      setTempo(t);
      Serial.print(F("tempo (tenths) = "));
      Serial.println(t);
    }
  }

  // ----- drift log (provided): turn on "Show timestamp" in the Serial Monitor -----
  // Prints one line each time the beat count passes another multiple of 100.
  static uint32_t nextReport = 0;
  if (beatFlag) {
    beatFlag = 0;
    uint32_t n;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { n = beatCount; }
    if (n >= nextReport) {
      Serial.print(F("beat "));
      Serial.println(n);
      nextReport = (n / 100 + 1) * 100;
    }
  }
}
