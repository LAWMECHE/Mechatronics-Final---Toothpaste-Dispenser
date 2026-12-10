#include <Arduino.h>
#include <SPI.h>
#include <Preferences.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include "DispenserModel.h"

using namespace dispenser;

// External Waveshare LCD: DIN -> MOSI 35, CLK -> SCK 36, CS 10, DC 11,
// RST 12, VCC and BL -> 3.3 V, GND -> GND.
constexpr uint8_t LCD_CS = 10;
constexpr uint8_t LCD_DC = 11;
constexpr uint8_t LCD_RST = 12;
Adafruit_ST7789 lcd(&SPI, LCD_CS, LCD_DC, LCD_RST);

// A4988 enable and microstepping are handled by the existing wiring.
// Confirmed on this mechanism: HIGH = clockwise/up, LOW = down.
constexpr uint8_t STEP_PIN = 5;
constexpr uint8_t DIR_PIN = 6;
constexpr uint8_t UP_DIRECTION = HIGH;
constexpr uint8_t DOWN_DIRECTION = UP_DIRECTION == HIGH ? LOW : HIGH;
constexpr bool SLOW_LOAD_TEST = false;
constexpr uint32_t START_STEP_INTERVAL_US = SLOW_LOAD_TEST ? 200000 : 100000;
constexpr uint32_t MIN_STEP_INTERVAL_US = SLOW_LOAD_TEST ? 200000 : 20000;
constexpr uint32_t HOMING_START_STEP_INTERVAL_US = SLOW_LOAD_TEST ? 200000 : 40000;
constexpr uint32_t HOMING_MIN_STEP_INTERVAL_US = SLOW_LOAD_TEST ? 200000 : 10000;
constexpr uint32_t RAMP_INTERVAL_CHANGE_US = 1000;
constexpr uint32_t STEP_HIGH_US = 5;
constexpr uint32_t HOMING_TIMEOUT_MS = 300000;
constexpr uint32_t HOMING_MAX_STEPS = 12000;
constexpr uint32_t BOTTOM_RELEASE_MAX_STEPS = 100;
static_assert(MIN_STEP_INTERVAL_US > STEP_HIGH_US &&
              START_STEP_INTERVAL_US >= MIN_STEP_INTERVAL_US,
              "Dispensing needs a valid pulse interval and starting speed");
static_assert(HOMING_MIN_STEP_INTERVAL_US > STEP_HIGH_US &&
              HOMING_START_STEP_INTERVAL_US >= HOMING_MIN_STEP_INTERVAL_US,
              "Homing needs a valid pulse interval and starting speed");
static_assert(RAMP_INTERVAL_CHANGE_US > 0, "Ramp change must be positive");

// Normally-open buttons and limit switches connect their signal to GND.
constexpr uint32_t DEBOUNCE_MS = 25;
struct SwitchInput {
  uint8_t pin;
  const char *name;
  bool rawPressed = false;
  bool pressed = false;
  uint32_t changedAt = 0;
};
SwitchInput decreaseButton{A0, "BLUE"};
SwitchInput menuButton{A1, "BLACK"};
SwitchInput increaseButton{A2, "GREEN"};
SwitchInput topLimit{A3, "A3 TOP"};
SwitchInput bottomLimit{A4, "A4 BOTTOM"};

// Pololu #5550: OUT -> A5, VIN -> 3.3 V, GND -> GND.
// Active-LOW presence output, nominal 5 cm hardware range, not a distance
// reading. A 1.5 cm software threshold requires a measuring mode/sensor.
constexpr uint8_t DISTANCE_PIN = A5;
ObjectTrigger distanceInput;

enum class Status {
  HOMING, READY, APPROACHING, DISPENSING, RETURNING, COMPLETE, BOTTOM_LIMIT, BOTH_LIMITS,
  HOMING_TIMEOUT, HOMING_BOTTOM, HOMING_CANCELLED,
  TRAVEL_DOWN, TRAVEL_STOPPED, TRAVEL_TIMEOUT, TRAVEL_TOP
};
Status status = Status::HOMING;
Page page = Page::LEVEL;
TravelDirection travelDirection = TravelDirection::UP;
DownTravelGuard downTravel;
DosePlan activeDose;
bool manualTravelActive = false;
Usage usage;
uint16_t doseSteps = DEFAULT_DOSE_STEPS;
uint16_t stepsRemaining = 0;
uint32_t lastStepAtUs = 0;
uint32_t stepIntervalUs = HOMING_START_STEP_INTERVAL_US;
uint32_t homingStartedAtMs = 0;
uint32_t homingSteps = 0;
uint32_t homingStepBudget = HOMING_MAX_STEPS;
bool homed = false;
bool bottomWasReleased = false;
bool confirmNewTube = false;
bool uiDirty = true;

