// Tier-1 coverage for the touch -> mouse gesture classifier
// (hosts/shared/touch_gesture.h). Only a touch device can produce its input,
// so every transition is pinned here instead: tap, immediate press and drag,
// pan, long press, double tap, cancel, extra pointers, deadlines, and the
// scroll sign + release velocity the shared kinetics are fed with.

#include "neui_test.h"

#include "touch_gesture.h"

using namespace neui_detail;
using K = TouchActionKind;

namespace {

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

TouchTargetTraits immediate()
{
  TouchTargetTraits tr;
  tr.immediate_down = true;
  return tr;
}
TouchTargetTraits deferred(bool can_pan = true)
{
  TouchTargetTraits tr;
  tr.can_pan = can_pan;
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
  CHECK(kinds(g.tick(5000), {}));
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
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    CHECK(kinds(g.feed(up(0, 30, 20)), {}));
    CHECK(g.accepts_down());
    g.feed(down(0, 30, 100), deferred());   // and not the first of two taps
    CHECK(kinds(g.feed(up(0, 30, 120)), { K::MouseDown, K::MouseUp, K::Click }));
  }
  {  // over nothing scrollable: the candidate tap of iOS's inert pan
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred(false));
    CHECK(kinds(g.feed(up(0, 30, 20)), { K::MouseDown, K::MouseUp, K::Click }));
  }
}

TEST_CASE("touch: a deferred touch over nothing scrollable stays a candidate tap")
{
  // iOS: the pan stays inert there, and the lift still taps (the platform
  // checks it lands on the same widget). No long press once it has moved.
  TouchGesture g;
  g.feed(down(10, 10, 0), deferred(/*can_pan*/ false));
  CHECK(kinds(g.feed(move(40, 10, 20)), {}));
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
  CHECK(kinds(g.tick(2000), {}));
  auto a = g.feed(up(40, 12, 2100));
  REQUIRE(kinds(a, { K::MouseDown, K::MouseUp, K::Click }));
  CHECK_EQ(a[0].x, 40.0f);
  // ... but such a drag is not the first half of a double tap.
  g.feed(down(40, 12, 2200), deferred());
  CHECK(kinds(g.feed(up(40, 12, 2250)), { K::MouseDown, K::MouseUp, K::Click }));
}

TEST_CASE("touch: long press on a deferred target fires from tick and swallows the rest")
{
  TouchGesture g;
  g.feed(down(20, 30, 1000), deferred());
  CHECK_EQ(g.next_deadline_ms(), 1500u);
  CHECK(kinds(g.tick(1499), {}));
  auto a = g.tick(1500);
  REQUIRE(kinds(a, { K::RButtonDown, K::RButtonUp }));
  CHECK_EQ(a[0].x, 20.0f);
  CHECK_EQ(a[0].y, 30.0f);
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
  CHECK(kinds(g.tick(1600), {}));                    // fires once
  CHECK(kinds(g.feed(move(22, 31, 1600)), {}));
  CHECK(kinds(g.feed(up(22, 31, 1700)), {}));        // the release is no click
  CHECK(g.accepts_down());
}

TEST_CASE("touch: long press on an immediate target ends the left press first")
{
  TouchGesture g;
  g.feed(down(20, 30, 0), immediate());
  CHECK(kinds(g.feed(move(23, 30, 100)), { K::MouseMove }));   // inside the slop
  auto a = g.tick(500);
  REQUIRE(kinds(a, { K::MouseUp, K::RButtonDown, K::RButtonUp }));
  CHECK_EQ(a[1].x, 20.0f);   // at the DOWN point
  CHECK(kinds(g.feed(up(23, 30, 900)), {}));
}

TEST_CASE("touch: movement past the slop before the deadline cancels the long press")
{
  TouchGesture g;
  g.feed(down(0, 0, 0), immediate());
  CHECK_EQ(g.next_deadline_ms(), 500u);
  g.feed(move(0, 9, 100));
  CHECK_EQ(g.next_deadline_ms(), k_touch_no_deadline);
  g.feed(move(0, 0, 200));                 // coming back does not re-arm it
  CHECK(kinds(g.tick(10000), {}));
  CHECK(kinds(g.feed(up(0, 0, 10001)), { K::MouseUp, K::Click }));

  TouchGesture d;
  d.feed(down(0, 0, 0), deferred());
  REQUIRE(kinds(d.feed(move(9, 0, 100)), { K::ScrollBegin }));
  CHECK(kinds(d.tick(600), {}));
}

TEST_CASE("touch: long press then drag is swallowed whole")
{
  TouchGesture g;
  g.feed(down(5, 5, 0), deferred());
  REQUIRE(kinds(g.tick(500), { K::RButtonDown, K::RButtonUp }));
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
  // Time going far forward: no wrap, nothing more.
  CHECK(kinds(g.tick(UINT64_MAX - 1), {}));
  CHECK(kinds(g.feed(up(1, 1, UINT64_MAX - 1)), {}));
}

