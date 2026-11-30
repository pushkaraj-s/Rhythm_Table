/*************************************************** 
  This is an example for the Adafruit VS1053 Codec Breakout

  Designed specifically to work with the Adafruit VS1053 Codec Breakout 
  ----> https://www.adafruit.com/products/1381

  Adafruit invests time and resources providing this open source code, 
  please support Adafruit and open-source hardware by purchasing 
  products from Adafruit!

  Written by Limor Fried/Ladyada for Adafruit Industries.  
  BSD license, all text above must be included in any redistribution
 ****************************************************/

// define the pins used
#define VS1053_RX  2 // This is the pin that connects to the RX pin on VS1053

#define VS1053_RESET 9 // This is the pin that connects to the RESET pin on VS1053
// If you have the Music Maker shield, you don't need to connect the RESET pin!

// If you're using the VS1053 breakout:
// Don't forget to connect the GPIO #0 to GROUND and GPIO #1 pin to 3.3V
// If you're using the Music Maker shield:
// Don't forget to connect the GPIO #1 pin to 3.3V and the RX pin to digital #2

// See http://www.vlsi.fi/fileadmin/datasheets/vs1053.pdf Pg 31
#define VS1053_BANK_DEFAULT 0x00
#define VS1053_BANK_DRUMS1 0x78
#define VS1053_BANK_DRUMS2 0x7F
#define VS1053_BANK_MELODY 0x79

// See http://www.vlsi.fi/fileadmin/datasheets/vs1053.pdf Pg 32 for more!
#define VS1053_GM1_OCARINA 80

#define MIDI_NOTE_ON  0x90
#define MIDI_NOTE_OFF 0x80
#define MIDI_CHAN_MSG 0xB0
#define MIDI_CHAN_BANK 0x00
#define MIDI_CHAN_VOLUME 0x07
#define MIDI_CHAN_PROGRAM 0xC0

#if defined(__AVR_ATmega328__) || defined(__AVR_ATmega328P__)
  #include <SoftwareSerial.h>
  // TX only, the 'rx' side is never used. The example used pin 0 for it, but
  // pin 0 is also the USB Serial RX pin, which stopped Serial Monitor input
  // from working. D8 is free on both shields.
  SoftwareSerial VS1053_MIDI(8, 2);
#else
  // on a Mega/Leonardo you may have to change the pin to one that 
  // software serial support uses OR use a hardware serial port!
  #define VS1053_MIDI Serial1
#endif

// ---------- How MIDI bytes reach the VS1053 ----------
// 1 = over SPI (SDI), the same link the MP3 player uses. No D2 wiring needed.
//     The VS1053 datasheet (section 10.10) allows MIDI on SDI in real-time
//     MIDI mode when every MIDI byte is sent with a 0x00 byte in front.
// 0 = over D2 -> RX at 31250 baud (Adafruit's original method).
// The MIDI jumper (GPIO1 -> 3.3V) must be soldered for both.
#define MIDI_OVER_SPI 1

#include <SPI.h>
#include <Adafruit_VS1053.h>

// Music Maker shield pins
#define SHIELD_RESET  -1   // VS1053 reset is tied to the Arduino reset
#define SHIELD_CS      7   // SCI chip select (control)
#define SHIELD_DCS     6   // SDI chip select (data)
#define DREQ           3   // VS1053 "ready for data"
#define CARDCS         4   // SD card chip select, kept HIGH so the card stays off the bus

Adafruit_VS1053 vs1053(SHIELD_RESET, SHIELD_CS, SHIELD_DCS, DREQ);

// Print the raw VS1053 registers so we can see whether SPI is talking.
// All 0x0000 or all 0xFFFF means the chip is not answering on SPI.
void printHex(const __FlashStringHelper* name, uint16_t v) {
  Serial.print(name);
  Serial.print(F("0x"));
  if (v < 0x1000) Serial.print('0');
  if (v < 0x100)  Serial.print('0');
  if (v < 0x10)   Serial.print('0');
  Serial.println(v, HEX);
}