Preferences preferences;
bool storageOpen = false;
bool storageOk = true;
bool savePending = false;
uint32_t saveChangedAtMs = 0;

bool isFault() {
  return status == Status::BOTH_LIMITS || status == Status::HOMING_TIMEOUT ||
         status == Status::HOMING_BOTTOM || status == Status::HOMING_CANCELLED ||
         status == Status::TRAVEL_TIMEOUT || status == Status::TRAVEL_TOP;
}

bool isHoming() {
  return status == Status::HOMING || status == Status::RETURNING;
}

bool motorBusy() {
  return isHoming() || status == Status::TRAVEL_DOWN || stepsRemaining != 0;
}

const char *statusText() {
  switch (status) {
    case Status::HOMING: return "HOMING";
    case Status::APPROACHING: return "MOVING TO SQUEEZE";
    case Status::DISPENSING: return "DISPENSING";
    case Status::RETURNING: return "RETURNING TO TOP";
    case Status::BOTTOM_LIMIT: return "STOP: BOTTOM LIMIT";
    case Status::BOTH_LIMITS: return "STOP: BOTH LIMITS";
    case Status::HOMING_TIMEOUT: return "STOP: HOME TIMEOUT";
    case Status::HOMING_BOTTOM: return "STOP: CHECK UP DIR";
    case Status::HOMING_CANCELLED: return "STOPPED: HOME NEEDED";
    case Status::TRAVEL_DOWN: return "MOVING DOWN";
    case Status::TRAVEL_STOPPED: return "TRAVEL STOPPED";
    case Status::TRAVEL_TIMEOUT: return "STOP: TRAVEL TIMEOUT";
    case Status::TRAVEL_TOP: return "STOP: CHECK DOWN DIR";
    default:
      if (usage.empty) return "REFILL TUBE";
      if (page != Page::LEVEL) return "SENSOR PAUSED";
      return status == Status::COMPLETE ? "DOSE COMPLETE" : "READY FOR BRUSH";
  }
}

void setStatus(Status next) {
  if (status == next) return;
  status = next;
  uiDirty = true;
  Serial.println(statusText());
}

void markForSave() {
  savePending = true;
  saveChangedAtMs = millis();
  uiDirty = true;
}

void loadSettings() {
  storageOpen = preferences.begin("dispenser", false);
  storageOk = storageOpen;
  if (!storageOpen) {
    Serial.println("Settings storage unavailable; using defaults for this boot.");
    return;
  }
  if (!preferences.isKey("state")) return;
  SavedState saved;
  if (preferences.getBytesLength("state") != sizeof(saved) ||
      preferences.getBytes("state", &saved, sizeof(saved)) != sizeof(saved) ||
      !saved.valid()) {
    Serial.println("Ignoring invalid stored settings.");
    markForSave();
    return;
  }
  doseSteps = normalizeDose(saved.dose);
  usage.usedSteps = saved.used;
  usage.empty = saved.empty != 0 || usage.usedSteps >= usage.travelSteps;
  // The measured travel replaces old learned values without resetting the tube.
  if (saved.travel != usage.travelSteps || saved.dose != doseSteps ||
      (saved.empty != 0) != usage.empty) markForSave();
}

void saveSettingsWhenIdle() {
  // Avoid flash writes during pulses and coalesce rapid dosage edits. A sudden
  // power loss during a dose can lose that unfinished dose's usage estimate.
  if (!storageOpen || !savePending || motorBusy() ||
      millis() - saveChangedAtMs < (storageOk ? 250U : 2000U)) return;
  const SavedState saved{1, doseSteps, usage.travelSteps, usage.usedSteps,
                         usage.empty ? 1U : 0U};
  storageOk = preferences.putBytes("state", &saved, sizeof(saved)) == sizeof(saved);
  savePending = !storageOk;
  saveChangedAtMs = millis();
  uiDirty = true;
  if (!storageOk) Serial.println("Could not save settings; will retry while idle.");
}

void initializeSwitch(SwitchInput &input) {
  pinMode(input.pin, INPUT_PULLUP);
  input.rawPressed = input.pressed = digitalRead(input.pin) == LOW;
  input.changedAt = millis() - DEBOUNCE_MS;
}

// Emit one press event; holding a button never repeats or acts at startup.
bool updateSwitch(SwitchInput &input, uint32_t now) {
  const bool rawPressed = digitalRead(input.pin) == LOW;
  if (rawPressed != input.rawPressed) {
    input.rawPressed = rawPressed;
    input.changedAt = now;
  }
  if (now - input.changedAt >= DEBOUNCE_MS && input.pressed != rawPressed) {
    input.pressed = rawPressed;
    uiDirty = true;
    Serial.printf("%s: %s\n", input.name, input.pressed ? "PRESSED" : "RELEASED");
    return input.pressed;
  }
  return false;
}