TEST_CASE("touch: double tap on a deferred target - DOWN UP CLICK, then DBLCLICK UP")
{
  TouchGesture g;
  g.feed(down(10, 10, 0), deferred());
  CHECK(kinds(g.feed(up(10, 10, 60)), { K::MouseDown, K::MouseUp, K::Click }));
  g.feed(down(14, 12, 300), deferred());   // 300 ms DOWN-to-DOWN, 4.5 px apart
  auto a = g.feed(up(14, 12, 360));
  REQUIRE(kinds(a, { K::DblClick, K::MouseUp }));   // no CLICK after a DBLCLICK
  CHECK_EQ(a[0].x, 14.0f);
  // A third tap starts a fresh single tap.
  g.feed(down(14, 12, 450), deferred());
  CHECK(kinds(g.feed(up(14, 12, 480)), { K::MouseDown, K::MouseUp, K::Click }));
  // ... which a fourth one then doubles.
  g.feed(down(14, 12, 600), deferred());
  CHECK(kinds(g.feed(up(14, 12, 620)), { K::DblClick, K::MouseUp }));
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
  CHECK(kinds(g.feed(up(10, 40, 260)), { K::MouseUp }));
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
    CHECK(kinds(g.feed(up(0, 0, 1450)), { K::DblClick, K::MouseUp }));
  }
  {  // out of the window
    TouchGesture g;
    g.feed(down(0, 0, 1000), deferred());
    g.feed(up(0, 0, 1050));
    g.feed(down(0, 0, 1401), deferred());
    CHECK(kinds(g.feed(up(0, 0, 1450)), { K::MouseDown, K::MouseUp, K::Click }));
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
    CHECK(kinds(g.tick(600), { K::RButtonDown, K::RButtonUp }));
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
    CHECK(kinds(g.tick(1000), {}));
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
    g.tick(500);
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
  CHECK(kinds(g.tick(2000), {}));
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
  CHECK(kinds(off.tick(100000), {}));

  cfg.long_press_ms = 400;  // Android 12's timeout
  TouchGesture a12(cfg);
  a12.feed(down(0, 0, 0), deferred());
  CHECK_EQ(a12.next_deadline_ms(), 400u);
  CHECK(kinds(a12.tick(400), { K::RButtonDown, K::RButtonUp }));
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
  // Content follows the finger: a finger moving DOWN gives positive dy, which
  // the kinetics subtract from the position (revealing the content above),
  // exactly as iOS feeds its pan increment.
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
  // 90 px over 40 ms (the DOWN sample is inside the 100 ms window).
  CHECK(a[1].vy == neui_test::Approx(-2250.0));
  CHECK_EQ(a[1].vx, 0.0f);
}

TEST_CASE("touch: velocity uses only the last window and is zero after a rest")
{
  {  // only the samples within 100 ms of the release count
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(move(0, 50, 100));
    g.feed(move(0, 100, 200));    // >= 100 ms before the release: outside
    g.feed(move(100, 100, 280));
    g.feed(move(150, 100, 300));
    auto a = g.feed(up(160, 100, 310));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    // Oldest sample in [210, 310] is (100,100) at 280: 60 px / 30 ms.
    CHECK(a[1].vx == neui_test::Approx(2000.0));
    CHECK(a[1].vy == neui_test::Approx(0.0));
  }
  {  // the finger rested 50 ms before lifting: no fling
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(move(0, 40, 10));
    g.feed(move(0, 80, 20));
    auto a = g.feed(up(0, 80, 70));
    REQUIRE(kinds(a, { K::ScrollEnd }));
    CHECK_EQ(a[0].vy, 0.0f);
    CHECK_FALSE(a[0].cancelled);
  }
  {  // a release in the same millisecond as the last move still finds a span
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    g.feed(move(30, 0, 10));
    auto a = g.feed(up(30, 0, 10));
    REQUIRE(kinds(a, { K::ScrollEnd }));
    CHECK(a[0].vx == neui_test::Approx(3000.0));   // 30 px / 10 ms from the DOWN
  }
  {  // a long fast pan fills the ring; the estimate stays the recent motion
    TouchGesture g;
    g.feed(down(0, 0, 0), deferred());
    for (int i = 1; i <= 40; ++i) g.feed(move(0, (float)(i * 5), (uint64_t)i * 5));
    auto a = g.feed(up(0, 205, 205));
    REQUIRE(kinds(a, { K::ScrollDelta, K::ScrollEnd }));
    CHECK(a[1].vy == neui_test::Approx(1000.0));   // 5 px per 5 ms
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
}
