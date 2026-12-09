#include <Arduino.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>

// External Waveshare LCD wiring: DIN -> MOSI (35), CLK -> SCK (36),
// CS -> 10, DC -> 11, RST -> 12, VCC and BL -> 3.3 V, GND -> GND.
constexpr uint8_t LCD_CS = 10;
constexpr uint8_t LCD_DC = 11;
constexpr uint8_t LCD_RST = 12;
Adafruit_ST7789 lcd(&SPI, LCD_CS, LCD_DC, LCD_RST);

void testLcd() {
  // Deselect the Feather's onboard display, which shares the SPI bus.
  digitalWrite(TFT_CS, HIGH);
  pinMode(TFT_CS, OUTPUT);
  SPI.begin(SCK, MISO, MOSI);
  lcd.init(240, 320);
  lcd.setRotation(3); // Landscape: 320 x 240, flipped 180 degrees.

  const uint16_t colors[] = {ST77XX_RED, ST77XX_GREEN, ST77XX_BLUE,
                             ST77XX_WHITE};
  for (uint16_t color : colors) {
    lcd.fillScreen(color);
    delay(500);
  }

  lcd.fillScreen(ST77XX_BLACK);
  lcd.setTextColor(ST77XX_WHITE);
  lcd.setTextSize(3);
  lcd.setCursor(20, 25);
  lcd.println("LCD TEST");
  lcd.setTextSize(2);
  lcd.setCursor(20, 75);
  lcd.println("Hello, Waveshare!");
  lcd.setCursor(20, 105);
  lcd.println("320 x 240 landscape");
  for (uint8_t i = 0; i < 4; ++i) {
    lcd.fillRect(i * 80, 160, 80, 60, colors[i]);
  }
}

// A4988 driver connections (Feather GPIO numbers).
constexpr uint8_t STEP_PIN = 5;
constexpr uint8_t DIR_PIN = 6;
// D9 and D13 are unused. Driver enable is handled by the hardware wiring.
constexpr uint32_t STEP_INTERVAL_US = 10000; // 100 steps/second; smaller = faster.
constexpr uint32_t STEP_HIGH_US = 5;

// Switch signal -> A3/A4, switch ground -> GND. Pressed is LOW.
constexpr uint32_t DEBOUNCE_MS = 25;
struct SwitchInput {
  uint8_t pin;
  const char *name;
  int16_t y;
  bool rawPressed = false;
  bool pressed = false;
  uint32_t changedAt = 0;
};
SwitchInput limits[] = {{A3, "A3", 120}, {A4, "A4", 145}};
// Each button connects its analog-labeled GPIO pin to GND when pressed.
SwitchInput buttons[] = {{A0, "A0", 45}, {A1, "A1", 70}, {A2, "A2", 95}};

// Pololu #5550: OUT -> A5 (GPIO 8), VIN -> 3.3 V, GND -> GND.
// Active LOW object detection, nominal 5 cm range (not a distance reading).
constexpr uint8_t DISTANCE_PIN = A5;

void updateDistance() {
  static int previousState = -1;
  const int state = digitalRead(DISTANCE_PIN);
  if (state == previousState) return;
  previousState = state;
  const bool detected = state == LOW;

  lcd.fillRect(20, 175, 280, 40, ST77XX_BLACK);
  lcd.setTextSize(2);
  lcd.setTextColor(detected ? ST77XX_YELLOW : ST77XX_CYAN);
  lcd.setCursor(20, 175);
  lcd.print(detected ? "A5: OBJECT DETECTED" : "A5: CLEAR");
  lcd.setCursor(20, 195);
  lcd.print("Sensor range: 5 cm");
  Serial.printf("A5: %s (OUT=%s)\n",
                detected ? "OBJECT DETECTED" : "CLEAR",
                detected ? "LOW" : "HIGH");
}
void showSwitch(const SwitchInput &limit) {
  lcd.fillRect(20, limit.y, 280, 24, ST77XX_BLACK);
  lcd.setCursor(20, limit.y);
  lcd.setTextSize(2);
  lcd.setTextColor(limit.pressed ? ST77XX_RED : ST77XX_GREEN);
  lcd.printf("%s: %s", limit.name, limit.pressed ? "PRESSED" : "RELEASED");
  Serial.printf("%s: %s\n", limit.name, limit.pressed ? "PRESSED" : "RELEASED");
}

void updateSwitch(SwitchInput &input, uint32_t now) {
  const bool rawPressed = digitalRead(input.pin) == LOW;
  if (rawPressed != input.rawPressed) {
    input.rawPressed = rawPressed;
    input.changedAt = now;
  }
  if (now - input.changedAt >= DEBOUNCE_MS && input.pressed != rawPressed) {
    input.pressed = rawPressed;
    showSwitch(input);
  }
}

bool updateLimits() {
  const uint32_t now = millis();
  bool stop = false;
  for (auto &limit : limits) {
    updateSwitch(limit, now);
    // Pause immediately on contact; debounce release before resuming.
    stop |= limit.rawPressed || limit.pressed;
  }
  return stop;
}

void setup() {
  Serial.begin(115200);
  pinMode(DISTANCE_PIN, INPUT);

  for (auto &limit : limits) {
    pinMode(limit.pin, INPUT_PULLUP);
  }
  for (auto &button : buttons) {
    pinMode(button.pin, INPUT_PULLUP);
  }
  digitalWrite(STEP_PIN, LOW);
  pinMode(STEP_PIN, OUTPUT);
  digitalWrite(DIR_PIN, HIGH); // Change to LOW to reverse direction.
  pinMode(DIR_PIN, OUTPUT);

  testLcd();
  delay(1000);
  lcd.fillScreen(ST77XX_BLACK);
  lcd.setTextColor(ST77XX_WHITE);
  lcd.setTextSize(3);
  lcd.setCursor(20, 8);
  lcd.println("SENSOR TEST");
  lcd.setTextSize(1);
  lcd.setCursor(20, 225);
  lcd.println("A3/A4 pause motor; A0/A1/A2 test only");
  for (auto &limit : limits) {
    limit.rawPressed = limit.pressed = digitalRead(limit.pin) == LOW;
    limit.changedAt = millis();
    showSwitch(limit);
  }
  for (auto &button : buttons) {
    button.rawPressed = button.pressed = digitalRead(button.pin) == LOW;
    button.changedAt = millis();
    showSwitch(button);
  }
}

void loop() {
  for (auto &button : buttons) {
    updateSwitch(button, millis());
  }
  updateDistance();
  if (updateLimits()) {
    delay(1);
    return;
  }
  // Spin while both limit switches are released.
  digitalWrite(STEP_PIN, HIGH);
  delayMicroseconds(STEP_HIGH_US);
  digitalWrite(STEP_PIN, LOW);
  delayMicroseconds(STEP_INTERVAL_US - STEP_HIGH_US - 1000);
  delay(1); // Let the ESP32 background tasks run.
}