bool limitIsActive(const SwitchInput &input) {
  // Re-read just before motion; stop immediately and require a stable release.
  return digitalRead(input.pin) == LOW || input.rawPressed || input.pressed ||
         millis() - input.changedAt < DEBOUNCE_MS;
}

void resetStepRamp(uint32_t startIntervalUs = START_STEP_INTERVAL_US) {
  stepIntervalUs = startIntervalUs;
  lastStepAtUs = micros();
}

void stopMotor(Status reason) {
  stepsRemaining = 0;
  manualTravelActive = false;
  digitalWrite(STEP_PIN, LOW);
  resetStepRamp();
  setStatus(reason);
}

void beginHoming(bool finishingDose = false) {
  // Startup, explicit Home, or the return half of a completed squeeze.
  // Motion faults require explicit Home/reset; they never trigger a return.
  stepsRemaining = 0;
  manualTravelActive = false;
  digitalWrite(STEP_PIN, LOW);
  digitalWrite(DIR_PIN, UP_DIRECTION);
  distanceInput.armed = false;
  confirmNewTube = false;
  // An automatic return starts at a known depth, so bound it more tightly than
  // startup homing if the top switch is missing. Explicit Home still retries.
  homingStepBudget = finishingDose && usage.positionKnown
                        ? usage.positionSteps + FULL_TRAVEL_MARGIN_STEPS : HOMING_MAX_STEPS;
  homed = false;
  usage.positionKnown = false;
  homingSteps = 0;
  bottomWasReleased = !limitIsActive(bottomLimit);
  homingStartedAtMs = millis();
  resetStepRamp(HOMING_START_STEP_INTERVAL_US);
  setStatus(finishingDose ? Status::RETURNING : Status::HOMING);
  uiDirty = true;
  Serial.printf("Homing UP: DIR=%s; stored usage is preserved.\n",
                UP_DIRECTION == HIGH ? "HIGH" : "LOW");
}

void beginDose() {
  if (!homed || motorBusy() || isFault()) return;
  const DosePlan planned = planDose(usage, doseSteps);
  if (!planned.valid()) return;
  activeDose = planned;
  // Snapshot the absolute destination; menu edits affect only the next dose.
  stepsRemaining = static_cast<uint16_t>(activeDose.target - usage.positionSteps);
  digitalWrite(STEP_PIN, LOW);
  digitalWrite(DIR_PIN, DOWN_DIRECTION);
  distanceInput.armed = false;
  confirmNewTube = false;
  manualTravelActive = false;
  downTravel.begin(millis(), usage.positionSteps, limitIsActive(topLimit));
  const bool approaching = usage.positionSteps < activeDose.squeezeStart;
  resetStepRamp(approaching ? HOMING_START_STEP_INTERVAL_US : START_STEP_INTERVAL_US);
  setStatus(approaching ? Status::APPROACHING : Status::DISPENSING);
  Serial.printf("Dose: approach %lu, squeeze to %lu steps, then return to top.\n",
                static_cast<unsigned long>(activeDose.squeezeStart),
                static_cast<unsigned long>(activeDose.target));
}

bool canTravelDown() {
  return homed && usage.positionKnown && !isFault();
}

void beginDownTravel() {
  if (!canTravelDown()) return;
  stepsRemaining = 0;
  digitalWrite(STEP_PIN, LOW);
  digitalWrite(DIR_PIN, DOWN_DIRECTION);
  distanceInput.armed = false;
  confirmNewTube = false;
  downTravel.begin(millis(), usage.positionSteps, limitIsActive(topLimit));
  resetStepRamp(HOMING_START_STEP_INTERVAL_US);
  manualTravelActive = true;
  setStatus(Status::TRAVEL_DOWN);
  Serial.println("Manual full travel DOWN to A4.");
}

void cancelTravel() {
  distanceInput.armed = false;
  if (isHoming()) {
    homed = false;
    usage.positionKnown = false;
    stopMotor(Status::HOMING_CANCELLED);
  } else {
    stopMotor(Status::TRAVEL_STOPPED);
  }
}

bool stepIfDue(uint32_t minIntervalUs = MIN_STEP_INTERVAL_US) {
  const uint32_t nowUs = micros();
  if (nowUs - lastStepAtUs < stepIntervalUs) return false;
  // At most one pulse per loop: no catch-up burst after an LCD update.
  lastStepAtUs = nowUs;
  digitalWrite(STEP_PIN, HIGH);
  delayMicroseconds(STEP_HIGH_US);
  digitalWrite(STEP_PIN, LOW);
  const uint32_t headroom = stepIntervalUs - minIntervalUs;
  stepIntervalUs -= headroom < RAMP_INTERVAL_CHANGE_US ? headroom : RAMP_INTERVAL_CHANGE_US;
  return true;
}

