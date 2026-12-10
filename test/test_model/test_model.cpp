#include "DispenserModel.h"

using namespace dispenser;

constexpr bool menuAndDoseBehavior() {
  Page page = Page::LEVEL;
  for (int i = 0; i < PAGE_COUNT; ++i) page = nextPage(page);
  uint16_t dose = DEFAULT_DOSE_STEPS;
  for (int i = 0; i < 200; ++i) dose = adjustDose(dose, true, false);
  if (dose != MAX_DOSE_STEPS) return false;
  for (int i = 0; i < 200; ++i) dose = adjustDose(dose, false, true);
  return page == Page::LEVEL && nextPage(Page::HOME) == Page::TRAVEL &&
         nextPage(Page::TRAVEL) == Page::DEBUG && dose == MIN_DOSE_STEPS &&
         adjustDose(5, true, true) == 5 && adjustDose(5, false, false) == 5 &&
         adjustDose(5, true, false) == 10 && adjustDose(10, false, true) == 5 &&
         adjustDose(500, true, false) == 505 && adjustDose(995, true, false) == 1000 &&
         adjustDose(1000, true, false) == 1000;
}
static_assert(menuAndDoseBehavior(), "Menus wrap; doses change by five within 5-1000; opposing buttons cancel");

constexpr bool legacyDoseMigration() {
  const SavedState saved{1, 2, 2718, 1359, 0};
  return saved.valid() && normalizeDose(saved.dose) == 5 &&
         normalizeDose(7) == 5 && normalizeDose(8) == 10 &&
         normalizeDose(99) == 100 && normalizeDose(499) == 500 &&
         normalizeDose(UINT32_MAX) == 1000;
}
static_assert(legacyDoseMigration(), "Old doses remain loadable and normalize safely to five-step increments");

constexpr bool usageLifecycle() {
  Usage usage;
  if (usage.travelSteps != 2718 || usage.remainingPercent() != 100 || usage.newTube()) return false;
  usage.homeReached();
  for (int i = 0; i < 1359; ++i) usage.downStep();
  if (usage.remainingPercent() != 50 || usage.newTube()) return false;
  usage.homeReached();
  if (usage.remainingPercent() != 50) return false; // Homing does not refill.
  for (int i = 0; i < 1359; ++i) usage.downStep();
  if (usage.usedSteps != 1359 || usage.remainingPercent() != 50) return false;
  for (int i = 0; i < 1360; ++i) usage.downStep();
  if (usage.remainingPercent() != 0) return false; // Clamp past calibrated travel.
  usage.bottomReached();
  if (usage.travelSteps != 2718) return false;
  usage.homeReached();
  if (usage.remainingPercent() != 0 || !usage.newTube()) return false;
  return usage.remainingPercent() == 100 && usage.travelSteps == 2718;
}
static_assert(usageLifecycle(), "Measured travel, refill and rehoming preserve usage");

constexpr bool earlyBottomKeepsCalibration() {
  Usage usage;
  usage.homeReached();
  usage.downStep();
  usage.bottomReached();
  return usage.empty && usage.remainingPercent() == 0 && usage.travelSteps == 2718;
}
static_assert(earlyBottomKeepsCalibration(), "Bottom contact must not replace measured travel");

constexpr bool progressiveDosesReturnHome() {
  Usage usage;
  if (planDose(usage, 5).valid()) return false; // Never start before homing.
  usage.homeReached();
  const DosePlan first = planDose(usage, 5);
  if (!first.valid() || first.squeezeStart != 815 || first.target != 820) return false;
  for (uint32_t i = 0; i < first.target; ++i) usage.downStep();
  if (usage.remainingPercent() != 70) return false;
  usage.positionKnown = false; // Return is in progress, not ready for another dose.
  if (planDose(usage, 5).valid()) return false;
  usage.homeReached();
  const DosePlan second = planDose(usage, 5);
  if (usage.positionSteps != 0 || usage.usedSteps != 820 ||
      second.squeezeStart != 820 || second.target != 825) return false;
  for (uint32_t i = 0; i < second.squeezeStart; ++i) usage.downStep();
  if (usage.usedSteps != 820) return false; // Retracing is not another 820-step dose.
  for (uint32_t i = second.squeezeStart; i < second.target; ++i) usage.downStep();
  usage.homeReached();
  const DosePlan third = planDose(usage, 50);
  if (third.squeezeStart != 825 || third.target != 875 || second.target != 825) return false;
  return usage.newTube() && planDose(usage, 5).target == 820;
}
static_assert(progressiveDosesReturnHome(), "Dose targets advance after each return; a new tube resets the starting point");

constexpr bool largeDosesStopAtCalibratedEnd() {
  Usage usage;
  usage.homeReached();
  const DosePlan first = planDose(usage, 1000);
  if (first.target != 1815) return false;
  for (uint32_t i = 0; i < first.target; ++i) usage.downStep();
  usage.homeReached();
  const DosePlan last = planDose(usage, 1000);
  if (!last.valid() || last.squeezeStart != 1815 || last.target != 2718) return false;
  for (uint32_t i = 0; i < last.target; ++i) usage.downStep();
  usage.homeReached();
  if (!usage.empty || usage.remainingPercent() != 0 || planDose(usage, 5).valid()) return false;
  usage.empty = false; // Legacy record with a full travel count still cannot overrun.
  if (planDose(usage, 5).valid()) return false;
  return usage.newTube() && planDose(usage, 1000).target == 1815;
}
static_assert(largeDosesStopAtCalibratedEnd(), "Clip a final dose at 2718, then block dispensing until a new tube");