void printChipRegisters() {
  printHex(F("  MODE   = "), vs1053.sciRead(VS1053_REG_MODE));
  printHex(F("  STATUS = "), vs1053.sciRead(VS1053_REG_STATUS));
  printHex(F("  CLOCKF = "), vs1053.sciRead(VS1053_REG_CLOCKF));
  printHex(F("  VOLUME = "), vs1053.sciRead(VS1053_REG_VOLUME));
  Serial.print(F("  DREQ pin = "));
  Serial.println(digitalRead(DREQ) ? F("HIGH (ready)") : F("LOW (busy)"));
}

// Send one MIDI byte to the VS1053.
void midiByte(uint8_t b) {
#if MIDI_OVER_SPI
  uint8_t pair[2] = { 0x00, b };            // 0x00 prefix required on SDI
  uint32_t start = millis();
  while (!vs1053.readyForData()) {          // wait for DREQ, but never forever
    if (millis() - start > 50) break;
  }
  vs1053.playData(pair, 2);
#else
  VS1053_MIDI.write(b);
#endif
}



uint32_t round_count = 0;
uint8_t  volume = 127;      // MIDI channel volume, 0 (silent) .. 127 (loudest)
bool     paused = false;
const uint8_t VOLUME_STEP = 16;

// Instruments to cycle through (General MIDI numbers 1..128, datasheet page 32)
const uint8_t INSTRUMENTS[] = { 1, 5, 12, 13, 25, 41, 57, 74, 80, 109 };
const char* const INSTRUMENT_NAMES[] = {
  "Acoustic grand piano", "Electric piano", "Vibraphone", "Marimba",
  "Nylon guitar", "Violin", "Trumpet", "Flute", "Ocarina", "Kalimba"
};
const uint8_t NUM_INSTRUMENTS = sizeof(INSTRUMENTS);
uint8_t instrument = 0;     // index into INSTRUMENTS
bool    autoChange = true;  // move to the next instrument after every round

void printInstrument() {
  Serial.print(F("Instrument "));
  Serial.print(instrument + 1);
  Serial.print('/');
  Serial.print(NUM_INSTRUMENTS);
  Serial.print(F(": "));
  Serial.print(INSTRUMENT_NAMES[instrument]);
  Serial.print(F(" (GM #"));
  Serial.print(INSTRUMENTS[instrument]);
  Serial.println(')');
}

void selectInstrument(uint8_t index) {
  instrument = index % NUM_INSTRUMENTS;
  midiSetInstrument(0, INSTRUMENTS[instrument]);
  printInstrument();
}

void setup() {
  Serial.begin(9600);
  Serial.println(F("VS1053 MIDI test"));
  
  VS1053_MIDI.begin(31250); // MIDI uses a 'strange baud rate'
  
  pinMode(VS1053_RESET, OUTPUT);
  digitalWrite(VS1053_RESET, LOW);
  delay(10);
  digitalWrite(VS1053_RESET, HIGH);
  delay(10);

  // Keep the SD card and the VS1053 deselected so nothing floats on SPI
  pinMode(CARDCS, OUTPUT);     digitalWrite(CARDCS, HIGH);
  pinMode(SHIELD_CS, OUTPUT);  digitalWrite(SHIELD_CS, HIGH);
  pinMode(SHIELD_DCS, OUTPUT); digitalWrite(SHIELD_DCS, HIGH);

#if MIDI_OVER_SPI
  Serial.println(F("MIDI route: SPI (SDI)"));
  uint8_t version = vs1053.begin();
  Serial.print(F("Chip version: "));
  Serial.print(version);
  Serial.println(version == 4 ? F(" (VS1053 found)") : F(" (expected 4, continuing anyway)"));
  vs1053.setVolume(20, 20);    // chip master volume (0 = loudest), the + / - keys change MIDI volume
  printChipRegisters();
#else
  Serial.println(F("MIDI route: D2 -> RX at 31250 baud"));
#endif

  midiSetChannelBank(0, VS1053_BANK_MELODY);
  midiSetChannelVolume(0, volume);
  Serial.println(F("MIDI setup sent: melody bank"));
  selectInstrument(0);
  printVolume();
  printHelp();
}