void updateMotor(bool dispenseRequested) {
  if (isFault()) return;
  const bool topActive = limitIsActive(topLimit);
  const bool bottomActive = limitIsActive(bottomLimit);
  if (topActive && bottomActive) {
    stopMotor(Status::BOTH_LIMITS);
    return;
  }

  const bool automaticDown = status == Status::APPROACHING || status == Status::DISPENSING;
  if (status == Status::TRAVEL_DOWN || automaticDown) {
    const bool bottomConfirmed = bottomLimit.rawPressed && bottomLimit.pressed &&
                                 digitalRead(bottomLimit.pin) == LOW;
    const TravelDecision decision = downTravel.check(millis(), topActive, bottomActive, bottomConfirmed);
    switch (decision) {
      case TravelDecision::AT_BOTTOM:
        usage.bottomReached();
        markForSave();
        if (automaticDown) beginHoming(true);
        else stopMotor(Status::BOTTOM_LIMIT);
        return;
      case TravelDecision::WAIT:
        resetStepRamp(status == Status::DISPENSING ? START_STEP_INTERVAL_US
                                                   : HOMING_START_STEP_INTERVAL_US);
        return;
      case TravelDecision::TIMEOUT:
      case TravelDecision::TOP_ERROR: {
        homed = false;
        usage.positionKnown = false;
        stopMotor(decision == TravelDecision::TOP_ERROR ? Status::TRAVEL_TOP : Status::TRAVEL_TIMEOUT);
        return;
      }
      case TravelDecision::STEP:
        if (stepIfDue(status == Status::DISPENSING ? MIN_STEP_INTERVAL_US
                                                  : HOMING_MIN_STEP_INTERVAL_US)) {
          downTravel.stepped();
          usage.downStep();
          markForSave();
          if (automaticDown) {
            --stepsRemaining;
            if (stepsRemaining == 0) {
              beginHoming(true);
            } else if (status == Status::APPROACHING &&
                       usage.positionSteps >= activeDose.squeezeStart) {
              // Slow down before adding new compression to the tube.
              resetStepRamp();
              setStatus(Status::DISPENSING);
            }
          }
        }
        return;
    }
  }

  if (isHoming()) {
    if (topLimit.rawPressed && topLimit.pressed && digitalRead(topLimit.pin) == LOW) {
      const bool completedDose = status == Status::RETURNING;
      homed = true;
      usage.homeReached();
      stopMotor(completedDose ? Status::COMPLETE : Status::READY);
      Serial.printf("Top reached after %lu homing steps.\n",
                    static_cast<unsigned long>(homingSteps));
      return;
    }
    if (millis() - homingStartedAtMs >= HOMING_TIMEOUT_MS || homingSteps >= homingStepBudget) {
      stopMotor(Status::HOMING_TIMEOUT);
      return;
    }
    // Starting at the bottom is allowed; upward travel must release it.
    if (!bottomActive) bottomWasReleased = true;
    if (bottomActive && (bottomWasReleased || homingSteps >= BOTTOM_RELEASE_MAX_STEPS)) {
      stopMotor(Status::HOMING_BOTTOM);
      return;
    }
    if (topActive) {
      resetStepRamp(HOMING_START_STEP_INTERVAL_US);
    } else if (stepIfDue(HOMING_MIN_STEP_INTERVAL_US)) {
      ++homingSteps;
      uiDirty = true;
    }
    return;
  }

  if (bottomActive) {
    // Stop on first contact; mark empty only after stable contact. The measured
    // 2718-step calibration is not overwritten by switch testing or early contact.
    if (bottomLimit.rawPressed && bottomLimit.pressed && digitalRead(bottomLimit.pin) == LOW &&
        usage.positionKnown && !usage.empty) {
      usage.bottomReached();
      markForSave();
    }
    stopMotor(Status::BOTTOM_LIMIT);
    return;
  }
  if (status == Status::BOTTOM_LIMIT) setStatus(Status::READY);

  if (dispenseRequested) beginDose();
}

bool canResetTube() {
  return homed && !motorBusy() && !isFault() && usage.positionKnown &&
         usage.positionSteps == 0 && topLimit.rawPressed && topLimit.pressed &&
         digitalRead(topLimit.pin) == LOW && !limitIsActive(bottomLimit);
}

