/*
  Rhythm_Table_Modes: two-mode electronic piano

  Stack (bottom to top):
    Arduino Uno R3
    Adafruit "Music Maker" MP3 Shield (#1790, VS1053)
    Adafruit 12-key capacitive touch shield (MPR121, #2024)

  Pads 0..7 play sounds from the SD card. What they play depends on the mode:
    Piano mode  : pad 0..7 -> NOTE00.MP3 .. NOTE07.MP3
    Music mode  : pad 0..7 -> MUSIC01.MP3 .. MUSIC08.MP3 (8-10 second pieces)

  Mode buttons (arcade buttons, each between the pin and GND):
    D8 -> Piano mode
    D9 -> Music mode
  Pads 8..11 are not used. The table starts in Piano mode.

  Button LEDs (12 V, switched by a relay module). The LED of the current
  mode stays on; the other is off:
    D5  -> relay IN1 (Piano button LED)
    D10 -> relay IN2 (Music button LED)
  Relay module: VCC to 5V, GND to GND. For each LED: 12 V + -> relay COM,
  relay NO -> LED +, LED - -> 12 V supply -. Keep 12 V off the Arduino pins.

  A sound plays to its end. Touching another pad cuts it off and starts the
  new sound (one sound at a time). Switching mode stops the current sound.

  Requirements:
    - The MIDI jumper on the Music Maker must be OPEN (not soldered).
    - NOTE00..NOTE07.MP3 and MUSIC01..MUSIC08.MP3 are in the top folder of the SD card.
    - Libraries: Adafruit VS1053, Adafruit MPR121, Adafruit BusIO.

  Volume knob: potentiometer wiper on A0, outer legs on 5V and GND
  (clockwise = louder). Serial +/- also work until the knob is moved.

  Serial Monitor (115200 baud): + louder, - quieter, v volume, t touch data, h help
*/

#include <SPI.h>
#include <SD.h>
#include <Wire.h>
#include <Adafruit_VS1053.h>
#include <Adafruit_MPR121.h>

// ---------- Music Maker shield pins ----------
#define SHIELD_RESET  -1   // VS1053 reset is tied to the Arduino reset
#define SHIELD_CS      7   // VS1053 command chip select
#define SHIELD_DCS     6   // VS1053 data chip select
#define CARDCS         4   // microSD chip select
#define DREQ           3   // VS1053 data request (interrupt pin)

// ---------- Settings ----------
const uint8_t MPR121_ADDR = 0x5A;   // default touch shield address
const uint8_t TOUCH_TH    = 12;     // lower = more sensitive
const uint8_t RELEASE_TH  = 6;      // must be lower than TOUCH_TH
const uint8_t NUM_PADS    = 12;     // pads on the touch shield
const uint8_t NUM_SOUNDS  = 8;      // pads 0..7 play sounds
const uint8_t POLL_MS     = 5;      // how often the pads are read

// ---------- Mode buttons and their LEDs ----------
const uint8_t NUM_BUTTONS = 2;                       // 0 = Piano, 1 = Music
const uint8_t BUTTON_PINS[NUM_BUTTONS] = { 8, 9 };
const uint8_t RELAY_PINS[NUM_BUTTONS]  = { 5, 10 };
const uint8_t DEBOUNCE_MS = 30;
// This relay module switches on with HIGH. If the wrong LED is lit for a mode
// (both inverted), swap these two values.
const uint8_t RELAY_ON  = HIGH;
const uint8_t RELAY_OFF = LOW;

// ---------- False-touch protection (neighbouring pads) ----------
// Touching one pad can also disturb the pads next to it. To avoid playing the
// wrong pad:
//  1. SETTLE_MS: after a first touch, wait this long and see which pads are
//     touched, then keep only the STRONGEST touch (biggest signal drop).
//  2. LOCKOUT_MS: after a pad triggers, ignore new touches for this long.
//  3. A new touch right next to a pad that is still held is ignored.
// If real touches feel late, lower SETTLE_MS. If wrong pads still trigger,
// raise SETTLE_MS / LOCKOUT_MS or raise TOUCH_TH above.
const uint8_t  SETTLE_MS  = 30;
const uint16_t LOCKOUT_MS = 150;

// ---------- Smooth music transitions (Music mode only) ----------
// Cutting an MP3 mid-sound makes a click. In Music mode we fade the old track
// out, flush the decoder, then fade the new track in. Piano mode is unchanged.
const uint8_t FADE_OUT_MS  = 30;    // old track fades to silence over this time
const uint8_t FADE_IN_MS   = 25;    // new track fades in over this time
const uint8_t FADE_STEP_MS = 3;     // time between volume steps
const uint8_t MUTE_VOLUME  = 254;   // chip volume register value for silence
const uint8_t VOLUME_STEP = 5;      // 5 steps = 2.5 dB
const uint8_t QUIETEST    = 120;    // -60 dB

