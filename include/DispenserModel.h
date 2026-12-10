#pragma once

#include <cstdint>

namespace dispenser {

constexpr uint16_t DEFAULT_DOSE_STEPS = 5;
constexpr uint16_t MIN_DOSE_STEPS = 5;
constexpr uint16_t MAX_DOSE_STEPS = 1000;
constexpr uint16_t DOSE_INCREMENT_STEPS = 5;
static_assert(MIN_DOSE_STEPS % DOSE_INCREMENT_STEPS == 0 &&
              MAX_DOSE_STEPS % DOSE_INCREMENT_STEPS == 0 &&
              DEFAULT_DOSE_STEPS >= MIN_DOSE_STEPS && DEFAULT_DOSE_STEPS <= MAX_DOSE_STEPS,
              "Dose range must align with the adjustment increment");
constexpr uint32_t CALIBRATED_TRAVEL_STEPS = 2718; // User-measured top to bottom.
// Squeezing begins where the original travel estimate shows 70% remaining:
// 30% of 2718 steps down from home, rounded to the nearest step.
constexpr uint32_t INITIAL_SQUEEZE_STEPS = (CALIBRATED_TRAVEL_STEPS * 30 + 50) / 100;
constexpr uint32_t MAX_TRACKED_STEPS = 1000000;
static_assert(CALIBRATED_TRAVEL_STEPS > 0 && CALIBRATED_TRAVEL_STEPS <= MAX_TRACKED_STEPS,
              "Measured travel must be positive and within the tracking range");
static_assert(INITIAL_SQUEEZE_STEPS < CALIBRATED_TRAVEL_STEPS &&
              CALIBRATED_TRAVEL_STEPS <= UINT16_MAX,
              "The squeeze point and pending pulse count must fit the travel");
constexpr uint32_t OBJECT_DETECT_STABLE_MS = 2000;
constexpr uint32_t OBJECT_CLEAR_STABLE_MS = 300;

enum class Page : uint8_t { LEVEL, DOSAGE, HOME, TRAVEL, DEBUG };
constexpr uint8_t PAGE_COUNT = static_cast<uint8_t>(Page::DEBUG) + 1;

constexpr Page nextPage(Page page) {
  return static_cast<Page>((static_cast<uint8_t>(page) + 1) % PAGE_COUNT);
}

enum class TravelDirection : uint8_t { UP, DOWN };
enum class TravelDecision : uint8_t { STEP, WAIT, AT_BOTTOM, TIMEOUT, TOP_ERROR };
constexpr uint32_t FULL_TRAVEL_TIMEOUT_MS = 300000;
constexpr uint32_t FULL_TRAVEL_MARGIN_STEPS = 100;
constexpr uint32_t TOP_RELEASE_MAX_STEPS = 100;

// Used by manual downward travel. A known position is required by the caller.
// Stop on raw bottom contact, accept arrival on debounced contact, and bound
// pulses/time if a switch is missing. A new top contact means direction trouble.
struct DownTravelGuard {
  uint32_t startedAt = 0;
  uint32_t steps = 0;
  uint32_t stepBudget = 0;
  bool topReleased = false;

  constexpr void begin(uint32_t now, uint32_t position, bool topActive) {
    startedAt = now;
    steps = 0;
    const uint32_t remaining = position < CALIBRATED_TRAVEL_STEPS
                                   ? CALIBRATED_TRAVEL_STEPS - position : 0;
    stepBudget = remaining + FULL_TRAVEL_MARGIN_STEPS;
    topReleased = !topActive;
  }

  constexpr TravelDecision check(uint32_t now, bool topActive,
                                 bool bottomActive, bool bottomConfirmed) {
    if (bottomActive && bottomConfirmed) return TravelDecision::AT_BOTTOM;
    if (static_cast<uint32_t>(now - startedAt) >= FULL_TRAVEL_TIMEOUT_MS ||
        steps >= stepBudget) return TravelDecision::TIMEOUT;
    if (!topActive) topReleased = true;
    if (topActive && (topReleased || steps >= TOP_RELEASE_MAX_STEPS)) {
      return TravelDecision::TOP_ERROR;
    }
    return bottomActive ? TravelDecision::WAIT : TravelDecision::STEP;
  }