void handleMenu(bool decreasePressed, bool menuPressed, bool increasePressed) {
  // A1 has priority, so simultaneous presses cannot act on the newly shown page.
  if (menuPressed) {
    if (manualTravelActive) cancelTravel();
    page = nextPage(page);
    confirmNewTube = false;
    distanceInput.armed = false;
    uiDirty = true;
    return;
  }
  if (page == Page::LEVEL && motorBusy()) {
    if (decreasePressed) cancelTravel();
    return;
  }
  if (page == Page::TRAVEL) {
    if (motorBusy()) {
      if (decreasePressed) cancelTravel();
      return;
    }
    if (increasePressed && !decreasePressed) {
      travelDirection = travelDirection == TravelDirection::UP
                            ? TravelDirection::DOWN : TravelDirection::UP;
      uiDirty = true;
    } else if (decreasePressed && !increasePressed) {
      if (travelDirection == TravelDirection::UP) {
        beginHoming();
        manualTravelActive = true;
      } else {
        beginDownTravel();
      }
    }
    return;
  }
  if (page == Page::DOSAGE) {
    const uint16_t nextDose = adjustDose(doseSteps, increasePressed, decreasePressed);
    if (nextDose != doseSteps) {
      doseSteps = nextDose;
      markForSave();
    }
    return;
  }
  if (page != Page::HOME) return;
  if (isHoming()) {
    if (decreasePressed) {
      usage.positionKnown = false;
      stopMotor(Status::HOMING_CANCELLED);
    }
    return;
  }
  if (confirmNewTube) {
    if (decreasePressed) {
      confirmNewTube = false;
    } else if (increasePressed && canResetTube() && usage.newTube()) {
      confirmNewTube = false;
      distanceInput.armed = false;
      markForSave();
      Serial.println("New tube confirmed: usage reset; travel calibration preserved.");
    }
    uiDirty = true;
    return;
  }
  if (increasePressed && !decreasePressed) {
    beginHoming();
  } else if (decreasePressed && !increasePressed && canResetTube()) {
    confirmNewTube = true;
    uiDirty = true;
  }
}

struct TextCache {
  char text[49] = {};
  uint16_t color = 0;
  int16_t y = 0;
  uint8_t size = 0;
  bool valid = false;
};
TextCache lines[9];
struct ButtonHintCache {
  const char *action = nullptr;
  bool pressed = false;
  bool enabled = false;
};
ButtonHintCache buttonHints[3];
bool pageDrawn = false;
Page drawnPage = Page::LEVEL;
uint32_t lastUiAtMs = 0;
int drawnPercent = -2;
constexpr uint16_t BLUE_LABEL = 0x6D9F; // Light blue remains readable on black.
constexpr uint16_t MUTED_LABEL = 0x9CF3;

void drawLine(uint8_t index, int16_t y, uint8_t size, uint16_t color, const char *text) {
  TextCache &cached = lines[index];
  if (cached.valid && cached.y == y && cached.size == size &&
      cached.color == color && strcmp(cached.text, text) == 0) return;
  if (cached.valid && (cached.y != y || cached.size != size)) {
    lcd.fillRect(16, cached.y, 288, cached.size * 8, ST77XX_BLACK);
  }
  lcd.fillRect(16, y, 288, size * 8, ST77XX_BLACK);
  lcd.setCursor(16, y);
  lcd.setTextSize(size);
  lcd.setTextColor(color);
  lcd.print(text);
  snprintf(cached.text, sizeof(cached.text), "%s", text);
  cached.color = color;
  cached.y = y;
  cached.size = size;
  cached.valid = true;
}

void screenLine(uint8_t index, int16_t y, uint8_t size, uint16_t color,
                const char *format, ...) {
  char text[49];
  va_list args;
  va_start(args, format);
  vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  drawLine(index, y, size, color, text);
}

void bodyLine(uint8_t row, const char *format, ...) {
  char text[49];
  va_list args;
  va_start(args, format);
  vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  drawLine(row, 44 + row * 18, 2, ST77XX_WHITE, text);
}

void drawButtonHint(uint8_t column, const char *name, const char *action,
                    uint16_t color, bool pressed, bool enabled) {
  ButtonHintCache &cached = buttonHints[column];
  if (cached.action && strcmp(cached.action, action) == 0 &&
      cached.pressed == pressed && cached.enabled == enabled) return;
  const int16_t left = 320 * column / 3;
  const int16_t width = 320 * (column + 1) / 3 - left;
  const int16_t center = left + width / 2;
  lcd.fillRect(left + 1, 212, width - 2, 28, ST77XX_BLACK);
  if (pressed) lcd.drawRect(left + 1, 212, width - 2, 28, color);
  lcd.setTextSize(2);
  lcd.setTextColor(color);
  lcd.setCursor(center - static_cast<int16_t>(strlen(name)) * 6, 213);
  lcd.print(name);
  lcd.setTextSize(1);
  lcd.setTextColor(enabled ? ST77XX_WHITE : MUTED_LABEL);
  lcd.setCursor(center - static_cast<int16_t>(strlen(action)) * 3, 231);
  lcd.print(action);
  cached.action = action;
  cached.pressed = pressed;
  cached.enabled = enabled;
}