// ---------- Volume knob (potentiometer) ----------
// Wiper to A0, outer legs to 5V and GND. Turn clockwise = louder.
// (If it works backwards, swap the two outer legs.)
const uint8_t  VOLUME_POT   = A0;
const uint8_t  POT_POLL_MS  = 30;   // how often the knob is read
const uint8_t  POT_QUIETEST = 60;   // knob range: 0 (loudest) .. 60 = -30 dB (quietest)
const uint8_t  POT_DEADBAND = 2;    // ignore changes smaller than this (stops flicker)

// VS1053 volume is attenuation: 0 = loudest, bigger = quieter
uint8_t volume = 30;
uint8_t lastPotVolume = 30;         // last volume that came from the knob
uint32_t lastPotRead = 0;

Adafruit_VS1053_FilePlayer player(SHIELD_RESET, SHIELD_CS, SHIELD_DCS, DREQ, CARDCS);
Adafruit_MPR121 touch = Adafruit_MPR121();

uint16_t lastTouched = 0;

enum Mode { PIANO_MODE, MUSIC_MODE };
Mode mode = PIANO_MODE;

// Builds the file name for a pad in the given mode:
//   Piano: pad 0 -> "NOTE00.MP3"    Music: pad 0 -> "MUSIC01.MP3"
void soundFileName(Mode m, uint8_t pad, char *name) {
  if (m == PIANO_MODE) {
    strcpy(name, "NOTE00.MP3");
    name[4] = '0' + pad / 10;
    name[5] = '0' + pad % 10;
  } else {
    strcpy(name, "MUSIC00.MP3");
    name[5] = '0' + (pad + 1) / 10;
    name[6] = '0' + (pad + 1) % 10;
  }
}

void halt(const __FlashStringHelper *msg) {
  Serial.println(msg);
  while (true) delay(100);
}

// Stop the note that is playing so the next one starts cleanly.
// Following the VS1053 datasheet, we ask the chip to cancel and keep feeding
// it data until it confirms (or 100 ms pass).
void stopNote() {
  if (player.stopped()) return;

  noInterrupts();
  uint16_t mode = player.sciRead(VS1053_REG_MODE);
  player.sciWrite(VS1053_REG_MODE, mode | VS1053_MODE_SM_CANCEL);
  interrupts();

  uint32_t start = millis();
  while (!player.stopped() && millis() - start < 100) {
    player.feedBuffer();
    noInterrupts();
    mode = player.sciRead(VS1053_REG_MODE);
    interrupts();
    if (!(mode & VS1053_MODE_SM_CANCEL)) break;
  }
  player.stopPlaying();
}

bool musicActive = false;   // true while a Music mode track was started

// Set the chip volume without colliding with the background feeder
void setChipVolume(uint8_t v) {
  noInterrupts();
  player.setVolume(v, v);
  interrupts();
}

// Move the chip volume smoothly from one value to another
void fadeVolume(uint8_t from, uint8_t to, uint8_t totalMs) {
  uint8_t steps = totalMs / FADE_STEP_MS;
  if (steps == 0) steps = 1;
  for (uint8_t k = 1; k <= steps; k++) {
    setChipVolume((uint8_t)((int)from + ((int)to - (int)from) * k / steps));
    delay(FADE_STEP_MS);
  }
}

// After a cancel, send the "end fill" bytes the datasheet asks for (2052 of
// them) so the decoder is completely flushed before the next track.
void flushDecoder() {
  noInterrupts();
  player.sciWrite(VS1053_REG_WRAMADDR, 0x1E06);   // endFillByte location
  uint8_t fill = player.sciRead(VS1053_REG_WRAM) & 0xFF;
  interrupts();

  uint8_t chunk[32];
  memset(chunk, fill, sizeof(chunk));
  for (uint8_t i = 0; i < 65; i++) {              // 65 x 32 = 2080 bytes
    uint32_t start = millis();
    while (!player.readyForData() && millis() - start < 20) { }
    player.playData(chunk, sizeof(chunk));
  }
}

// Stop a Music track without a click: fade out, cancel, flush, restore volume
void stopMusicSmooth() {
  if (!musicActive) return;
  musicActive = false;
  if (player.stopped()) { setChipVolume(volume); return; }

  fadeVolume(volume, MUTE_VOLUME, FADE_OUT_MS);   // 1. fade out

  noInterrupts();                                 // 2. ask the chip to cancel
  uint16_t m = player.sciRead(VS1053_REG_MODE);
  player.sciWrite(VS1053_REG_MODE, m | VS1053_MODE_SM_CANCEL);
  interrupts();
  uint32_t start = millis();
  while (!player.stopped() && millis() - start < 100) {
    player.feedBuffer();
    noInterrupts();
    m = player.sciRead(VS1053_REG_MODE);
    interrupts();
    if (!(m & VS1053_MODE_SM_CANCEL)) break;
  }
  player.stopPlaying();                           // closes the file
  flushDecoder();                                 // 3. flush the decoder

  setChipVolume(volume);                          // back to normal (nothing is playing)
}

