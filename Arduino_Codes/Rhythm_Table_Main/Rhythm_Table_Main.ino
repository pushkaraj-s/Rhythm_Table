/*
  Rhythm_Table_Main: small electronic piano

  Stack (bottom to top):
    Arduino Uno R3
    Adafruit "Music Maker" MP3 Shield (#1790, VS1053)
    Adafruit 12-key capacitive touch shield (MPR121, #2024)

  Touching pad 0..11 plays NOTE00.MP3 .. NOTE11.MP3 from the SD card.
  The note plays to its end (about 1 s). Touching another pad cuts it off and
  starts the new note (one note at a time, the chip cannot mix MP3 files).

  Requirements:
    - The MIDI jumper on the Music Maker must be OPEN (not soldered).
    - The 12 NOTExx.MP3 files are in the top folder of the SD card.
    - Libraries: Adafruit VS1053, Adafruit MPR121, Adafruit BusIO.

  Serial Monitor (115200 baud): + louder, - quieter, v volume, h help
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
const uint8_t NUM_PADS    = 12;
const uint8_t POLL_MS     = 5;      // how often the pads are read
const uint8_t VOLUME_STEP = 5;      // 5 steps = 2.5 dB
const uint8_t QUIETEST    = 120;    // -60 dB

// VS1053 volume is attenuation: 0 = loudest, bigger = quieter
uint8_t volume = 30;

Adafruit_VS1053_FilePlayer player(SHIELD_RESET, SHIELD_CS, SHIELD_DCS, DREQ, CARDCS);
Adafruit_MPR121 touch = Adafruit_MPR121();

uint16_t lastTouched = 0;

// Builds "NOTE00.MP3" .. "NOTE11.MP3" for a pad number
void noteFileName(uint8_t pad, char *name) {
  strcpy(name, "NOTE00.MP3");
  name[4] = '0' + pad / 10;
  name[5] = '0' + pad % 10;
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

void playPad(uint8_t pad) {
  char name[11];
  noteFileName(pad, name);

  stopNote();

  Serial.print(F("Pad "));
  Serial.print(pad);
  Serial.print(F(" -> "));
  Serial.println(name);

  if (!player.startPlayingFile(name)) {
    Serial.println(F("  Could not open that file. Check the SD card."));
  }
}

void printVolume() {
  Serial.print(F("Volume: -"));
  Serial.print(volume / 2);
  Serial.print((volume % 2) ? F(".5") : F(".0"));
  Serial.println(F(" dB"));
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
  Serial.println(F("\nRhythm Table piano"));

  if (!player.begin()) halt(F("VS1053 not found. Check the shield is seated."));
  Serial.println(F("MP3 shield found."));

  if (!SD.begin(CARDCS)) halt(F("SD card failed or not present."));
  Serial.println(F("SD card OK."));

  // Report any missing note files
  uint8_t missing = 0;
  for (uint8_t i = 0; i < NUM_PADS; i++) {
    char name[11];
    noteFileName(i, name);
    if (!SD.exists(name)) {
      Serial.print(F("Missing file: "));
      Serial.println(name);
      missing++;
    }
  }
  if (missing == NUM_PADS) halt(F("No note files on the card."));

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
  Serial.println(F("Ready. Touch a pad (0..11)."));
}

void loop() {
  handleSerial();

  uint16_t now = touch.touched();
  uint16_t newTouches = now & ~lastTouched;   // pads that were just touched
  lastTouched = now;

  // If several pads are touched at the same instant, play the lowest one
  for (uint8_t i = 0; i < NUM_PADS; i++) {
    if (newTouches & (1 << i)) {
      playPad(i);
      break;
    }
  }

  delay(POLL_MS);
}