void drawButtonBar() {
  const char *blueAction = "--";
  const char *greenAction = "--";
  bool blueEnabled = false;
  bool greenEnabled = false;
  switch (page) {
    case Page::DOSAGE:
      blueAction = "-5";
      greenAction = "+5";
      blueEnabled = doseSteps > MIN_DOSE_STEPS;
      greenEnabled = doseSteps < MAX_DOSE_STEPS;
      break;
    case Page::HOME:
      if (isHoming()) {
        blueAction = "Stop";
        blueEnabled = true;
      } else if (confirmNewTube) {
        blueAction = "Cancel";
        greenAction = "Confirm";
        blueEnabled = true;
        greenEnabled = canResetTube();
      } else {
        blueAction = "New tube";
        greenAction = isFault() ? "Retry" : "Home";
        blueEnabled = canResetTube();
        greenEnabled = true;
      }
      break;
    case Page::TRAVEL:
      if (motorBusy()) {
        blueAction = "Stop";
        blueEnabled = true;
      } else {
        blueAction = "Start";
        blueEnabled = travelDirection == TravelDirection::UP || canTravelDown();
        greenAction = "Select";
        greenEnabled = true;
      }
      break;
    case Page::DEBUG:
      blueAction = decreaseButton.pressed ? "Pressed" : "Released";
      greenAction = increaseButton.pressed ? "Pressed" : "Released";
      blueEnabled = greenEnabled = true;
      break;
    case Page::LEVEL:
      if (motorBusy()) {
        blueAction = "Stop";
        blueEnabled = true;
      }
      break;
  }
  drawButtonHint(0, "Blue", blueAction, BLUE_LABEL, decreaseButton.pressed, blueEnabled);
  const char *blackAction = manualTravelActive ? "Stop/Next"
      : (page == Page::DEBUG && menuButton.pressed ? "Pressed" : "Next menu");
  drawButtonHint(1, "Black", blackAction,
                 ST77XX_WHITE, menuButton.pressed, true);
  drawButtonHint(2, "Green", greenAction, ST77XX_GREEN, increaseButton.pressed, greenEnabled);
}

void drawToothpasteTube(int percent) {
  if (drawnPercent == percent) return;
  // The sealed end is at the top and the cap at the bottom. Empty space grows
  // down from the sealed end, matching a tube squeezed toward its nozzle.
  constexpr uint16_t EMPTY_TUBE = 0x18E3;
  constexpr uint16_t FOLD_COLOR = 0x4208;
  constexpr uint16_t PASTE_COLOR = 0x4EF3;
  const int level = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
  const int16_t fillHeight = static_cast<int16_t>((72 * level + 99) / 100);
  const int16_t fillTop = 124 - fillHeight;
  const uint16_t fillColor = level <= 20 ? ST77XX_YELLOW : PASTE_COLOR;

  lcd.fillRect(220, 42, 64, 115, ST77XX_BLACK);
  // Flat pouch with tapered shoulders leading to the neck.
  lcd.fillRect(226, 50, 52, 76, EMPTY_TUBE);
  lcd.fillTriangle(226, 125, 242, 125, 242, 140, EMPTY_TUBE);
  lcd.fillRect(242, 125, 20, 16, EMPTY_TUBE);
  lcd.fillTriangle(262, 125, 277, 125, 262, 140, EMPTY_TUBE);
  if (fillHeight > 0) {
    lcd.fillRect(228, fillTop, 48, fillHeight, fillColor);
    lcd.fillRect(234, fillTop, 4, fillHeight, ST77XX_WHITE);
  }
  // Creases make the empty portion look like a squeezed tube, not a second fill.
  for (int16_t y = 60; y < fillTop - 3; y += 12) {
    lcd.drawLine(232, y, 251, y + 3, FOLD_COLOR);
    lcd.drawLine(251, y + 3, 271, y, FOLD_COLOR);
  }
  lcd.drawRect(226, 50, 52, 76, ST77XX_WHITE);
  lcd.drawLine(226, 125, 242, 140, ST77XX_WHITE);
  lcd.drawLine(277, 125, 261, 140, ST77XX_WHITE);
  // Crimped seal at the top.
  lcd.fillRect(223, 44, 58, 7, MUTED_LABEL);
  lcd.drawRect(223, 44, 58, 7, ST77XX_WHITE);
  for (int16_t x = 227; x < 279; x += 5) {
    lcd.drawFastVLine(x, 46, 3, FOLD_COLOR);
  }
  // Short neck and ribbed screw cap.
  lcd.fillRect(242, 140, 20, 5, MUTED_LABEL);
  lcd.drawRect(242, 140, 20, 5, ST77XX_WHITE);
  lcd.fillRect(237, 144, 30, 12, BLUE_LABEL);
  lcd.drawRect(237, 144, 30, 12, ST77XX_WHITE);
  for (int16_t x = 242; x < 265; x += 5) {
    lcd.drawFastVLine(x, 147, 6, ST77XX_WHITE);
  }
  drawnPercent = percent;
}

