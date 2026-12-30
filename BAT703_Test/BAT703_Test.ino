/*
  BAT-703 PACK MAIN Rev 1 - board test / starter firmware

  Arduino IDE settings (MiniCore board package, NOT Uno / Nano / Pro Mini):
    Board:    ATmega328
    Clock:    Internal 8 MHz      <-- the board has no crystal
    Variant:  328 / 328A          <-- not 328P
    BOD:      BOD 2.7V
  Serial Monitor: 38400 baud, on header P5

  SW1:  short press = next colour of LED1-3 (off, red, green, both)
        hold 2 s    = turn the 4.8 V boost converter off / on
  Serial commands:
        l = LED test    c = next colour    b = boost off / on
        q = restart the fuel gauge estimate    h = help
*/
#include <Wire.h>

// ---------- pins, from the traced schematic ----------
const uint8_t PIN_BUTTON    = 2;    // PD2  SW1, low when pressed (R27 pulls up)
const uint8_t PIN_BOOST_EN  = 3;    // PD3  R23 pulls up to the battery. Never drive this HIGH.
const uint8_t PIN_CHG_STAT1 = 4;    // PD4  charger, open drain, low = active
const uint8_t PIN_CHG_STAT2 = 5;    // PD5
const uint8_t PIN_P8_5      = 6;    // PD6  external connector pin 5
const uint8_t PIN_P8_2      = 7;    // PD7  external connector pin 2
const uint8_t PIN_GAUGE_QS  = 8;    // PB0  fuel gauge quick-start (R21 pulls down)
const uint8_t PIN_LED_B     = 9;    // PB1  Q2, PWM, green of LED1-3
const uint8_t PIN_LED_A     = 10;   // PB2  Q1, PWM, red of LED1-3 (needs the Rev 1 wiring fix)
const uint8_t PIN_BAR_CLK   = 11;   // PB3  U10 SRCK
const uint8_t PIN_BAR_OFF   = 12;   // PB4  U10 G, HIGH = LED4-8 off
const uint8_t PIN_BAR_DATA  = 13;   // PB5  U10 SER IN
const uint8_t PIN_VREF_PWR  = A0;   // PC0  powers the 2.5 V reference U5

// ---------- measurement scaling ----------
const float VREF       = 2.500;     // U5, MAX6102
const float SCALE_VIN  = 2.471;     // R35/R40, nominal 10k / 6.8k, not measured
const float SCALE_BAT  = 2.464;     // R36/R41, measured on the first board
const float SCALE_BST  = 2.475;     // R37/R42, measured on the first board
const float SCALE_3V0  = 2.473;     // R38/R48, measured on the first board
const float SCALE_EXT  = 2.471;     // R39/R49, nominal, not measured

const float BATTERY_LOW = 3.20;     // boost and LEDs are shut off below this
const float BATTERY_OK  = 3.50;     // and allowed again above this

const uint8_t LED_LEVEL = 60;       // brightness of LED1-3, 0-255
const uint8_t DEBOUNCE_SAMPLES = 10;  // x 5 ms = 50 ms. Raise it if the button still misfires.
const uint8_t GAUGE_ADDR = 0x36;    // MAX17040

uint8_t colour = 0;                 // bit 0 = red, bit 1 = green
bool boostWanted = true;
bool batteryLow = false;
uint8_t lowCount = 0;

// ---------- LED4-8 bar ----------
// R50 ties U10's serial output to its latch pin, so the chip latches itself:
// flush it with zeros, send a leading 1, then the data. When that 1 reaches the
// far end it triggers the latch. The chip is blanked meanwhile to avoid flicker.
void barBit(bool v) {
  digitalWrite(PIN_BAR_DATA, v);
  digitalWrite(PIN_BAR_CLK, HIGH);
  digitalWrite(PIN_BAR_CLK, LOW);   // serial output changes on this edge
}