// Start a Music track silent, then fade it in
bool startMusicSmooth(const char *name) {
  setChipVolume(MUTE_VOLUME);
  bool ok = player.startPlayingFile(name);
  if (ok) {
    musicActive = true;
    fadeVolume(MUTE_VOLUME, volume, FADE_IN_MS);
  } else {
    setChipVolume(volume);
  }
  return ok;
}

void playPad(uint8_t pad) {
  char name[12];
  soundFileName(mode, pad, name);

  if (mode == MUSIC_MODE) stopMusicSmooth();
  else                    stopNote();

  Serial.print(F("Pad "));
  Serial.print(pad);
  Serial.print(F(" -> "));
  Serial.println(name);

  bool ok = (mode == MUSIC_MODE) ? startMusicSmooth(name)
                                 : player.startPlayingFile(name);
  if (!ok) {
    Serial.println(F("  Could not open that file. Check the SD card."));
  }
}

// Light the LED of the current mode and turn the other one off
void showMode() {
  for (uint8_t i = 0; i < NUM_BUTTONS; i++) {
    bool active = (i == 0) == (mode == PIANO_MODE);
    digitalWrite(RELAY_PINS[i], active ? RELAY_ON : RELAY_OFF);
  }
}

void setMode(Mode m) {
  if (m == mode) return;          // already in this mode
  if (musicActive) stopMusicSmooth();
  else             stopNote();
  mode = m;
  showMode();
  Serial.println(mode == PIANO_MODE ? F("Mode: PIANO") : F("Mode: MUSIC"));
}

bool     buttonDown[NUM_BUTTONS]    = { false, false };  // debounced state
bool     buttonReading[NUM_BUTTONS] = { false, false };  // last raw state
uint32_t buttonChange[NUM_BUTTONS]  = { 0, 0 };

void setupButtons() {
  for (uint8_t i = 0; i < NUM_BUTTONS; i++) {
    pinMode(BUTTON_PINS[i], INPUT_PULLUP);
    digitalWrite(RELAY_PINS[i], RELAY_OFF);   // set before OUTPUT: no flash at start
    pinMode(RELAY_PINS[i], OUTPUT);
  }
  showMode();                                 // Piano LED on at start
}

// A new press selects the mode (setMode also switches the LEDs)
void updateButtons() {
  for (uint8_t i = 0; i < NUM_BUTTONS; i++) {
    bool pressed = digitalRead(BUTTON_PINS[i]) == LOW;
    if (pressed != buttonReading[i]) {
      buttonReading[i] = pressed;
      buttonChange[i] = millis();
    }
    if (pressed == buttonDown[i] || millis() - buttonChange[i] < DEBOUNCE_MS) continue;
    buttonDown[i] = pressed;
    if (pressed) setMode(i == 0 ? PIANO_MODE : MUSIC_MODE);
  }
}

void printVolume() {
  Serial.print(F("Volume: -"));
  Serial.print(volume / 2);
  Serial.print((volume % 2) ? F(".5") : F(".0"));
  Serial.println(F(" dB"));
}

// Knob position as a chip volume value: fully counter-clockwise = POT_QUIETEST,
// fully clockwise = 0 (loudest). Averages 4 readings to reduce noise.
uint8_t readPotVolume() {
  uint16_t sum = 0;
  for (uint8_t i = 0; i < 4; i++) sum += analogRead(VOLUME_POT);
  uint16_t raw = sum / 4;                                   // 0..1023
  return (uint8_t)((uint32_t)(1023 - raw) * POT_QUIETEST / 1023);
}

// Apply the knob when it has moved. Serial +/- still work until the knob moves.
void updateVolumeKnob() {
  if (millis() - lastPotRead < POT_POLL_MS) return;
  lastPotRead = millis();

  uint8_t v = readPotVolume();
  if (abs((int)v - (int)lastPotVolume) < POT_DEADBAND) return;
  lastPotVolume = v;
  volume = v;
  setChipVolume(volume);
  printVolume();
}

void printHelp() {
  Serial.println(F("Commands: + louder, - quieter, v volume, t touch data, h help"));
}

// Live numbers for each pad. "drop" is baseline minus reading: it should be
// near 0 untouched and rise above TOUCH_TH while the pad is touched.
void printTouchData() {
  for (uint8_t i = 0; i < NUM_PADS; i++) {
    Serial.print(F("Pad "));
    Serial.print(i);
    Serial.print(F(": baseline "));
    Serial.print(touch.baselineData(i));
    Serial.print(F("  reading "));
    Serial.print(touch.filteredData(i));
    Serial.print(F("  drop "));
    Serial.println((int)touch.baselineData(i) - (int)touch.filteredData(i));
  }
}