void renderUi() {
  if (!uiDirty) return;
  // Update only changed fields and limit redraws while the motor is moving.
  if (motorBusy() && pageDrawn && drawnPage == page && millis() - lastUiAtMs < 100) return;
  lastUiAtMs = millis();
  uiDirty = false;
  if (!pageDrawn || drawnPage != page) {
    lcd.fillScreen(ST77XX_BLACK);
    for (auto &line : lines) line.valid = false;
    for (auto &hint : buttonHints) hint.action = nullptr;
    lcd.drawFastHLine(0, 211, 320, MUTED_LABEL);
    drawnPercent = -2;
    pageDrawn = true;
    drawnPage = page;
    const char *titles[] = {"TOOTHPASTE", "DOSAGE", "HOME", "TRAVEL", "DEBUG"};
    static_assert(sizeof(titles) / sizeof(titles[0]) == PAGE_COUNT, "Every menu needs a title");
    lcd.setTextSize(2);
    lcd.setTextColor(ST77XX_CYAN);
    lcd.setCursor(16, 12);
    lcd.print(titles[static_cast<uint8_t>(page)]);
    lcd.setTextSize(1);
    lcd.setTextColor(MUTED_LABEL);
    lcd.setCursor(284, 16);
    lcd.printf("%u/%u", static_cast<uint8_t>(page) + 1, PAGE_COUNT);
    if (page == Page::DEBUG) {
      lcd.setCursor(238, 16);
      lcd.print("FW12");
    }
  }

  switch (page) {
    case Page::LEVEL: {
      const int percent = usage.remainingPercent();
      screenLine(0, 58, 5, percent <= 20 ? ST77XX_YELLOW : ST77XX_WHITE, "%d%%", percent);
      drawLine(1, 108, 1, MUTED_LABEL, "Estimated toothpaste left");
      drawToothpasteTube(percent);
      screenLine(3, 162, 2, ST77XX_WHITE, "Dose: %u steps", doseSteps);
      break;
    }
    case Page::DOSAGE:
      screenLine(0, 58, 5, ST77XX_WHITE, "%u", doseSteps);
      screenLine(1, 108, 1, MUTED_LABEL, "Steps per dose (%u-%u)", MIN_DOSE_STEPS, MAX_DOSE_STEPS);
      drawLine(3, 162, 1, MUTED_LABEL, "Extra squeeze; returns to top");
      break;
    case Page::HOME:
      if (isHoming()) {
        drawLine(0, 58, 2, ST77XX_WHITE, "Returning to top");
        drawLine(2, 138, 1, MUTED_LABEL, "Wait for the top switch");
      } else if (confirmNewTube) {
        drawLine(0, 58, 2, ST77XX_WHITE, "New tube installed?");
        drawLine(2, 138, 1, MUTED_LABEL, "Resets the remaining estimate");
      } else {
        const bool refillEnabled = canResetTube();
        drawLine(0, 58, 2, ST77XX_WHITE, "Home or replace tube");
        drawLine(2, 138, 1, MUTED_LABEL,
                 refillEnabled ? "Reset only after replacing the tube" : "Home first to add a new tube");
      }
      break;
    case Page::TRAVEL: {
      const TravelDirection shownDirection = isHoming() ? TravelDirection::UP
          : (status == Status::TRAVEL_DOWN || status == Status::APPROACHING || status == Status::DISPENSING
                 ? TravelDirection::DOWN : travelDirection);
      screenLine(0, 58, 5, ST77XX_WHITE, "%s", shownDirection == TravelDirection::UP ? "UP" : "DOWN");
      drawLine(1, 108, 1, MUTED_LABEL, shownDirection == TravelDirection::UP
                   ? "All the way to the top switch" : "All the way to the bottom switch");
      drawLine(3, 162, 1, MUTED_LABEL,
               motorBusy() ? "Blue stops the current move"
                   : (travelDirection == TravelDirection::DOWN && !canTravelDown()
                          ? "Home first: select UP and start" : "Green selects; Blue starts"));
      break;
    }
    case Page::DEBUG: {
      bodyLine(0, "Sensor: %s", distanceInput.detected ? "OBJECT" : "CLEAR");
      bodyLine(1, "Top:%s Bottom:%s", topLimit.pressed ? "ON" : "--",
               bottomLimit.pressed ? "ON" : "--");
      bodyLine(2, "Dose:%u Pending:%u", doseSteps, stepsRemaining);
      if (usage.positionKnown) {
        bodyLine(3, "Pos:%lu Used:%lu", static_cast<unsigned long>(usage.positionSteps),
                 static_cast<unsigned long>(usage.usedSteps));
      } else bodyLine(3, "Position: not homed");
      const bool activeDown = status == Status::APPROACHING || status == Status::DISPENSING;
      const DosePlan nextDose = planDose(usage, doseSteps);
      bodyLine(4, "%s:%lu Max:%lu", activeDown ? "Target" : "Next",
               static_cast<unsigned long>(activeDown ? activeDose.target : nextDose.target),
               static_cast<unsigned long>(usage.travelSteps));
      bodyLine(5, "Start:%lu H:%lu D:%lu", static_cast<unsigned long>(INITIAL_SQUEEZE_STEPS),
               1000000UL / HOMING_MIN_STEP_INTERVAL_US,
               1000000UL / MIN_STEP_INTERVAL_US);
      bodyLine(6, "UP:%c DN:%c", UP_DIRECTION == HIGH ? 'H' : 'L',
               DOWN_DIRECTION == HIGH ? 'H' : 'L');
      bodyLine(7, "Save: %s", !storageOk ? "ERROR" : (savePending ? "WAIT" : "OK"));
      break;
    }
  }

  const uint16_t statusColor = isFault() || status == Status::BOTTOM_LIMIT || usage.empty
                                  ? ST77XX_RED : (motorBusy() ? ST77XX_YELLOW : ST77XX_GREEN);
  drawLine(8, 194, 2, statusColor, statusText());
  drawButtonBar();
}