void setBar(uint8_t leds) {         // bit 0 = LED4 ... bit 4 = LED8
  static uint8_t shown = 0xFF;
  if (leds == shown) return;
  shown = leds;
  digitalWrite(PIN_BAR_OFF, HIGH);
  for (uint8_t i = 0; i < 8; i++) barBit(0);
  uint8_t frame = 0x80 | (leds & 0x1F);
  for (int8_t i = 7; i >= 0; i--) barBit(frame & (1 << i));
  digitalWrite(PIN_BAR_OFF, leds ? LOW : HIGH);
}

void setColour(uint8_t c) {
  colour = c & 3;
  analogWrite(PIN_LED_A, (colour & 1) ? LED_LEVEL : 0);
  analogWrite(PIN_LED_B, (colour & 2) ? LED_LEVEL : 0);
}

// ---------- boost converter ----------
void applyBoost() {
  if (boostWanted && !batteryLow) {
    pinMode(PIN_BOOST_EN, INPUT);   // released: R23 turns the converter on
  } else {
    digitalWrite(PIN_BOOST_EN, LOW);
    pinMode(PIN_BOOST_EN, OUTPUT);
  }
}

// ---------- voltages ----------
float readVolts(uint8_t pin, float scale) {
  analogRead(pin);                  // first reading after a channel change is discarded
  uint16_t sum = 0;
  for (uint8_t i = 0; i < 16; i++) sum += analogRead(pin);
  return sum * (VREF / 16.0 / 1024.0) * scale;
}

// ---------- fuel gauge ----------
bool gaugeRead(uint8_t reg, uint16_t &value) {
  if (!digitalRead(SDA) || !digitalRead(SCL)) return false;   // bus stuck: do not hang on it
  Wire.beginTransmission(GAUGE_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(GAUGE_ADDR, (uint8_t)2) != 2) return false;
  value = (uint16_t)Wire.read() << 8;
  value |= Wire.read();
  return true;
}

// ---------- actions ----------
void ledTest() {
  uint8_t before = colour;
  Serial.println(F("LED test: LED4 to LED8, then LED1-3 red, green, both"));
  setColour(0);
  for (uint8_t i = 0; i < 5; i++) { setBar(1 << i); delay(250); }
  setBar(0x1F); delay(400);
  setBar(0);
  for (uint8_t c = 1; c <= 3; c++) { setColour(c); delay(500); }
  setColour(before);
}

void nextColour() {
  static const char *const names[] = {"off", "red", "green", "red + green"};
  setColour(colour + 1);
  Serial.print(F("LED1-3: ")); Serial.println(names[colour]);
}

void toggleBoost() {
  boostWanted = !boostWanted;
  applyBoost();
  Serial.print(F("Boost: ")); Serial.println(boostWanted ? F("on") : F("off"));
}

void quickStart() {                 // rising edge on the gauge's EO pin
  digitalWrite(PIN_GAUGE_QS, HIGH); delay(2); digitalWrite(PIN_GAUGE_QS, LOW);
  Serial.println(F("Fuel gauge estimate restarted"));
}

void help() {
  Serial.println(F("l = LED test, c = colour, b = boost, q = gauge restart, h = help"));
}