  constexpr void stepped() { ++steps; }
};

constexpr uint16_t normalizeDose(uint32_t dose) {
  if (dose < MIN_DOSE_STEPS) return MIN_DOSE_STEPS;
  if (dose > MAX_DOSE_STEPS) return MAX_DOSE_STEPS;
  return static_cast<uint16_t>((dose + DOSE_INCREMENT_STEPS / 2) /
                               DOSE_INCREMENT_STEPS * DOSE_INCREMENT_STEPS);
}

constexpr uint16_t adjustDose(uint16_t dose, bool increase, bool decrease) {
  const uint16_t current = normalizeDose(dose);
  if (increase == decrease) return current;
  if (increase) return normalizeDose(current + DOSE_INCREMENT_STEPS);
  return current > MIN_DOSE_STEPS ? current - DOSE_INCREMENT_STEPS : MIN_DOSE_STEPS;
}

// Open-loop travel estimate, not a measurement of toothpaste mass or volume.
// Remember the furthest downward position so rehoming/retracing does not refill
// the estimate or count the same portion of travel twice.
struct Usage {
  uint32_t travelSteps = CALIBRATED_TRAVEL_STEPS;
  uint32_t usedSteps = 0;
  uint32_t positionSteps = 0;
  bool positionKnown = false;
  bool empty = false;

  constexpr void homeReached() {
    positionSteps = 0;
    positionKnown = true;
  }

  constexpr void downStep() {
    if (!positionKnown) return;
    if (positionSteps < MAX_TRACKED_STEPS) ++positionSteps;
    if (positionSteps > usedSteps) usedSteps = positionSteps;
    if (usedSteps >= travelSteps) empty = true;
  }

  constexpr void bottomReached() {
    if (!positionKnown) return;
    if (travelSteps > usedSteps) usedSteps = travelSteps;
    empty = true;
  }

  constexpr bool newTube() {
    if (!positionKnown || positionSteps != 0) return false;
    usedSteps = 0;
    empty = false;
    return true;
  }

  constexpr int remainingPercent() const {
    if (empty) return 0;
    if (travelSteps <= INITIAL_SQUEEZE_STEPS) return -1;
    // The initial approach contains no usable toothpaste travel. Keep absolute
    // positions in storage; only rescale the display from first squeeze to empty.
    const uint32_t usableTravel = travelSteps - INITIAL_SQUEEZE_STEPS;
    const uint32_t consumed = usedSteps > INITIAL_SQUEEZE_STEPS
                                  ? usedSteps - INITIAL_SQUEEZE_STEPS : 0;
    const uint32_t remaining = consumed < usableTravel ? usableTravel - consumed : 0;
    return static_cast<int>((static_cast<uint64_t>(remaining) * 100 + usableTravel / 2)
                            / usableTravel);
  }
};

// Snapshot an absolute destination for one insertion. Returning home never
// erases the deepest squeeze, so the next dose advances past it. The first
// dose skips the unused top section. The whole downward move uses one ramp.
struct DosePlan {
  uint32_t squeezeStart = 0;
  uint32_t target = 0;

  constexpr bool valid() const { return target > squeezeStart; }
};

constexpr DosePlan planDose(const Usage &usage, uint16_t dose) {
  if (!usage.positionKnown || usage.empty) return {};
  uint32_t start = usage.usedSteps > INITIAL_SQUEEZE_STEPS
                       ? usage.usedSteps : INITIAL_SQUEEZE_STEPS;
  if (usage.positionSteps > start) start = usage.positionSteps;
  if (start >= usage.travelSteps) return {};
  const uint32_t remaining = usage.travelSteps - start;
  const uint32_t requested = normalizeDose(dose);
  return {start, start + (requested < remaining ? requested : remaining)};
}

struct ObjectTrigger {
  bool rawDetected = false;
  bool detected = false;
  bool armed = false;
  uint32_t changedAt = 0;

  constexpr void initialize(bool present, uint32_t now) {
    rawDetected = detected = present;
    armed = false;
    changedAt = now;
  }

  constexpr bool update(bool present, uint32_t now, bool allowed) {
    if (present != rawDetected) {
      // Any clear sample restarts the continuous two-second blocked period.
      rawDetected = present;
      changedAt = now;
    }
    if (!allowed) armed = false;
    const uint32_t stableMs = rawDetected ? OBJECT_DETECT_STABLE_MS
                                         : OBJECT_CLEAR_STABLE_MS;
    if (static_cast<uint32_t>(now - changedAt) < stableMs) return false;
    detected = rawDetected;
    if (!allowed) return false;
    if (!detected) {
      armed = true;
      return false;
    }
    if (!armed) return false;
    armed = false;
    return true;
  }
};

// Store one versioned record; do not save position, since startup always homes.
struct SavedState {
  uint32_t version = 1;
  uint32_t dose = DEFAULT_DOSE_STEPS;
  uint32_t travel = CALIBRATED_TRAVEL_STEPS;
  uint32_t used = 0;
  uint32_t empty = 0;

  constexpr bool valid() const {
    // Accept old 1-step settings, including 1-4, so loading can normalize just
    // the dose without discarding the saved tube usage or calibration.
    return version == 1 && dose >= 1 && dose <= MAX_DOSE_STEPS &&
           travel <= MAX_TRACKED_STEPS && used <= MAX_TRACKED_STEPS && empty <= 1;
  }
};

} // namespace dispenser