void setup() {
  Serial.begin(115200);
  // ESP32 GPIO output levels must be set after pinMode.
  pinMode(STEP_PIN, OUTPUT);
  digitalWrite(STEP_PIN, LOW);
  pinMode(DIR_PIN, OUTPUT);
  digitalWrite(DIR_PIN, UP_DIRECTION);
  pinMode(TFT_CS, OUTPUT);
  digitalWrite(TFT_CS, HIGH);
  SPI.begin(SCK, MISO, MOSI);
  lcd.init(240, 320);
  lcd.setRotation(3);
  lcd.setTextWrap(false);

  loadSettings();
  initializeSwitch(decreaseButton);
  initializeSwitch(menuButton);
  initializeSwitch(increaseButton);
  initializeSwitch(topLimit);
  initializeSwitch(bottomLimit);
  pinMode(DISTANCE_PIN, INPUT_PULLUP);
  distanceInput.initialize(digitalRead(DISTANCE_PIN) == LOW, millis());
  Serial.println("Firmware: dispenser-menus-12; travel: 2718; initial squeeze: 815 steps.");
  Serial.println("Each insertion: previous squeeze depth + dose, then return to A3 (top).");
  Serial.println("Black (A1): menus; Green (A2): increase/home; Blue (A0): decrease/new tube.");
  Serial.println("Travel menu: Green selects UP/DOWN; Blue starts/stops; Black stops and exits.");
  beginHoming();
  updateMotor(false);
  renderUi();
}

void loop() {
  const uint32_t now = millis();
  const bool decreasePressed = updateSwitch(decreaseButton, now);
  const bool menuPressed = updateSwitch(menuButton, now);
  const bool increasePressed = updateSwitch(increaseButton, now);
  updateSwitch(topLimit, now);
  updateSwitch(bottomLimit, now);
  handleMenu(decreasePressed, menuPressed, increasePressed);

  const bool allowSensorTrigger = page == Page::LEVEL && homed && !usage.empty &&
      !motorBusy() && planDose(usage, doseSteps).valid() &&
      (status == Status::READY || status == Status::COMPLETE ||
                              status == Status::TRAVEL_STOPPED) &&
      !limitIsActive(bottomLimit);
  const bool wasDetected = distanceInput.detected;
  const bool wasArmed = distanceInput.armed;
  const bool sensorRequested = distanceInput.update(digitalRead(DISTANCE_PIN) == LOW,
                                                    millis(), allowSensorTrigger);
  if (wasDetected != distanceInput.detected || wasArmed != distanceInput.armed) uiDirty = true;
  if (wasDetected != distanceInput.detected) {
    Serial.printf("A5: %s\n", distanceInput.detected ? "OBJECT DETECTED" : "CLEAR");
  }
  updateMotor(sensorRequested);
  saveSettingsWhenIdle();
  renderUi();
  delay(1);
}