void report() {
  float vin = readVolts(A1, SCALE_VIN);
  float bat = readVolts(A2, SCALE_BAT);
  float bst = readVolts(A3, SCALE_BST);
  float v3  = readVolts(A6, SCALE_3V0);
  float ext = readVolts(A7, SCALE_EXT);

  // low battery cut-off, after three low readings in a row
  if (bat < BATTERY_LOW) { if (lowCount < 3) lowCount++; } else lowCount = 0;
  if (!batteryLow && lowCount == 3) {
    batteryLow = true; applyBoost(); setColour(0);
    Serial.println(F("BATTERY LOW: boost and LEDs off. Disconnect or charge the cell."));
  } else if (batteryLow && bat > BATTERY_OK) {
    batteryLow = false; applyBoost();
  }

  Serial.print(F("BAT "));     Serial.print(bat, 3);
  Serial.print(F("  BOOST ")); Serial.print(bst, 3);
  Serial.print(F("  3V0 "));   Serial.print(v3, 3);
  Serial.print(F("  VIN "));   Serial.print(vin, 3);
  Serial.print(F("  EXT "));   Serial.print(ext, 3);

  uint16_t raw;
  float percent;
  Serial.print(F("  GAUGE "));
  if (gaugeRead(0x02, raw)) {
    Serial.print((raw >> 4) * 0.00125, 3);
    percent = gaugeRead(0x04, raw) ? raw / 256.0 : 0;
    Serial.print(F(" V ")); Serial.print(percent, 1); Serial.print('%');
  } else {
    percent = (bat - 3.3) * 100.0 / 0.9;      // rough guess from voltage
    Serial.print(F("no reply"));
  }

  bool s1 = !digitalRead(PIN_CHG_STAT1);
  bool s2 = !digitalRead(PIN_CHG_STAT2);
  Serial.print(F("  CHG "));
  if (s1 && s2)       Serial.print(F("test mode, or both lines low"));
  else if (s1)        Serial.print(F("charging"));
  else if (s2)        Serial.print(F("complete"));
  else if (vin > 4.0) Serial.print(F("not charging (standby or fault)"));
  else                Serial.print(F("no 5 V input"));

  Serial.print(F("  P8-2=")); Serial.print(digitalRead(PIN_P8_2));
  Serial.print(F(" P8-5="));  Serial.println(digitalRead(PIN_P8_5));

  if (batteryLow) { setBar(0); return; }
  uint8_t n = percent >= 80 ? 5 : percent >= 60 ? 4 : percent >= 40 ? 3 : percent >= 20 ? 2 : 1;
  setBar((1 << n) - 1);
}

// The button is sampled every 5 ms and must read the same DEBOUNCE_SAMPLES times in
// a row before a press or release counts. Any bounce starts the count again.
void pollButton() {
  static bool isDown = false, held = false;
  static uint8_t agree = 0;
  static uint32_t sampledAt = 0, downAt = 0;
  uint32_t now = millis();
  if (now - sampledAt < 5) return;
  sampledAt = now;

  bool raw = !digitalRead(PIN_BUTTON);
  if (raw == isDown) agree = 0;
  else if (++agree >= DEBOUNCE_SAMPLES) {
    agree = 0;
    isDown = raw;
    if (isDown) { downAt = now; held = false; }
    else if (!held) nextColour();
  }
  if (isDown && !held && now - downAt > 2000) { held = true; toggleBoost(); }
}

void setup() {
  // Must come before any analogRead(): the external reference drives the AREF pin.
  analogReference(EXTERNAL);

  digitalWrite(PIN_BAR_OFF, HIGH);
  pinMode(PIN_BAR_OFF, OUTPUT);
  pinMode(PIN_BAR_CLK, OUTPUT);
  pinMode(PIN_BAR_DATA, OUTPUT);
  pinMode(PIN_LED_A, OUTPUT);
  pinMode(PIN_LED_B, OUTPUT);
  pinMode(PIN_GAUGE_QS, OUTPUT);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  pinMode(PIN_CHG_STAT1, INPUT_PULLUP);
  pinMode(PIN_CHG_STAT2, INPUT_PULLUP);
  pinMode(PIN_P8_2, INPUT_PULLUP);
  pinMode(PIN_P8_5, INPUT_PULLUP);
  digitalWrite(PIN_VREF_PWR, HIGH);
  pinMode(PIN_VREF_PWR, OUTPUT);
  applyBoost();

  Serial.begin(38400);
  Wire.begin();                     // no pull-ups on the board, so the chip's weak ones are
  Wire.setClock(50000);             // used, at reduced speed
  delay(200);                       // let the reference settle

  Serial.println();
  Serial.println(F("BAT-703 test firmware"));
  help();
  ledTest();
}

void loop() {
  static uint32_t last = 0;
  pollButton();
  if (Serial.available()) {
    switch (Serial.read()) {
      case 'l': ledTest(); break;
      case 'c': nextColour(); break;
      case 'b': toggleBoost(); break;
      case 'q': quickStart(); break;
      case 'h': help(); break;
    }
  }
  if (millis() - last >= 1000) { last = millis(); report(); }
}