void handleSerial() {
  if (!Serial.available()) return;
  char c = Serial.read();
  if (c == '+' || c == '-') {
    if (c == '+') volume = (volume > VOLUME_STEP) ? volume - VOLUME_STEP : 0;
    else          volume = min(volume + VOLUME_STEP, QUIETEST);
    noInterrupts();
    player.setVolume(volume, volume);
    interrupts();
    printVolume();
  } else if (c == 'v') {
    printVolume();
  } else if (c == 't') {
    printTouchData();
  } else if (c == 'h') {
    printHelp();
  }
}

void setup() {
  Serial.begin(115200);
  Serial.println(F("\nRhythm Table modes"));
  setupButtons();

  if (!player.begin()) halt(F("VS1053 not found. Check the shield is seated."));
  Serial.println(F("MP3 shield found."));

  if (!SD.begin(CARDCS)) halt(F("SD card failed or not present."));
  Serial.println(F("SD card OK."));

  // Report any missing sound files
  uint8_t missing = 0;
  for (uint8_t m = PIANO_MODE; m <= MUSIC_MODE; m++) {
    for (uint8_t i = 0; i < NUM_SOUNDS; i++) {
      char name[12];
      soundFileName((Mode)m, i, name);
      if (!SD.exists(name)) {
        Serial.print(F("Missing file: "));
        Serial.println(name);
        missing++;
      }
    }
  }
  if (missing == 2 * NUM_SOUNDS) halt(F("No sound files on the card."));

  volume = lastPotVolume = readPotVolume();   // start at the knob position
  player.setVolume(volume, volume);
  if (!player.useInterrupt(VS1053_FILEPLAYER_PIN_INT)) {
    halt(F("DREQ pin is not an interrupt pin."));
  }

  // Do not touch the pads while this runs: the sensor measures its baseline
  // Same settings as Capacitive_Sensor_Test: auto configuration ON (last
  // argument), so the chip tunes the charge current and time for each pad.
  delay(500);
  if (!touch.begin(MPR121_ADDR, &Wire, TOUCH_TH, RELEASE_TH, true)) {
    halt(F("Touch shield not found."));
  }
  Wire.setWireTimeout(25000, true);
  delay(100);                              // let auto config + baseline settle
  lastTouched = touch.touched();
  Serial.println(F("Touch shield found."));

  printVolume();
  printHelp();
  Serial.println(F("Mode: PIANO"));
  Serial.println(F("Ready. Pads 0..7 play, buttons choose Piano or Music mode."));
}

// Pads that do something: sound pads 0..7
const uint16_t USED_PADS = 0x00FF;

bool     settling    = false;    // waiting for the touch to settle
uint16_t settleMask  = 0;        // pads that were newly touched in this window
uint32_t settleStart = 0;
uint32_t lastTrigger = 0;

// How hard a pad is touched: baseline minus current reading
int padStrength(uint8_t i) {
  return (int)touch.baselineData(i) - (int)touch.filteredData(i);
}

// Called once the touch has settled: pick the one pad that was really touched
void decideTouch(uint16_t now) {
  uint16_t candidates = settleMask & now;                // still touched
  uint16_t held = now & USED_PADS & ~settleMask;         // touched before this window

  if (millis() - lastTrigger < LOCKOUT_MS) return;       // too soon after the last one

  int8_t best = -1;
  int bestStrength = 0;
  for (uint8_t i = 0; i < NUM_PADS; i++) {
    if (!(candidates & (1 << i))) continue;
    // ignore a pad right next to a pad that is still held
    if ((i > 0 && (held & (1 << (i - 1)))) || (held & (1 << (i + 1)))) continue;
    int st = padStrength(i);
    if (best < 0 || st > bestStrength) { best = i; bestStrength = st; }
  }
  if (best < 0) return;

  lastTrigger = millis();
  playPad(best);

  Serial.print(F("  (signal "));
  Serial.print(bestStrength);
  Serial.println(')');
}

void loop() {
  handleSerial();
  updateVolumeKnob();
  updateButtons();

  uint16_t now = touch.touched();
  uint16_t newTouches = now & ~lastTouched & USED_PADS;  // pads just touched
  lastTouched = now;

  if (newTouches) {
    if (!settling) { settling = true; settleStart = millis(); settleMask = 0; }
    settleMask |= newTouches;
  }
  if (settling && millis() - settleStart >= SETTLE_MS) {
    settling = false;
    decideTouch(now);
  }

  delay(POLL_MS);
}
