// Tier-1 coverage for the touch -> mouse gesture classifier
// (hosts/shared/touch_gesture.h). Only a touch device can produce its input,
// so every transition is pinned here instead: tap, immediate press and drag,
// pan, long press, double tap, cancel, extra pointers, deadlines, and the
// scroll sign + release velocity the shared kinetics are fed with.

#include "neui_test.h"

#include "scroll_kinetics.h"
#include "touch_gesture.h"

#include <cstdint>
#include <initializer_list>
#include <limits>

using namespace neui_detail;
using K = TouchActionKind;

namespace {

constexpr uint64_t NP = k_touch_no_pending_input;

TouchSample smp(TouchPhase ph, float x, float y, uint64_t t, int32_t id = 0,
                TouchTool tool = TouchTool::Finger)
{
  TouchSample s;
  s.phase      = ph;
  s.x          = x;
  s.y          = y;
  s.time_ms    = t;
  s.pointer_id = id;
  s.tool       = tool;
  return s;
}

TouchSample down(float x, float y, uint64_t t, int32_t id = 0) { return smp(TouchPhase::Down, x, y, t, id); }
TouchSample move(float x, float y, uint64_t t, int32_t id = 0) { return smp(TouchPhase::Move, x, y, t, id); }
TouchSample up(float x, float y, uint64_t t, int32_t id = 0)   { return smp(TouchPhase::Up, x, y, t, id); }
TouchSample cancel(uint64_t t)                                 { return smp(TouchPhase::Cancel, 0, 0, t); }

TouchSample first(float x, float y, uint64_t t, int32_t id = 0)
{
  TouchSample s = smp(TouchPhase::Down, x, y, t, id);
  s.new_stream = true;
  return s;
}

TouchTargetTraits immediate(uint32_t target = 0)
{
  TouchTargetTraits tr;
  tr.immediate_down = true;
  tr.target = target;
  return tr;
}
TouchTargetTraits deferred(bool can_pan = true, uint32_t target = 0)
{
  TouchTargetTraits tr;
  tr.can_pan = can_pan;
  tr.target = target;
  return tr;
}

bool kinds(const TouchActions& a, std::initializer_list<K> want)
{
  if (a.count != want.size()) return false;
  uint32_t i = 0;
  for (K k : want)
    if (a[i++].kind != k) return false;
  return true;
}

}  // namespace

TEST_CASE("touch: tap on a deferred target is DOWN, UP, CLICK at the release")
{
  TouchGesture g;
  CHECK(g.accepts_down());
  CHECK(kinds(g.feed(down(10, 10, 1000), deferred()), {}));
  CHECK(g.active());
  CHECK_FALSE(g.accepts_down());
  CHECK(kinds(g.feed(move(13, 12, 1020)), {}));   // inside the slop: nothing, no MOVE
  auto a = g.feed(up(14, 13, 1060));
  REQUIRE(kinds(a, { K::MouseDown, K::MouseUp, K::Click }));
  for (uint32_t i = 0; i < a.count; ++i) {
    CHECK_EQ(a[i].x, 14.0f);
    CHECK_EQ(a[i].y, 13.0f);
  }
  CHECK_FALSE(g.active());
  CHECK(g.accepts_down());
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
}

TEST_CASE("touch: an immediate target gets DOWN at once, then UP + CLICK")
{
  TouchGesture g;
  auto a = g.feed(down(50, 60, 0), immediate());
  REQUIRE(kinds(a, { K::MouseDown }));
  CHECK_EQ(a[0].x, 50.0f);
  CHECK_EQ(a[0].y, 60.0f);
  CHECK(kinds(g.feed(up(50, 60, 80)), { K::MouseUp, K::Click }));
}

TEST_CASE("touch: drag on an immediate target is MOVEs from the first pixel, never a scroll")
{
  TouchGesture g;
  g.feed(down(50, 50, 0), immediate());
  auto a = g.feed(move(51, 50, 10));   // inside the slop: a knob follows it
  REQUIRE(kinds(a, { K::MouseMove }));
  CHECK_EQ(a[0].x, 51.0f);
  a = g.feed(move(50, 120, 20));       // far past the slop: still a MOVE
  REQUIRE(kinds(a, { K::MouseMove }));
  CHECK_EQ(a[0].y, 120.0f);
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);   // the long press is off
  CHECK(kinds(g.tick(5000, NP), {}));
  a = g.feed(up(50, 130, 40));
  REQUIRE(kinds(a, { K::MouseUp, K::Click }));
  CHECK_EQ(a[0].y, 130.0f);
}

TEST_CASE("touch: past the slop a deferred touch pans, and the slop itself is not scrolled")
{
  TouchGesture g;
  g.feed(down(100, 100, 0), deferred());
  CHECK(kinds(g.feed(move(100, 105, 10)), {}));
  auto a = g.feed(move(100, 110, 20));   // 10 px > 8: the pan starts
  REQUIRE(kinds(a, { K::ScrollBegin }));
  CHECK_EQ(a[0].x, 100.0f);   // latch the target under the DOWN point
  CHECK_EQ(a[0].y, 100.0f);
  a = g.feed(move(97, 125, 30));
  REQUIRE(kinds(a, { K::ScrollDelta }));
  CHECK_EQ(a[0].dx, -3.0f);
  CHECK_EQ(a[0].dy, 15.0f);
  CHECK(kinds(g.feed(move(97, 125, 35)), {}));   // no motion, no delta
  a = g.feed(up(97, 125, 40));
  REQUIRE(kinds(a, { K::ScrollEnd }));   // no tap: the row is never selected
  CHECK_FALSE(a[0].cancelled);
}

TEST_CASE("touch: a pan that comes back inside the slop is still a pan")
{
  TouchGesture g;
  g.feed(down(100, 100, 0), deferred());
  REQUIRE(kinds(g.feed(move(100, 120, 10)), { K::ScrollBegin }));
  auto a = g.feed(move(100, 101, 20));
  REQUIRE(kinds(a, { K::ScrollDelta }));
  CHECK_EQ(a[0].dy, -19.0f);
  a = g.feed(up(100, 100, 400));
  REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));   // the release's own motion
  CHECK_EQ(a[0].dy, -1.0f);
}

