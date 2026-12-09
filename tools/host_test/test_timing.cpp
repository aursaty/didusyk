// Host test for the timing engine: g++ -std=c++17 -Imain/tea tools/host_test/test_timing.cpp -o tt && ./tt
// Cases mirror frontend/src/utils/timing.test.ts and backend tests, so all three engines agree.
#include <cassert>
#include <cstdio>
#include "timing.h"
#include "utf8.h"

static void expectSchedule(const Timing& t, std::initializer_list<int> want) {
  int step = 1;
  for (int sec : want) {
    int got = durationForStep(t, step);
    if (got != sec) { std::printf("step %d: want %d got %d\n", step, sec, got); assert(false); }
    step++;
  }
}

static void test_schedule() {
  Timing t; t.start = 10; t.base = 5; t.accel = 3; t.maxSteps = 6;
  expectSchedule(t, {10, 15, 23, 34, 48, 65, 85});  // runs past maxSteps

  Timing o; o.start = 10; o.base = 5; o.accel = 0; o.maxSteps = 4; o.pins = {{2, 99}}; o.last = 300;
  expectSchedule(o, {10, 99, 20, 25, 30, 35});  // "last" never alters the schedule

  Timing api; api.start = 10; api.base = 5; api.accel = 3; api.maxSteps = 5; api.pins = {{2, 65}}; api.last = 300;
  expectSchedule(api, {10, 65, 23, 34, 48, 65});
  assert(durationForStep(api, 0) == 10);
}

static Timing basic() { Timing t; t.start = 20; t.base = 5; t.maxSteps = 3; t.last = 300; return t; }

static void test_session() {
  Session s(basic());
  assert(s.phase == Phase::Ready && s.displaySec(0) == 20);
  s.enter(0);
  assert(s.phase == Phase::Running);
  assert(!s.tick(19999) && s.displaySec(19999) == 1);
  assert(s.tick(20000) && s.phase == Phase::Done);
  assert(!s.tick(20100));  // fires once
  s.enter(20200);
  assert(s.step == 2 && s.phase == Phase::Ready && s.durationSec() == 25);

  // pause/resume keeps exact ms
  Session p(basic());
  p.enter(0); p.enter(5500);
  assert(p.phase == Phase::Paused && p.remainingMs == 14500 && p.displaySec(99999) == 15);
  p.enter(10000);
  assert(!p.tick(24499) && p.tick(24500));

  // last one: switches time, cleared by changing steep, ends the session
  Session l(basic());
  l.toggleLast();
  assert(l.lastOne && l.durationSec() == 300 && l.displaySec(0) == 300);
  l.goTo(3);
  assert(!l.lastOne && l.durationSec() == 30);
  l.toggleLast(); l.enter(1000);
  assert(l.tick(301000) && l.phase == Phase::SessionDone);
  l.enter(302000);
  assert(l.phase == Phase::SessionDone && l.step == 3);

  // no last time configured: switch is a no-op
  Timing nl = basic(); nl.last = -1;
  Session n(nl); n.toggleLast();
  assert(!n.lastOne && n.durationSec() == 20);

  // bounds and extras
  Session b(basic());
  b.goTo(0); assert(b.step == 1);
  b.goTo(4); assert(b.extra() && b.durationSec() == 35);

  // restart while running resets to Ready with full time
  Session r(basic());
  r.enter(0); r.restart();
  assert(r.phase == Phase::Ready && r.displaySec(5000) == 20);

  // millis() wraparound
  Session w(basic());
  uint32_t t0 = 0xFFFFFFFFu - 1000;
  w.enter(t0);
  assert(!w.tick(t0 + 19999) && w.tick(t0 + 20000));
}

static void test_apply_override() {
  Timing t;
  applyOverride(t, "last", 240);
  applyOverride(t, "6", 65);
  applyOverride(t, "bogus", 9);  // ignored, like the backend validator would reject it
  assert(t.last == 240 && t.pins.size() == 1 && t.pins.at(6) == 65);
}

static void test_utf8_boundary() {
  const char* s = "Ба";  // two 2-byte letters
  assert(utf8Boundary(s, 4) == 4);
  assert(utf8Boundary(s, 3) == 2);  // never cut a letter in half
  assert(utf8Boundary(s, 1) == 0);
  assert(utf8Boundary("abc", 2) == 2);
}

int main() {
  test_utf8_boundary();
  test_schedule();
  test_apply_override();
  test_session();
  std::puts("timing tests passed");
}
