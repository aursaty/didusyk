// Gongfu steep schedule + session state. No Arduino deps so it's host-testable (test/test_timing.cpp).
// Copied verbatim from teadb/cardputer/src/timing.h. Must stay in sync with backend/app/core/timing.py and frontend/src/utils/timing.ts (+ SteepTimer.vue).
#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>

struct Timing {
  int start = 20, base = 5, accel = 0, maxSteps = 8;
  std::map<int, int> pins;  // overrides: steep number -> seconds
  int last = -1;            // "last" override; only used by the "do the last one" switch
};

// Maps one timing_strategy.overrides entry: "last" or a steep number ("6"); anything else is ignored
inline void applyOverride(Timing& t, const char* key, int sec) {
  if (std::strcmp(key, "last") == 0) {
    t.last = sec;
    return;
  }
  char* end;
  long n = std::strtol(key, &end, 10);
  if (*key && !*end && n >= 1) t.pins[(int)n] = sec;
}

// step 1 = start; step 2 = start + base; step n>=3 = prev + base + (n-2)*accel; pins override single steeps
inline int durationForStep(const Timing& t, int step) {
  if (step < 1) return t.start;
  auto pin = t.pins.find(step);
  if (pin != t.pins.end()) return pin->second;
  int d = t.start;
  for (int n = 2; n <= step; n++) d += t.base + (n - 2) * t.accel;
  return d;
}

enum class Phase { Ready, Running, Paused, Done, SessionDone };

struct Session {
  Timing t;
  int step = 1;
  bool lastOne = false;
  Phase phase = Phase::Ready;
  uint32_t remainingMs = 0;
  uint32_t endMs = 0;

  explicit Session(const Timing& timing) : t(timing) { remainingMs = durationSec() * 1000u; }

  int durationSec() const { return lastOne && t.last > 0 ? t.last : durationForStep(t, step); }
  bool extra() const { return step > t.maxSteps; }

  void enter(uint32_t now) {
    switch (phase) {
      case Phase::Ready:
      case Phase::Paused:
        endMs = now + remainingMs;
        phase = Phase::Running;
        break;
      case Phase::Running:
        remainingMs = left(now);
        phase = Phase::Paused;
        break;
      case Phase::Done: goTo(step + 1); break;
      case Phase::SessionDone: break;
    }
  }

  void goTo(int s) {
    if (s < 1) return;
    step = s;
    lastOne = false;
    restart();
  }

  void restart() {
    phase = Phase::Ready;
    remainingMs = durationSec() * 1000u;
  }

  void toggleLast() {
    if (t.last <= 0) return;
    lastOne = !lastOne;
    restart();
  }

  // True exactly once, when a running steep reaches zero
  bool tick(uint32_t now) {
    if (phase != Phase::Running || left(now) > 0) return false;
    remainingMs = 0;
    phase = lastOne ? Phase::SessionDone : Phase::Done;
    return true;
  }

  // Seconds to show, rounded up so 00:00 appears exactly when the chime rings
  int displaySec(uint32_t now) const {
    uint32_t ms = phase == Phase::Running ? left(now) : remainingMs;
    return (int)((ms + 999) / 1000);
  }

 private:
  uint32_t left(uint32_t now) const {
    int32_t d = (int32_t)(endMs - now);  // wrap-safe
    return d > 0 ? (uint32_t)d : 0;
  }
};