TEST_CASE("touch: a release that is the first sample past the slop is no tap")
{
  {  // over something scrollable: a swipe too short to have scrolled
    // (a named target, so this is the pannable rule and not rule 4's
    // unattributable drift)
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred(true, 8));
    CHECK(kinds(g.feed(up(0, 30, 20)), {}));
    CHECK(g.accepts_down());
    g.feed(down(0, 30, 100), deferred(true, 8));   // and not the first of two taps
    CHECK(kinds(g.feed(up(0, 30, 120)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // over nothing scrollable: the candidate tap of iOS's inert pan
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred(false, 9));
    CHECK(kinds(g.feed(up(0, 30, 20)), { K::MouseDown, K::MouseUp, K::Click }));
  }
}

TEST_CASE("touch: a deferred touch over nothing scrollable stays a candidate tap")
{
  // iOS: the pan stays inert there, and the lift still taps (the platform
  // checks it lands on the same widget). No long press once it has moved.
  TouchGesture g;
  g.feed(down(10, 10, 0), deferred(/*can_pan*/ false, /*target*/ 5));
  CHECK(kinds(g.feed(move(40, 10, 20)), {}));
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
  CHECK(kinds(g.tick(2000, NP), {}));
  auto a = g.feed(up(40, 12, 2100));
  REQUIRE(kinds(a, { K::MouseDown, K::MouseUp, K::Click }));
  CHECK_EQ(a[0].x, 40.0f);
}

TEST_CASE("touch: a drifted tap is neither the first nor the second half of a double tap")
{
  {  // drifted first tap; the second is inside 400 ms and 32 px of its DOWN
     // and on the same target, so only "it drifted" keeps it single
    TouchGesture g;
    g.feed(down(10, 10, 0), deferred(false, 5));
    g.feed(move(40, 10, 20));
    REQUIRE(kinds(g.feed(up(40, 10, 60)), { K::MouseDown, K::MouseUp, K::Click }));
    g.feed(down(12, 10, 300), deferred(false, 5));
    CHECK(kinds(g.feed(up(12, 10, 340)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // clean first tap, drifted second: a plain DOWN / UP / CLICK
    TouchGesture g;
    g.feed(down(10, 10, 0), deferred(false, 5));
    REQUIRE(kinds(g.feed(up(10, 10, 40)), { K::MouseDown, K::MouseUp, K::Click }));
    g.feed(down(12, 10, 200), deferred(false, 5));
    g.feed(move(40, 10, 220));
    CHECK(kinds(g.feed(up(40, 10, 260)), { K::MouseDown, K::MouseUp, K::Click }));
  }
}

TEST_CASE("touch: a tap the platform rejected is not the first half of a double tap")
{
  // The release landed on another widget than the DOWN: the platform drops
  // the tap and says so; the next tap on the first widget is a single tap.
  TouchGesture g;
  g.feed(down(10, 10, 0), deferred(false, 1));
  g.feed(move(16, 10, 20));                      // inside the slop, onto row 2
  REQUIRE(kinds(g.feed(up(16, 10, 50)), { K::MouseDown, K::MouseUp, K::Click }));
  g.tap_rejected();
  g.feed(down(10, 10, 200), deferred(false, 1));
  CHECK(kinds(g.feed(up(10, 10, 250)), { K::MouseDown, K::MouseUp, K::Click }));
  // ... without the call it would have doubled
  TouchGesture h;
  h.feed(down(10, 10, 0), deferred(false, 1));
  h.feed(up(16, 10, 50));
  h.feed(down(10, 10, 200), deferred(false, 1));
  CHECK(kinds(h.feed(up(10, 10, 250)), { K::DblClick, K::MouseUp, K::Click }));
  // ... and it is harmless with nothing remembered
  TouchGesture i;
  i.tap_rejected();
  i.feed(down(0, 0, 0), immediate());
  CHECK(kinds(i.feed(up(0, 0, 10)), { K::MouseUp, K::Click }));
}

TEST_CASE("touch: a deferred tap carries its DOWN point and target on every action")
{
  {  // drifted on a non-pannable target: the platform compares (ox, oy) /
     // target with the widget under (x, y) before performing it
    TouchGesture g;
    g.feed(down(10, 20, 0), deferred(false, 42));
    g.feed(move(60, 20, 50));
    auto a = g.feed(up(70, 22, 100));
    REQUIRE(kinds(a, { K::MouseDown, K::MouseUp, K::Click }));
    for (uint32_t i = 0; i < a.count; ++i) {
      CHECK_EQ(a[i].x, 70.0f);
      CHECK_EQ(a[i].ox, 10.0f);
      CHECK_EQ(a[i].oy, 20.0f);
      CHECK_EQ(a[i].target, 42u);
    }
  }
  {  // target unknown (0): nobody can attribute a drifted tap - not emitted
    TouchGesture g;
    g.feed(down(10, 20, 0), deferred(false, 0));
    g.feed(move(60, 20, 50));
    CHECK(kinds(g.feed(up(70, 22, 100)), {}));
    CHECK(g.accepts_down());
    // ... the same release as the first sample past the slop
    g.feed(down(10, 20, 200), deferred(false, 0));
    CHECK(kinds(g.feed(up(10, 60, 220)), {}));
    // ... but a tap inside the slop still taps with an unknown target
    g.feed(down(10, 20, 1000), deferred(false, 0));
    CHECK(kinds(g.feed(up(14, 23, 1040)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // origin on the other action kinds too
    TouchGesture g;
    g.feed(down(5, 6, 0), deferred(true, 3));
    auto a = g.feed(move(5, 30, 10));
    REQUIRE(kinds(a, { K::ScrollBegin }));
    CHECK_EQ(a[0].ox, 5.0f);
    CHECK_EQ(a[0].oy, 6.0f);
    CHECK_EQ(a[0].target, 3u);
    a = g.feed(move(5, 40, 20));
    REQUIRE(kinds(a, { K::ScrollDelta }));
    CHECK_EQ(a[0].oy, 6.0f);
    a = g.feed(up(5, 50, 30));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    CHECK_EQ(a[1].target, 3u);
    TouchGesture i;
    a = i.feed(down(7, 8, 0), immediate(11));
    REQUIRE(kinds(a, { K::MouseDown }));
    CHECK_EQ(a[0].ox, 7.0f);
    a = i.feed(move(9, 30, 10));
    CHECK_EQ(a[0].oy, 8.0f);
    CHECK_EQ(a[0].target, 11u);
  }
}

TEST_CASE("touch: long press on a deferred target fires from tick and swallows the rest")
{
  TouchGesture g;
  g.feed(down(20, 30, 1000), deferred());
  CHECK_EQ(g.next_deadline_ms(), 1500u);
  CHECK(kinds(g.tick(1499, NP), {}));
  auto a = g.tick(1500, NP);
  REQUIRE(kinds(a, { K::RButtonDown, K::RButtonUp }));
  CHECK_EQ(a[0].x, 20.0f);
  CHECK_EQ(a[0].y, 30.0f);
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
  CHECK(kinds(g.tick(1600, NP), {}));                    // fires once
  CHECK(kinds(g.feed(move(22, 31, 1600)), {}));
  CHECK(kinds(g.feed(up(22, 31, 1700)), {}));        // the release is no click
  CHECK(g.accepts_down());
}

TEST_CASE("touch: long press on an immediate target ends the left press first")
{
  TouchGesture g;
  g.feed(down(20, 30, 0), immediate());
  // A resting finger's tremor, up to the jitter allowance: still held still.
  CHECK(kinds(g.feed(move(22, 30, 100)), { K::MouseMove }));
  CHECK(kinds(g.feed(move(20, 33, 200)), { K::MouseMove }));   // exactly 3 px
  auto a = g.tick(500, NP);
  REQUIRE(kinds(a, { K::MouseUp, K::RButtonDown, K::RButtonUp }));
  CHECK_EQ(a[1].x, 20.0f);   // at the DOWN point
  CHECK_EQ(a[1].y, 30.0f);
  CHECK(kinds(g.feed(up(23, 30, 900)), {}));
}

TEST_CASE("touch: a slow drag on an immediate target is never cut short by a long press")
{
  // 1 px per 80 ms: never 8 px in 500 ms, but past the 3 px allowance at the
  // fourth move - from then on it is a drag.
  TouchGesture g;
  CHECK_EQ(g.config().long_press_jitter_px, 3.0f);
  g.feed(down(100, 100, 0), immediate());
  for (int i = 1; i <= 3; ++i)
    CHECK(kinds(g.feed(move(100, 100.0f - (float)i, (uint64_t)i * 80)), { K::MouseMove }));
  CHECK_EQ(g.next_deadline_ms(), 500u);   // 3 px: still armed
  CHECK(kinds(g.feed(move(100, 96, 320)), { K::MouseMove }));
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
  CHECK(kinds(g.tick(500, NP), {}));
  CHECK(kinds(g.feed(move(100, 100, 600)), { K::MouseMove }));  // back home: still off
  CHECK(kinds(g.tick(5000, NP), {}));
  CHECK(kinds(g.feed(up(100, 100, 5000)), { K::MouseUp, K::Click }));

  // A deferred target keeps the slop rule: 4 px is still "held".
  TouchGesture d;
  d.feed(down(100, 100, 0), deferred());
  CHECK(kinds(d.feed(move(100, 96, 320)), {}));
  CHECK(kinds(d.tick(500, NP), { K::RButtonDown, K::RButtonUp }));
}

TEST_CASE("touch: movement past the slop before the deadline cancels the long press")
{
  TouchGesture g;
  g.feed(down(0, 0, 0), immediate());
  CHECK_EQ(g.next_deadline_ms(), 500u);
  g.feed(move(0, 9, 100));
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
  g.feed(move(0, 0, 200));                 // coming back does not re-arm it
  CHECK(kinds(g.tick(10000, NP), {}));
  CHECK(kinds(g.feed(up(0, 0, 10001)), { K::MouseUp, K::Click }));

  TouchGesture d;
  d.feed(down(0, 0, 0), deferred());
  REQUIRE(kinds(d.feed(move(9, 0, 100)), { K::ScrollBegin }));
  CHECK(kinds(d.tick(600, NP), {}));
}

TEST_CASE("touch: long press then drag is swallowed whole")
{
  TouchGesture g;
  g.feed(down(5, 5, 0), deferred());
  REQUIRE(kinds(g.tick(500, NP), { K::RButtonDown, K::RButtonUp }));
  CHECK(kinds(g.feed(move(5, 80, 520)), {}));   // no pan, no MOVE
  CHECK(kinds(g.feed(move(5, 160, 540)), {}));
  CHECK(kinds(g.feed(up(5, 160, 560)), {}));
}

TEST_CASE("touch: a late tick never reorders - feed runs a passed deadline first")
{
  TouchGesture g;
  g.feed(down(0, 0, 0), immediate());
  // The platform never ticked; a move at 700 arrives first.
  auto a = g.feed(move(1, 1, 700));
  CHECK(kinds(a, { K::MouseUp, K::RButtonDown, K::RButtonUp }));
  CHECK(kinds(g.feed(up(1, 1, 800)), {}));
}

TEST_CASE("touch: a deadline near the end of time saturates instead of wrapping")
{
  const uint64_t t0 = UINT64_MAX - 100;   // + 500 would wrap to 399
  TouchGesture g;
  CHECK(kinds(g.feed(down(0, 0, t0), immediate()), { K::MouseDown }));
  CHECK_EQ(g.next_deadline_ms(), UINT64_MAX - 1);   // armed, not "none"
  CHECK(kinds(g.feed(move(1, 0, t0 + 10)), { K::MouseMove }));   // no early fire
  CHECK(kinds(g.tick(UINT64_MAX - 2, NP), {}));
  CHECK(kinds(g.tick(UINT64_MAX - 1, NP), { K::MouseUp, K::RButtonDown, K::RButtonUp }));
  CHECK(kinds(g.feed(up(1, 0, UINT64_MAX - 1)), {}));
  CHECK(g.accepts_down());

  TouchGesture d;   // and a tap released before it is a tap
  d.feed(down(0, 0, t0), deferred());
  CHECK(kinds(d.feed(up(0, 0, t0 + 60)), { K::MouseDown, K::MouseUp, K::Click }));
}

TEST_CASE("touch: tick never fires a deadline later than the oldest queued sample")
{
  {  // the loop stalled: a DOWN at 0 and its UP at 80 are both queued when
     // the wall clock says 700. Fed in order first, it is a tap.
    TouchGesture g;
    g.feed(down(10, 10, 0), deferred());
    // ... the UP (80) is still queued:
    CHECK(kinds(g.tick(700, 80), {}));
    CHECK_EQ(g.next_deadline_ms(), 500u);
    CHECK(kinds(g.feed(up(10, 10, 80)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // a queued sample AFTER the deadline: the long press did happen first
    TouchGesture g;
    g.feed(down(10, 10, 0), deferred());
    CHECK(kinds(g.tick(700, 600), { K::RButtonDown, K::RButtonUp }));
    CHECK(kinds(g.feed(up(10, 10, 600)), {}));
  }
  {  // exactly at the deadline: feed would fire it too, so tick may
    TouchGesture g;
    g.feed(down(10, 10, 0), deferred());
    CHECK(kinds(g.tick(700, 500), { K::RButtonDown, K::RButtonUp }));
  }
  {  // an empty queue: now alone decides
    TouchGesture g;
    g.feed(down(10, 10, 0), deferred());
    CHECK(kinds(g.tick(499, k_touch_no_pending_input), {}));
    CHECK(kinds(g.tick(500, k_touch_no_pending_input), { K::RButtonDown, K::RButtonUp }));
  }
}

TEST_CASE("touch: a cancel never runs an expired long press first")
{
  {
    TouchGesture g;
    g.feed(down(10, 10, 0), deferred());
    CHECK(kinds(g.feed(cancel(700)), {}));   // no tick came; still no menu
    CHECK(g.accepts_down());
    CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
  }
  {
    TouchGesture g;
    g.feed(down(10, 10, 0), immediate());
    CHECK(kinds(g.feed(cancel(700)), { K::CancelPress }));
  }
}

TEST_CASE("touch: double tap on a deferred target - DOWN UP CLICK, then DBLCLICK UP CLICK")
{
  TouchGesture g;
  g.feed(down(10, 10, 0), deferred(true, 7));
  CHECK(kinds(g.feed(up(10, 10, 60)), { K::MouseDown, K::MouseUp, K::Click }));
  g.feed(down(14, 12, 300), deferred(true, 7));   // 300 ms DOWN-to-DOWN, 4.5 px apart
  auto a = g.feed(up(14, 12, 360));
  // win32 parity: the DBLCLICK press ends with UP + CLICK, so a BUTTON
  // tapped twice clicks twice.
  REQUIRE(kinds(a, { K::DblClick, K::MouseUp, K::Click }));
  CHECK_EQ(a[0].x, 14.0f);
  // A third tap starts a fresh single tap.
  g.feed(down(14, 12, 450), deferred(true, 7));
  CHECK(kinds(g.feed(up(14, 12, 480)), { K::MouseDown, K::MouseUp, K::Click }));
  // ... which a fourth one then doubles.
  g.feed(down(14, 12, 600), deferred(true, 7));
  CHECK(kinds(g.feed(up(14, 12, 620)), { K::DblClick, K::MouseUp, K::Click }));
}

TEST_CASE("touch: four rapid taps on one target all click")
{
  for (int imm = 0; imm < 2; ++imm) {
    TouchGesture g;
    int clicks = 0, dbl = 0;
    for (int i = 0; i < 4; ++i) {
      const uint64_t t = (uint64_t)i * 150;
      TouchActions a = g.feed(down(10, 10, t), imm ? immediate(4) : deferred(true, 4));
      TouchActions b = g.feed(up(10, 10, t + 40));
      for (uint32_t k = 0; k < a.count; ++k) dbl += a[k].kind == K::DblClick;
      for (uint32_t k = 0; k < b.count; ++k) {
        clicks += b[k].kind == K::Click;
        dbl    += b[k].kind == K::DblClick;
      }
    }
    CHECK_EQ(clicks, 4);
    CHECK_EQ(dbl, 2);   // taps 2 and 4
  }
}

TEST_CASE("touch: double tap needs the same target")
{
  {  // neighbouring rows, 24 px apart: two single taps
    TouchGesture g;
    g.feed(down(50, 100, 0), deferred(true, 1));
    g.feed(up(50, 100, 60));
    g.feed(down(50, 124, 250), deferred(true, 2));
    CHECK(kinds(g.feed(up(50, 124, 310)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // a button, then a knob 30 px away: the knob gets a plain DOWN
    TouchGesture g;
    g.feed(down(50, 100, 0), deferred(true, 1));
    g.feed(up(50, 100, 60));
    CHECK(kinds(g.feed(down(80, 100, 300), immediate(2)), { K::MouseDown }));
    CHECK_EQ(g.next_deadline_ms(), 800u);   // an ordinary press: long press armed
  }
  {  // a known target vs an unknown one: different
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred(true, 1));
    g.feed(up(0, 0, 60));
    g.feed(down(0, 0, 200), deferred(true, 0));
    CHECK(kinds(g.feed(up(0, 0, 260)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // two unknown targets: the distance rule alone
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(up(0, 0, 60));
    g.feed(down(0, 5, 200), deferred());
    CHECK(kinds(g.feed(up(0, 5, 260)), { K::DblClick, K::MouseUp, K::Click }));
  }
}

TEST_CASE("touch: double tap mixing immediate and deferred touches of one target")
{
  {  // deferred first tap, immediate second: DBLCLICK at touch-down
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred(true, 6));
    g.feed(up(0, 0, 40));
    CHECK(kinds(g.feed(down(2, 2, 200), immediate(6)), { K::DblClick }));
    CHECK(kinds(g.feed(up(2, 2, 240)), { K::MouseUp, K::Click }));
  }
  {  // immediate first tap, deferred second: DBLCLICK at the release
    TouchGesture g;
    g.feed(down(0, 0, 0), immediate(6));
    g.feed(up(0, 0, 40));
    CHECK(kinds(g.feed(down(2, 2, 200), deferred(true, 6)), {}));
    CHECK(kinds(g.feed(up(2, 2, 240)), { K::DblClick, K::MouseUp, K::Click }));
  }
}

TEST_CASE("touch: double tap on an immediate target sends DBLCLICK at touch-down")
{
  TouchGesture g;
  g.feed(down(10, 10, 0), immediate());
  CHECK(kinds(g.feed(up(10, 10, 50)), { K::MouseUp, K::Click }));
  auto a = g.feed(down(10, 10, 200), immediate());
  REQUIRE(kinds(a, { K::DblClick }));
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);   // no long press on it
  CHECK(kinds(g.feed(move(10, 40, 220)), { K::MouseMove }));
  CHECK(kinds(g.feed(up(10, 40, 260)), { K::MouseUp, K::Click }));
}

TEST_CASE("touch: double tap boundaries - window and distance")
{
  TouchGesture cfg_probe;
  const auto& c = cfg_probe.config();
  CHECK_EQ(c.double_tap_ms, 400u);
  CHECK_EQ(c.double_tap_px, 32.0f);

  {  // exactly at the window: still a double tap
    TouchGesture g;
    g.feed(down(0, 0, 1000), deferred());
    g.feed(up(0, 0, 1050));
    g.feed(down(0, 0, 1400), deferred());
    CHECK(kinds(g.feed(up(0, 0, 1450)), { K::DblClick, K::MouseUp, K::Click }));
  }
  {  // out of the window
    TouchGesture g;
    g.feed(down(0, 0, 1000), deferred());
    g.feed(up(0, 0, 1050));
    g.feed(down(0, 0, 1401), deferred());
    CHECK(kinds(g.feed(up(0, 0, 1450)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // exactly 32 px apart: still a double tap
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(up(0, 0, 50));
    g.feed(down(32, 0, 200), deferred());
    CHECK(kinds(g.feed(up(32, 0, 250)), { K::DblClick, K::MouseUp, K::Click }));
  }
  {  // too far apart (33 px)
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(up(0, 0, 50));
    g.feed(down(33, 0, 200), deferred());
    CHECK(kinds(g.feed(up(33, 0, 250)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // a drag on an immediate target is not the first of two taps
    TouchGesture g;
    g.feed(down(0, 0, 0), immediate());
    g.feed(move(0, 30, 20));
    g.feed(move(0, 0, 40));
    g.feed(up(0, 0, 60));
    CHECK(kinds(g.feed(down(0, 0, 200), immediate()), { K::MouseDown }));
  }
  {  // a pan in between forgets the tap
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(up(0, 0, 30));
    g.feed(down(0, 0, 100), deferred());
    g.feed(move(0, 50, 120));
    g.feed(up(0, 50, 140));
    g.feed(down(0, 0, 200), deferred());
    CHECK(kinds(g.feed(up(0, 0, 230)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // double_tap_ms == 0 turns double taps off
    TouchGestureConfig off;
    off.double_tap_ms = 0;
    TouchGesture g(off);
    // Both DOWNs in the same millisecond: 0 ms apart is inside a 0 ms window,
    // so only the "0 = off" rule keeps this from doubling.
    g.feed(down(0, 0, 0), deferred());
    g.feed(up(0, 0, 0));
    g.feed(down(0, 0, 0), deferred());
    CHECK(kinds(g.feed(up(0, 0, 0)), { K::MouseDown, K::MouseUp, K::Click }));
  }
}

TEST_CASE("touch: the second tap of a double tap can still pan or long-press")
{
  {
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(up(0, 0, 30));
    g.feed(down(0, 0, 100), deferred());
    REQUIRE(kinds(g.feed(move(0, 20, 120)), { K::ScrollBegin }));
    CHECK(kinds(g.feed(up(0, 20, 140)), { K::ScrollEnd }));
  }
  {
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(up(0, 0, 30));
    g.feed(down(0, 0, 100), deferred());
    CHECK(kinds(g.tick(600, NP), { K::RButtonDown, K::RButtonUp }));
    CHECK(kinds(g.feed(up(0, 0, 700)), {}));
    // ... and the long press forgot the tap.
    g.feed(down(0, 0, 800), deferred());
    CHECK(kinds(g.feed(up(0, 0, 820)), { K::MouseDown, K::MouseUp, K::Click }));
  }
}

TEST_CASE("touch: cancel in every state releases without UP or CLICK")
{
  {  // pending deferred tap: dropped
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    CHECK(kinds(g.feed(cancel(10)), {}));
    CHECK(g.accepts_down());
    CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
    CHECK(kinds(g.tick(1000, NP), {}));
  }
  {  // immediate press: CANCEL_PRESS at the last point
    TouchGesture g;
    g.feed(down(0, 0, 0), immediate());
    g.feed(move(5, 6, 10));
    auto a = g.feed(cancel(20));
    REQUIRE(kinds(a, { K::CancelPress }));
    CHECK_EQ(a[0].x, 5.0f);
    CHECK_EQ(a[0].y, 6.0f);
  }
  {  // pan: ends with no fling
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(move(0, 30, 10));
    g.feed(move(0, 60, 20));
    auto a = g.feed(cancel(25));
    REQUIRE(kinds(a, { K::ScrollEnd }));
    CHECK(a[0].cancelled);
    CHECK_EQ(a[0].vx, 0.0f);
    CHECK_EQ(a[0].vy, 0.0f);
  }
  {  // after a long press: nothing left to end
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.tick(500, NP);
    CHECK(kinds(g.feed(cancel(600)), {}));
  }
  {  // idle: nothing; and a cancel forgets the last tap
    TouchGesture g;
    CHECK(kinds(g.feed(cancel(0)), {}));
    g.feed(down(0, 0, 10), deferred());
    g.feed(up(0, 0, 20));
    g.feed(cancel(30));
    g.feed(down(0, 0, 100), deferred());
    CHECK(kinds(g.feed(up(0, 0, 120)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // after a DBLCLICK on an immediate target: CANCEL_PRESS, no UP / CLICK
    TouchGesture g;
    g.feed(down(0, 0, 0), immediate());
    g.feed(up(0, 0, 10));
    REQUIRE(kinds(g.feed(down(0, 0, 100), immediate()), { K::DblClick }));
    CHECK(kinds(g.feed(cancel(110)), { K::CancelPress }));
    CHECK(g.accepts_down());
  }
  {  // a cancel ends every pointer, so the next DOWN starts a gesture
    TouchGesture g;
    g.feed(down(0, 0, 0, 1), deferred());
    g.feed(down(50, 0, 10, 2), deferred());
    g.feed(cancel(20));
    CHECK(g.accepts_down());
  }
}

TEST_CASE("touch: a second finger is ignored until every finger is up")
{
  TouchGesture g;
  g.feed(down(10, 10, 0, 7), immediate());
  CHECK_EQ(g.owner_pointer(), 7);
  CHECK_EQ(g.next_deadline_ms(), 500u);
  CHECK(kinds(g.feed(down(80, 80, 10, 3), immediate()), {}));
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);   // two fingers: no right click
  CHECK(kinds(g.feed(move(90, 90, 20, 3)), {}));
  CHECK(kinds(g.feed(move(11, 10, 30, 7)), { K::MouseMove }));
  CHECK(kinds(g.tick(2000, NP), {}));
  CHECK(kinds(g.feed(up(11, 10, 40, 7)), { K::MouseUp, K::Click }));
  // The owner is up, finger 3 still down: it does not take over, and a new
  // finger cannot start a gesture yet.
  CHECK_FALSE(g.active());
  CHECK_FALSE(g.accepts_down());
  CHECK(kinds(g.feed(move(95, 95, 50, 3)), {}));
  CHECK(kinds(g.feed(down(30, 30, 60, 4), deferred()), {}));
  CHECK(kinds(g.feed(up(30, 30, 70, 4)), {}));
  CHECK(kinds(g.feed(up(95, 95, 80, 3)), {}));
  CHECK(g.accepts_down());
  g.feed(down(30, 30, 1000, 4), deferred());
  CHECK(kinds(g.feed(up(30, 30, 1010, 4)), { K::MouseDown, K::MouseUp, K::Click }));
}

TEST_CASE("touch: a second finger abandons a pending deferred tap")
{
  {  // two-finger touch on a row: the owner's lift clicks nothing
    TouchGesture g;
    g.feed(down(10, 10, 0, 1), deferred(true, 3));
    CHECK(kinds(g.feed(down(60, 10, 20, 2)), {}));
    CHECK(kinds(g.feed(up(60, 10, 40, 2)), {}));         // even if it lifts first
    CHECK(kinds(g.tick(5000, NP), {}));                  // nor a long press
    CHECK(kinds(g.feed(up(10, 10, 5001, 1)), {}));
    CHECK(g.accepts_down());
    // ... and it is not the first half of a double tap.
    g.feed(down(10, 10, 5100, 1), deferred(true, 3));
    CHECK(kinds(g.feed(up(10, 10, 5140, 1)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // the second tap of a double tap is abandoned too
    TouchGesture g;
    g.feed(down(10, 10, 0, 1), deferred());
    g.feed(up(10, 10, 40, 1));
    g.feed(down(10, 10, 100, 1), deferred());
    g.feed(down(60, 10, 110, 2));
    CHECK(kinds(g.feed(up(10, 10, 140, 1)), {}));
  }
  {  // the owner may still pan
    TouchGesture g;
    g.feed(down(10, 10, 0, 1), deferred());
    g.feed(down(60, 10, 20, 2));
    CHECK(kinds(g.feed(move(10, 40, 30, 1)), { K::ScrollBegin }));
    CHECK(kinds(g.feed(up(10, 50, 40, 1)), { K::ScrollDelta, K::ScrollEnd }));
  }
  {  // an immediate press that is already down continues
    TouchGesture g;
    g.feed(down(10, 10, 0, 1), immediate());
    g.feed(down(60, 10, 20, 2));
    CHECK(kinds(g.feed(move(10, 40, 30, 1)), { K::MouseMove }));
    CHECK(kinds(g.feed(up(10, 40, 40, 1)), { K::MouseUp, K::Click }));
  }
  {  // ... but a two-finger press is not the first tap of a double tap
    TouchGesture g;
    g.feed(down(10, 10, 0, 1), immediate(4));
    g.feed(down(60, 10, 20, 2));
    g.feed(up(60, 10, 30, 2));
    CHECK(kinds(g.feed(up(10, 10, 40, 1)), { K::MouseUp, K::Click }));
    CHECK(kinds(g.feed(down(10, 10, 200, 1), immediate(4)), { K::MouseDown }));
  }
}

TEST_CASE("touch: pointer bookkeeping - non-owner UP, duplicate owner DOWN, overflow")
{
  {  // a non-owner UP while the owner is active changes nothing for the owner
    TouchGesture g;
    g.feed(down(0, 0, 0, 1), immediate());
    g.feed(down(50, 0, 10, 2));
    CHECK(kinds(g.feed(up(50, 0, 20, 2)), {}));
    CHECK(g.active());
    CHECK_EQ(g.owner_pointer(), 1);
    CHECK(kinds(g.feed(move(1, 2, 30, 1)), { K::MouseMove }));
    CHECK(kinds(g.feed(up(1, 2, 40, 1)), { K::MouseUp, K::Click }));
    CHECK(g.accepts_down());
  }
  {  // an UP of a pointer never seen, while the owner is active: ignored
    TouchGesture g;
    g.feed(down(0, 0, 0, 1), deferred());
    CHECK(kinds(g.feed(up(50, 0, 20, 9)), {}));
    CHECK(kinds(g.feed(up(0, 0, 40, 1)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // a duplicate DOWN with the owner's id is ignored, not a second finger
    TouchGesture g;
    g.feed(down(0, 0, 0, 1), immediate());
    CHECK(kinds(g.feed(down(5, 5, 10, 1), immediate()), {}));
    CHECK_EQ(g.next_deadline_ms(), 500u);   // still one finger: long press armed
    CHECK(kinds(g.feed(up(0, 0, 40, 1)), { K::MouseUp, K::Click }));
    CHECK(g.accepts_down());
  }
  {  // more ignored pointers than the list holds: still not accepting until
     // every one of them is up
    TouchGesture g;
    g.feed(down(0, 0, 0, 0), immediate());
    for (int i = 1; i <= 20; ++i) g.feed(down(0, 0, 1, i));
    g.feed(up(0, 0, 2, 0));
    for (int i = 1; i <= 19; ++i) {
      g.feed(up(0, 0, 3, i));
      CHECK_FALSE(g.accepts_down());
    }
    g.feed(up(0, 0, 3, 20));
    CHECK(g.accepts_down());
  }
}

TEST_CASE("touch: a new-stream DOWN recovers from lost UPs")
{
  {  // an ignored pointer's UP was lost: the next stream starts anyway
    TouchGesture g;
    g.feed(down(0, 0, 0, 0), deferred());
    g.feed(down(50, 50, 10, 1));
    g.feed(up(0, 0, 20, 0));               // pointer 1's UP never comes
    CHECK_FALSE(g.accepts_down());
    CHECK(kinds(g.feed(down(0, 0, 5000, 0), immediate()), {}));  // plain DOWN: still blocked
    CHECK(kinds(g.feed(first(0, 0, 5000, 0), immediate()), { K::MouseDown }));
    CHECK(kinds(g.feed(up(0, 0, 5050, 0)), { K::MouseUp, K::Click }));
    CHECK(g.accepts_down());
  }
  {  // the owner's own UP was lost mid-press: the old press is cancelled first
    TouchGesture g;
    g.feed(down(0, 0, 0, 3), immediate());
    g.feed(move(4, 4, 10, 3));
    auto a = g.feed(first(90, 90, 1000, 3), deferred());
    REQUIRE(kinds(a, { K::CancelPress }));
    CHECK_EQ(a[0].x, 4.0f);
    CHECK(g.active());
    CHECK(kinds(g.feed(up(90, 90, 1040, 3)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // ... or mid-pan: the scroll ends with no fling
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(move(0, 40, 10));
    auto a = g.feed(first(0, 0, 20), immediate());
    REQUIRE(kinds(a, { K::ScrollEnd, K::MouseDown }));
    CHECK(a[0].cancelled);
    CHECK_EQ(a[0].vy, 0.0f);
  }
  {  // on an idle, clean classifier it is just a DOWN
    TouchGesture g;
    CHECK(kinds(g.feed(first(0, 0, 0), immediate()), { K::MouseDown }));
  }
  {  // a knob touched after a lost UP: the platform asks wants_traits, not
     // accepts_down, and so passes the knob's traits
    TouchGesture g;
    g.feed(down(0, 0, 0, 0), deferred());
    g.feed(down(50, 50, 10, 1));
    g.feed(up(0, 0, 20, 0));                 // pointer 1's UP is lost
    TouchSample knob = first(200, 200, 5000, 0);
    CHECK_FALSE(g.accepts_down());
    REQUIRE(g.wants_traits(knob));
    auto a = g.feed(knob, immediate(77));
    REQUIRE(kinds(a, { K::MouseDown }));      // immediate: not a deferred tap
    CHECK_EQ(a[0].target, 77u);
    CHECK(kinds(g.feed(move(200, 230, 5010)), { K::MouseMove }));
    CHECK(kinds(g.feed(up(200, 230, 5020)), { K::MouseUp, K::Click }));
  }
  {  // wants_traits: plain DOWN only while accepting; never a non-DOWN
    TouchGesture g;
    CHECK(g.wants_traits(down(0, 0, 0)));
    g.feed(down(0, 0, 0, 1), deferred());
    CHECK_FALSE(g.wants_traits(down(5, 5, 10, 2)));
    CHECK(g.wants_traits(first(5, 5, 10, 2)));
    CHECK_FALSE(g.wants_traits(move(5, 5, 10, 1)));
  }
  {  // the stale gesture's expired long press is NOT run first (a lost UP is
     // a cancel, and a cancel opens no menu)
    TouchGesture g;
    g.feed(down(0, 0, 0), immediate());
    auto a = g.feed(first(90, 90, 5000), deferred());
    CHECK(kinds(a, { K::CancelPress }));
    TouchGesture d;
    d.feed(down(0, 0, 0), deferred());
    CHECK(kinds(d.feed(first(90, 90, 5000), immediate()), { K::MouseDown }));
  }
}

TEST_CASE("touch: time going backwards and non-finite samples")
{
  {  // a sample older than the DOWN: no reordering, no wrap, no fling
    TouchGesture g;
    g.feed(down(0, 0, 1000), immediate());
    CHECK(kinds(g.feed(move(1, 1, 10)), { K::MouseMove }));
    CHECK(kinds(g.tick(20, NP), {}));
    CHECK(kinds(g.feed(up(1, 1, 5)), { K::MouseUp, K::Click }));
    CHECK(g.accepts_down());
    // ... and a DOWN before the remembered tap is no double tap
    CHECK(kinds(g.feed(down(1, 1, 0), immediate()), { K::MouseDown }));
    g.feed(up(1, 1, 1));
  }
  {  // a pan released before its last move: zero velocity
    TouchGesture g;
    g.feed(down(0, 0, 100), deferred());
    g.feed(move(0, 40, 110));
    auto a = g.feed(up(0, 60, 50));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    CHECK_EQ(a[1].vy, 0.0f);
  }
  {  // non-finite coordinates: DOWN and MOVE are dropped
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    TouchGesture g;
    CHECK(kinds(g.feed(down(nan, nan, 0), deferred()), {}));
    CHECK_FALSE(g.active());
    g.feed(down(0, 0, 10), deferred());
    CHECK(kinds(g.feed(move(nan, 1, 20)), {}));
    CHECK(kinds(g.feed(move(0, inf, 30)), {}));
    REQUIRE(kinds(g.feed(move(0, 30, 40)), { K::ScrollBegin }));
    auto a = g.feed(move(0, 35, 50));
    REQUIRE(kinds(a, { K::ScrollDelta }));
    CHECK_EQ(a[0].dy, 5.0f);
    // ... and an UP still ends the gesture, at the last finite point
    a = g.feed(up(nan, nan, 60));
    REQUIRE(kinds(a, { K::ScrollEnd }));
    CHECK(a[0].vy > 0.0f);
    CHECK(g.accepts_down());
  }
}

TEST_CASE("touch: stylus follows the finger's rules and is reported as the owner's tool")
{
  TouchGesture g;
  g.feed(smp(TouchPhase::Down, 0, 0, 0, 1, TouchTool::Stylus), deferred());
  CHECK(g.owner_tool() == TouchTool::Stylus);
  CHECK(kinds(g.feed(smp(TouchPhase::Move, 3, 0, 10, 1, TouchTool::Stylus)), {}));
  CHECK(kinds(g.feed(smp(TouchPhase::Up, 3, 0, 20, 1, TouchTool::Stylus)),
              { K::MouseDown, K::MouseUp, K::Click }));
  g.feed(smp(TouchPhase::Down, 0, 0, 1000, 1, TouchTool::Stylus), immediate());
  CHECK(kinds(g.feed(smp(TouchPhase::Move, 0, 40, 1010, 1, TouchTool::Stylus)), { K::MouseMove }));
}

TEST_CASE("touch: deadline reporting follows the gesture")
{
  TouchGesture g;
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
  g.feed(down(0, 0, 12345), deferred());
  CHECK_EQ(g.next_deadline_ms(), 12845u);
  g.feed(up(0, 0, 12400));
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);

  TouchGestureConfig cfg;
  cfg.long_press_ms = 0;   // disabled
  TouchGesture off(cfg);
  off.feed(down(0, 0, 0), immediate());
  CHECK_EQ(off.next_deadline_ms(), k_touch_no_deadline);
  CHECK(kinds(off.tick(100000, NP), {}));

  cfg.long_press_ms = 400;  // Android 12's timeout
  TouchGesture a12(cfg);
  a12.feed(down(0, 0, 0), deferred());
  CHECK_EQ(a12.next_deadline_ms(), 400u);
  CHECK(kinds(a12.tick(400, NP), { K::RButtonDown, K::RButtonUp }));
}

TEST_CASE("touch: config defaults and their slop boundary")
{
  TouchGestureConfig c;
  CHECK_EQ(c.slop_px, 8.0f);
  CHECK_EQ(c.long_press_ms, 500u);
  CHECK_EQ(c.velocity_window_ms, 100u);
  CHECK_EQ(c.velocity_stop_ms, 40u);
  TouchGesture g;
  g.feed(down(0, 0, 0), deferred());
  CHECK(kinds(g.feed(move(0, 8, 10)), {}));        // exactly the slop: still a tap
  CHECK(kinds(g.feed(move(6, 6, 20)), { K::ScrollBegin }));  // 8.49 px: a circle, not a box
  g.reset();
  g.feed(down(0, 0, 0), deferred());
  CHECK(kinds(g.feed(move(5.6f, 5.6f, 10)), {}));  // 7.92 px
  CHECK(kinds(g.feed(move(5.7f, 5.7f, 20)), { K::ScrollBegin }));  // 8.06 px
}

TEST_CASE("touch: scroll sign - deltas and velocity are the finger's motion")
{
  TouchGesture g;
  g.feed(down(100, 300, 0), deferred());
  g.feed(move(100, 290, 8));                          // ScrollBegin (10 px up)
  auto a = g.feed(move(100, 270, 16));
  REQUIRE(kinds(a, { K::ScrollDelta }));
  CHECK_EQ(a[0].dy, -20.0f);                          // finger up -> negative
  g.feed(move(100, 250, 24));
  g.feed(move(100, 230, 32));
  a = g.feed(up(100, 210, 40));
  REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
  CHECK_EQ(a[0].dy, -20.0f);
  // A fast upward flick: velocity up, roughly 90 px over 40 ms.
  CHECK(a[1].vy < -1000.0f);
  CHECK(a[1].vy > -4000.0f);
  CHECK_EQ(a[1].vx, 0.0f);
}

TEST_CASE("touch: scroll sign against the real kinetics - the content follows the finger")
{
  // The convention the header claims, pinned against its consumer: feed each
  // ScrollDelta as a precise, finger-down ScrollWheelInput with delta_px = the
  // delta. The scroll position must DROP by what the finger moved down (the
  // content moves down with the finger, revealing what is above) and rise by
  // what it moved up.
  ScrollKinetics k;
  k.raw_px = 500.0;
  k.last_commit_px = 500;
  auto feed_kinetics = [&](const TouchActions& acts, bool began) {
    for (uint32_t i = 0; i < acts.count; ++i) {
      if (acts[i].kind != K::ScrollDelta) continue;
      ScrollWheelInput in;
      in.delta_px      = acts[i].dy;
      in.precise       = true;
      in.phase_began   = began;
      in.phase_changed = !began;
      scroll_wheel(k, in, 1000.0, 400.0, k.last_commit_px);
      k.last_commit_px = (int)k.raw_px;
      began = false;
    }
  };
  TouchGesture g;
  g.feed(down(50, 100, 0), deferred());
  REQUIRE(kinds(g.feed(move(50, 110, 10)), { K::ScrollBegin }));
  feed_kinetics(g.feed(move(50, 140, 20)), true);     // finger 30 px down
  CHECK(k.raw_px == neui_test::Approx(470.0));
  feed_kinetics(g.feed(move(50, 120, 30)), false);    // finger 20 px up
  CHECK(k.raw_px == neui_test::Approx(490.0));
}

TEST_CASE("touch: release velocity - window, rest, and their exact boundaries")
{
  {  // only the samples within 100 ms of the release count
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(move(0, 50, 100));
    g.feed(move(0, 100, 200));    // > 100 ms before the release: outside
    g.feed(move(100, 100, 280));
    g.feed(move(150, 100, 300));
    auto a = g.feed(up(160, 100, 310));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    // Rightwards and fast; the old downward motion does not leak in.
    CHECK(a[1].vx > 1000.0f);
    CHECK(a[1].vx < 5000.0f);
    CHECK(a[1].vy == neui_test::Approx(0.0));
  }
  {  // the finger rested 50 ms (no samples) before lifting: no fling
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(move(0, 40, 10));
    g.feed(move(0, 80, 20));
    auto a = g.feed(up(0, 80, 70));
    REQUIRE(kinds(a, { K::ScrollEnd }));
    CHECK_EQ(a[0].vy, 0.0f);
    CHECK_FALSE(a[0].cancelled);
  }
  {  // the finger rested while the panel kept sending the same position
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    for (int i = 1; i <= 10; ++i) g.feed(move(0, (float)(i * 50), (uint64_t)i * 10));
    for (int t = 110; t <= 160; t += 10) g.feed(move(0, 500, (uint64_t)t));
    auto a = g.feed(up(0, 500, 165));
    REQUIRE(kinds(a, { K::ScrollEnd }));
    CHECK_EQ(a[0].vy, 0.0f);
  }
  {  // ... with sub-pixel panel noise on the resting finger
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    for (int i = 1; i <= 10; ++i) g.feed(move(0, (float)(i * 50), (uint64_t)i * 10));
    for (int t = 110; t <= 160; t += 10)
      g.feed(move(0.4f * (float)((t / 10) % 2), 500.5f, (uint64_t)t));
    auto a = g.feed(up(0.3f, 500, 165));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    CHECK_EQ(a[1].vx, 0.0f);
    CHECK_EQ(a[1].vy, 0.0f);
  }
  {  // a release in the same millisecond as the last move still finds a span
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(move(30, 0, 10));
    auto a = g.feed(up(30, 0, 10));
    REQUIRE(kinds(a, { K::ScrollEnd }));
    CHECK(a[0].vx > 1000.0f);
    CHECK(a[0].vx < 5000.0f);
  }
  {  // a long fast pan overflows the ring; the estimate stays the recent motion
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    for (int i = 1; i <= 80; ++i) g.feed(move(0, (float)(i * 5), (uint64_t)i * 5));
    auto a = g.feed(up(0, 405, 405));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    CHECK(a[1].vy > 500.0f);    // 1000 px/s, give or take the estimator
    CHECK(a[1].vy < 2000.0f);
  }
}

TEST_CASE("touch: velocity_stop_ms boundary - rest of exactly the stop span still flings")
{
  // Fast downward pan, last motion at t = 100 (y = 500).
  auto pan = [](TouchGesture& g, bool resting_samples, uint64_t up_t) {
    g.feed(down(0, 0, 0), deferred());
    for (int i = 1; i <= 10; ++i) g.feed(move(0, (float)(i * 50), (uint64_t)i * 10));
    if (resting_samples)
      for (uint64_t t = 110; t < up_t; t += 10) g.feed(move(0, 500, t));
    return g.feed(up(0, 500, up_t));
  };
  for (int resting = 0; resting < 2; ++resting) {
    {  // 40 ms without motion: not yet "stopped"
      TouchGesture g;
      auto a = pan(g, resting != 0, 140);
      REQUIRE(a.count >= 1);
      CHECK(a[a.count - 1].kind == K::ScrollEnd);
      CHECK(a[a.count - 1].vy > 0.0f);
    }
    {  // 41 ms: stopped
      TouchGesture g;
      auto a = pan(g, resting != 0, 141);
      REQUIRE(a.count >= 1);
      CHECK(a[a.count - 1].kind == K::ScrollEnd);
      CHECK_EQ(a[a.count - 1].vy, 0.0f);
    }
  }
}

TEST_CASE("touch: velocity_window_ms boundary - a sample exactly at the window edge counts")
{
  // DOWN at 0 (y 0), then a slow stretch and a fast last stretch; the release
  // at 100 + d. A sample exactly window_ms old is the oldest one used.
  {
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(move(0, 20, 10));       // ScrollBegin
    g.feed(move(0, 20, 30));       // exactly 100 ms before the release
    g.feed(move(0, 120, 120));
    auto a = g.feed(up(0, 130, 130));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    CHECK(a[1].vy == neui_test::Approx(1100.0));   // (130 - 20) / 0.1 s
  }
  {
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(move(0, 20, 10));
    g.feed(move(0, 20, 29));       // 101 ms before: outside
    g.feed(move(0, 120, 120));
    auto a = g.feed(up(0, 130, 130));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    CHECK(a[1].vy == neui_test::Approx(1000.0));   // (130 - 120) / 0.01 s
  }
}

TEST_CASE("touch: release velocity - lift-off shift, slow scrolls, ring depth")
{
  {  // a fingertip's contact centre shifts 2-3 px as it lifts after a rest:
     // still no fling (the rest circle is anchored on the last sample)
    for (float shift : { 2.0f, 3.0f }) {
      TouchGesture g;
      g.feed(down(0, 0, 0), deferred());
      for (int i = 1; i <= 10; ++i) g.feed(move(0, (float)(i * 50), (uint64_t)i * 10));
      for (int t = 110; t <= 160; t += 10) g.feed(move(0, 500, (uint64_t)t));
      auto a = g.feed(up(0, 500 + shift, 165));
      REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
      CHECK_EQ(a[1].vy, 0.0f);
    }
  }
  {  // a slow, real scroll (60 px/s at 60 Hz: 1 px per frame) keeps its
     // velocity - and a rest circle as wide as 6 px would call it a rest
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    REQUIRE(kinds(g.feed(move(0, 10, 10)), { K::ScrollBegin }));
    uint64_t t = 10;
    float y = 10;
    for (int i = 1; i <= 30; ++i) {
      y += 1.0f;
      t = 10 + (uint64_t)(i * 1000 + 30) / 60;
      g.feed(move(0, y, t));
    }
    auto a = g.feed(up(0, y + 1.0f, t + 17));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    CHECK(a[1].vy > 40.0f);
    CHECK(a[1].vy < 80.0f);
  }
  {  // the ring holds a whole 100 ms window at a 250 Hz panel: 2000 px/s
     // until 90 ms before the release, 500 px/s after - the window's average
     // (20 px + 45 px over 100 ms) is 650 px/s; a shallower ring would see
     // only the slow tail and report 500
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    REQUIRE(kinds(g.feed(move(0, 20, 4)), { K::ScrollBegin }));
    auto pos = [](uint64_t t) {
      const float fast = 20.0f + (float)(t - 4) * 2.0f;
      return t <= 310 ? fast : 20.0f + 306.0f * 2.0f + (float)(t - 310) * 0.5f;
    };
    for (uint64_t t = 8; t < 400; t += 4) g.feed(move(0, pos(t), t));
    auto a = g.feed(up(0, pos(400), 400));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    CHECK(a[1].vy == neui_test::Approx(650.0));
  }
  {  // no sample for 60 ms before a release that moved again: the stop rule
     // alone (the release is 10 px from the last sample)
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(move(0, 40, 10));
    g.feed(move(0, 80, 20));
    auto a = g.feed(up(0, 90, 80));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    CHECK_EQ(a[1].vy, 0.0f);
  }
}

TEST_CASE("touch: reset forgets the gesture and keeps the config")
{
  TouchGestureConfig cfg;
  cfg.slop_px = 20.0f;
  TouchGesture g(cfg);
  g.feed(down(0, 0, 0), immediate());
  g.reset();
  CHECK_FALSE(g.active());
  CHECK(g.accepts_down());
  CHECK_EQ(g.config().slop_px, 20.0f);
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
  CHECK(kinds(g.feed(up(0, 0, 10)), {}));
  // Mid-pan it emits nothing either: ending the scroll is the platform's job.
  g.feed(down(0, 0, 100), deferred());
  REQUIRE(kinds(g.feed(move(0, 50, 110)), { K::ScrollBegin }));
  g.reset();
  CHECK(kinds(g.feed(move(0, 60, 120)), {}));
  CHECK(kinds(g.feed(up(0, 60, 130)), {}));
}