const char* const NOTE_NAMES[12] = {
  "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};

void printVolume() {
  Serial.print(F("Volume: "));
  Serial.print(volume);
  Serial.print(F(" / 127  ["));
  uint8_t bars = (volume + 6) / 13;          // 0..10 bars
  for (uint8_t b = 0; b < 10; b++) Serial.print(b < bars ? '#' : '.');
  Serial.println(F("]"));
}

void printHelp() {
  Serial.println(F("Commands: + louder, - quieter, m max volume, v show volume, p pause/resume, h help"));
  Serial.println(F("          i next instrument, b previous instrument, a auto change on/off"));
}

void setVolume(int v) {
  volume = constrain(v, 0, 127);
  midiSetChannelVolume(0, volume);
  printVolume();
}

// Read commands from the Serial Monitor. Called between notes so it
// responds while the scale is playing.
void handleSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') continue;        // ignore line endings
    Serial.print(F("Received: "));
    Serial.println(c);
    switch (c) {
      case '+': setVolume(volume + VOLUME_STEP); break;
      case '-': setVolume(volume - VOLUME_STEP); break;
      case 'm': setVolume(127);                  break;
      case 'v': printVolume();                   break;
      case 'p':
        paused = !paused;
        Serial.println(paused ? "Paused" : "Resumed");
        break;
      case 'i': selectInstrument(instrument + 1); break;
      case 'b': selectInstrument(instrument + NUM_INSTRUMENTS - 1); break;
      case 'a':
        autoChange = !autoChange;
        Serial.println(autoChange ? F("Auto change: on") : F("Auto change: off"));
        break;
      case 'h': printHelp();                     break;
      default: Serial.println(F("Unknown command, type h for help")); break;
    }
  }
}

// delay() that keeps listening for commands
void waitMs(uint16_t ms) {
  uint32_t start = millis();
  while (millis() - start < ms) handleSerial();
}

void loop() {
  handleSerial();
  if (paused) return;

  round_count++;
  Serial.print(F("Round "));
  Serial.print(round_count);
  Serial.print(F(": "));
  Serial.print(INSTRUMENT_NAMES[instrument]);
  Serial.print(F(", notes 60 to 68, volume "));
  Serial.println(volume);

  for (uint8_t i=60; i<69; i++) {
    handleSerial();
    if (paused) return;

    Serial.print(F("  Note on:  "));
    Serial.print(i);
    Serial.print(F(" ("));
    Serial.print(NOTE_NAMES[i % 12]);
    Serial.print(i / 12 - 1);   // octave, so 60 prints as C4
    Serial.println(F(")"));

    midiNoteOn(0, i, 127);
    waitMs(200);              // long enough to hear each instrument's sound
    midiNoteOff(0, i, 127);
  }

  Serial.println(F("  Done, waiting 1 second"));
  waitMs(1000);

  if (autoChange && !paused) selectInstrument(instrument + 1);
}

void midiSetInstrument(uint8_t chan, uint8_t inst) {
  if (chan > 15) return;
  inst --; // page 32 has instruments starting with 1 not 0 :(
  if (inst > 127) return;
  
  midiByte(MIDI_CHAN_PROGRAM | chan);  
  midiByte(inst);
}


void midiSetChannelVolume(uint8_t chan, uint8_t vol) {
  if (chan > 15) return;
  if (vol > 127) return;
  
  midiByte(MIDI_CHAN_MSG | chan);
  midiByte(MIDI_CHAN_VOLUME);
  midiByte(vol);
}

void midiSetChannelBank(uint8_t chan, uint8_t bank) {
  if (chan > 15) return;
  if (bank > 127) return;
  
  midiByte(MIDI_CHAN_MSG | chan);
  midiByte((uint8_t)MIDI_CHAN_BANK);
  midiByte(bank);
}

void midiNoteOn(uint8_t chan, uint8_t n, uint8_t vel) {
  if (chan > 15) return;
  if (n > 127) return;
  if (vel > 127) return;
  
  midiByte(MIDI_NOTE_ON | chan);
  midiByte(n);
  midiByte(vel);
}

void midiNoteOff(uint8_t chan, uint8_t n, uint8_t vel) {
  if (chan > 15) return;
  if (n > 127) return;
  if (vel > 127) return;
  
  midiByte(MIDI_NOTE_OFF | chan);
  midiByte(n);
  midiByte(vel);
}