constexpr bool progressiveDosesPreservePriorProgress() {
  const SavedState saved{1, 25, 2718, 1400, 0};
  Usage usage;
  usage.usedSteps = saved.used;
  usage.homeReached();
  const DosePlan restored = planDose(usage, saved.dose);
  if (restored.squeezeStart != 1400 || restored.target != 1425) return false;
  usage.usedSteps = 400; // Interrupted approach must still reach the initial squeeze.
  if (planDose(usage, 5).target != 820) return false;
  usage.positionSteps = 1000; // Starting after a manual downward move.
  if (planDose(usage, 5).target != 1005) return false;
  usage.bottomReached(); // An early bottom switch also blocks subsequent doses.
  usage.homeReached();
  return !planDose(usage, 5).valid() && usage.usedSteps == 2718;
}
static_assert(progressiveDosesPreservePriorProgress(), "Saved, interrupted and manually positioned travel produce bounded targets");

constexpr bool fullDownStopsAtBottom() {
  DownTravelGuard travel;
  travel.begin(0, 0, true);
  for (uint32_t i = 0; i < 2718; ++i) {
    if (travel.check(i * 10, i < 8, false, false) != TravelDecision::STEP) return false;
    travel.stepped();
  }
  if (travel.check(27180, false, true, false) != TravelDecision::WAIT) return false;
  return travel.steps == 2718 &&
         travel.check(27205, false, true, true) == TravelDecision::AT_BOTTOM;
}
static_assert(fullDownStopsAtBottom(), "Down travel pauses on first contact and finishes on stable contact");

constexpr bool fullDownFromMiddleIsBounded() {
  DownTravelGuard travel;
  travel.begin(0, 2000, false);
  if (travel.stepBudget != 818) return false;
  for (uint32_t i = 0; i < 818; ++i) {
    if (travel.check(i * 10, false, false, false) != TravelDecision::STEP) return false;
    travel.stepped();
  }
  return travel.check(8180, false, false, false) == TravelDecision::TIMEOUT;
}
static_assert(fullDownFromMiddleIsBounded(), "Missing bottom switch stops at the remaining travel budget");

constexpr bool fullDownDetectsReversedMotion() {
  DownTravelGuard travel;
  travel.begin(0, 0, true);
  for (uint32_t i = 0; i < 100; ++i) {
    if (travel.check(i, true, false, false) != TravelDecision::STEP) return false;
    travel.stepped();
  }
  if (travel.check(100, true, false, false) != TravelDecision::TOP_ERROR) return false;
  travel.begin(200, 500, false);
  return travel.check(201, true, false, false) == TravelDecision::TOP_ERROR;
}
static_assert(fullDownDetectsReversedMotion(), "Top must release and must not be reached again going down");

constexpr bool fullDownTimingAndEndpoints() {
  DownTravelGuard travel;
  travel.begin(UINT32_MAX - 100, 0, false);
  if (travel.check(200, false, false, false) != TravelDecision::STEP) return false;
  travel.begin(0, 2718, false);
  if (travel.check(0, false, true, true) != TravelDecision::AT_BOTTOM || travel.steps != 0) return false;
  travel.begin(0, 0, false);
  return travel.check(FULL_TRAVEL_TIMEOUT_MS, false, false, false) == TravelDecision::TIMEOUT;
}
static_assert(fullDownTimingAndEndpoints(), "Down travel handles timer wrap, an already-active limit and timeout");

constexpr bool sensorLifecycle() {
  ObjectTrigger sensor;
  sensor.initialize(true, 0);
  if (sensor.update(true, 1000, true)) return false; // Present at boot.
  sensor.update(false, 1100, true);
  sensor.update(false, 1400, true);
  if (!sensor.armed || sensor.update(true, 1500, true)) return false;
  if (sensor.update(true, 1599, true) || !sensor.update(true, 1600, true)) return false;
  if (sensor.update(true, 5000, true)) return false; // Held in place.
  sensor.update(false, 5100, true);
  sensor.update(true, 5200, true); // Brief clear must not rearm.
  if (sensor.update(true, 5400, true)) return false;
  sensor.update(false, 5500, false); // Menus, homing, faults or active dose.
  sensor.update(false, 5900, false);
  sensor.update(true, 6000, false);
  if (sensor.update(true, 6500, true)) return false; // Do not queue detection.
  sensor.update(false, 6600, true);
  sensor.update(false, 6900, true);
  sensor.update(true, 7000, true);
  return sensor.update(true, 7100, true);
}
static_assert(sensorLifecycle(), "One dose per stable insertion; no queued or repeated doses");

constexpr bool sensorTimerWrap() {
  ObjectTrigger sensor;
  sensor.initialize(false, UINT32_MAX - 100);
  sensor.update(false, 250, true);
  sensor.update(true, 300, true);
  return sensor.update(true, 400, true);
}
static_assert(sensorTimerWrap(), "Sensor debounce survives millis rollover");

constexpr bool savedStateValidation() {
  SavedState saved;
  if (!saved.valid()) return false;
  saved.dose = 0;
  if (saved.valid()) return false;
  saved.dose = DEFAULT_DOSE_STEPS;
  saved.version = 2;
  if (saved.valid()) return false;
  saved.version = 1;
  saved.travel = MAX_TRACKED_STEPS + 1;
  return !saved.valid();
}
static_assert(savedStateValidation(), "Invalid stored settings are rejected");
