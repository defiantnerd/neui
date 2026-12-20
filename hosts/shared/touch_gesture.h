#pragma once

#include <cmath>     // std::isfinite
#include <cstdint>

// Touch -> mouse gesture classifier for touch platforms (Android first).
//
// neui's event model is mouse-shaped (MOUSE_MOVE / BUTTON_DOWN / UP / CLICK /
// DBLCLICK / RBUTTON_DOWN / UP / WHEEL), so a touch platform has to decide what
// a finger contact MEANS before it can tell any widget about it: a tap, a drag
// of a control, a swipe that scrolls, a long press that asks for the context
// menu. iOS makes that decision inside platform_ios.mm, interleaved with UIKit;
// the web host has a smaller version in platform_web.cpp. This header is the
// decision alone, as a pure state machine: touch samples and the time in,
// a short list of mouse / scroll actions out. It never calls into neui, never
// reads a clock and never allocates, so every transition is Tier-1 tested on
// every platform (tests/test_touch_gesture.cpp) - only a touch device can
// produce the input, and that is the last place to find out a rule is wrong.
//
// WHAT THE PLATFORM LAYER SUPPLIES
//   - Every touch sample of the stream, in order: phase (down / move / up /
//     cancel), position in frame-local logical px, time in ms (any monotonic
//     base), pointer id, tool, and `new_stream` on the DOWN that starts a
//     stream (Android: the primary ACTION_DOWN - no other pointer is down).
//     A sample with a non-finite coordinate is dropped (an UP keeps its
//     place: it ends the gesture at the last finite point).
//   - With a DOWN for which wants_traits(sample) is true - and exactly then -
//     the traits of the widget under the point (TouchTargetTraits): immediate
//     or deferred, pannable, and the widget's id as `target` (0 = unknown).
//     That is a DOWN while accepts_down(), and also every `new_stream` DOWN,
//     which starts a gesture even while a stale one is still tracked. The
//     classifier does not hit-test: which widgets want an immediate DOWN is
//     the host's knowledge (iOS: isImmediateDownWidget:).
//   - tick(now, oldest_pending) whenever now >= next_deadline_ms(), so a long
//     press fires with no movement at all. TIME BASE: `now` must be on the
//     samples' own time base (Android: SystemClock.uptimeMillis, the base of
//     MotionEvent.getEventTime), and every sample already queued must be fed
//     BEFORE tick - a stalled loop that ticks with wall time ahead of an 80 ms
//     tap still in its queue would otherwise turn the tap into a long press.
//     As a second line of defence `oldest_pending` is the time of the oldest
//     sample still queued, of ANY phase - a queued Cancel included
//     (k_touch_no_pending_input when the queue is empty) - and tick never
//     fires a deadline later than it: those samples happened first, and
//     feed() decides them in order. (feed() runs any deadline that passed
//     before its sample's time first, so a late tick never reorders events;
//     a Cancel and a `new_stream` DOWN skip that, see rules 1 and 7.)
//
// WHAT IT GETS BACK: TouchActions, at most k_touch_max_actions per call, to be
// performed in order. Mouse actions and ScrollBegin carry the point to deliver
// at (x, y); ScrollDelta / ScrollEnd carry (dx, dy) / (vx, vy) instead and
// leave (x, y) at 0. Every action carries the gesture's DOWN point (ox, oy)
// and its `target`. The platform:
//   - hit-tests (x, y), routes moves to the pressed widget, and does the
//     set_focus / set_pressed bookkeeping on MouseDown AND DblClick alike (a
//     DBLCLICK press sets the pressed widget, as win32 WM_LBUTTONDBLCLK does);
//   - applies the desktop "CLICK only when the release lands on the pressed
//     widget" check, exactly as its desktop siblings do in their button-up
//     handlers;
//   - for a DEFERRED tap (MouseDown / DblClick, MouseUp, Click all in one call
//     at the release point) first compares the widget under the DOWN point -
//     the `target` it latched, or a hit-test at (ox, oy) - with the widget
//     under (x, y), and performs none of the three when they differ: iOS drops
//     such a tap (touchesEnded: `tapw == hit` against _pending_widget), and a
//     finger that went down on one row and lifted on its neighbour selected
//     nothing there. When it drops a tap it calls tap_rejected(), so that tap
//     does not become the first half of a double tap either.
//
// THE RULES (source in brackets)
//   1. Single pointer [owner decision, iOS _active_touch, web lp.id]. The first
//      pointer down owns the gesture; every other pointer is ignored until all
//      of them are up, so a gesture can never start from the second finger of a
//      pinch. Pointer ids stay in the API so multi-touch can be added later
//      without changing a signature. A second pointer going down disarms a
//      pending long press [web: any other pointer's move stops lp] - two
//      fingers are not a right click - and abandons a pending deferred tap, so
//      a two-finger touch does not click when the owner lifts (the owner may
//      still pan; an immediate press already down simply continues). Either
//      way a gesture a second pointer joined is never the first tap of a
//      double tap (rule 6). A DOWN marked `new_stream` forgets every ignored
//      pointer (one lost UP must not block touch until reset) and, if the
//      owner's UP was lost too, ends the old gesture first exactly as a Cancel
//      does (rule 7) - including not running its expired long press first.
//   2. Immediate-DOWN targets [iOS isImmediateDownWidget: - SLIDER, KNOB,
//      CUSTOMDRAW, INPUTBOX, MULTILINE]: DOWN at touch-down, MOVE for every move
//      (no slop: a knob must follow the first pixel), UP + CLICK at release.
//      They own their drag, so they never become a scroll [iOS _pan_suppressed].
//   3. Deferred targets [iOS "delays content touches", PHASE-2 fix #4 - GRID /
//      LISTBOX / TREEVIEW / COMBOBOX select on DOWN, so an eager DOWN made every
//      swipe select the row under the finger]: nothing at touch-down. A release
//      that never left the slop circle is a tap: DOWN, UP, CLICK, all at the
//      release point [iOS synthesizeTapAt:p with p = the lift point], subject
//      to the platform's same-widget check above. A release that is itself the
//      first sample past the slop (no MOVE came between) emits nothing on a
//      pannable target - a swipe too short to have scrolled - and is the
//      candidate tap of rule 4 on a non-pannable one.
//   4. Pan [iOS handleScrollPan:]: a deferred touch that leaves the slop circle
//      over something scrollable (traits.can_pan) is a scroll for the rest of
//      the gesture, even if it comes back inside the circle; the tap is
//      abandoned. SCROLL_BEGIN carries the DOWN point (latch the scroll target
//      there), then SCROLL_DELTA per move, SCROLL_END with the release velocity.
//      The slop distance itself is not scrolled [iOS: _pan_last is taken at
//      .began, so the first delta counts from where the pan was recognised].
//      A deferred touch over nothing scrollable (can_pan false) that leaves the
//      slop circle stays a candidate tap: iOS's pan stays inert there
//      (_pan_kind None) and the lift still taps if it lands on the same widget,
//      which the platform checks. With target == 0 the platform has said it
//      cannot name widgets, so nobody can check: such a drifted tap is not
//      emitted at all (a release inside the slop still taps - the DOWN and the
//      release are then at most slop_px apart, one fingertip).
//   5. Long press [web host, docs/host-web.md: 500 ms within 8 px, primary
//      touch only]: held still, the touch becomes the right click. "Still" is
//      the slop circle on a deferred target, but only long_press_jitter_px on
//      an immediate one: a knob follows the first pixel, so a slow deliberate
//      drag that never covers 8 px in 500 ms must not be cut short by a reset
//      menu, while a finger resting on the knob still gets it. Once a press has
//      moved past its allowance the long press is off for the whole gesture,
//      even if the finger comes back. On an immediate target the left press
//      ends first (UP, no CLICK - a knob grab ends its gesture), then
//      RBUTTON_DOWN + RBUTTON_UP at the DOWN point, so a knob's "Reset to
//      default" popup opens while the finger is still down. The rest of the
//      gesture is swallowed (moves and the release), and the release is no
//      click. On a deferred target the RBUTTON pair comes with no left DOWN.
//   6. Double tap [desktop xpl hosts: platform_linux.cpp / platform_web.cpp /
//      platform_macos.mm clickCount == 2]: a second tap whose DOWN comes within
//      double_tap_ms of the first tap's DOWN, within double_tap_px of it, and
//      on the SAME target (traits.target equal; two unknown targets, 0 and 0,
//      compare equal, which leaves the distance rule alone) replaces its DOWN
//      with DBLCLICK, and its release sends UP then CLICK. The full stream for
//      two taps on one widget is therefore DOWN, UP, CLICK, DBLCLICK, UP, CLICK
//      - the win32 xpl stream (docs/widget-internals.md, "DBLCLK->CLICK
//      parity"): a BUTTON tapped quickly clicks every time, and the widgets
//      that handle DBLCLICK (CHECKBOX, TREEVIEW, MULTILINE, GRID, KNOB reset)
//      ignore the trailing CLICK. Taps on neighbouring rows, or on a button and
//      then a nearby knob, are two single taps. A third tap starts a fresh
//      single tap [desktop: last_click reset after a DBLCLICK], so four rapid
//      taps are DOWN-UP-CLICK, DBLCLICK-UP-CLICK, DOWN-UP-CLICK,
//      DBLCLICK-UP-CLICK. On an immediate target the DBLCLICK goes out at
//      touch-down and later moves are MOVEs; on a deferred target it goes out
//      at the release, and only if the second touch is a tap that stayed in
//      the slop (a pan, a long press or a drift wins over it; a drifted second
//      tap is a plain DOWN, UP, CLICK). The first tap must have stayed in the
//      slop, been a single-pointer touch, and not been dropped by the platform
//      (tap_rejected). double_tap_ms == 0 turns double taps off.
//   7. Cancel [iOS touchesCancelled:]: the press ends without UP or CLICK
//      (CANCEL_PRESS - the platform clears the pressed widget), a pan ends
//      without a fling (SCROLL_END with zero velocity and `cancelled` set -
//      iOS: "an interrupted pan must not synthesize release momentum"), a
//      pending tap is dropped. Cancel ends the whole stream whatever its pointer
//      id, as Android's ACTION_CANCEL does. feed(Cancel) never first runs an
//      expired long press: a system-cancelled touch must not open a menu. A
//      long press whose deadline passed BEFORE a queued Cancel's time did
//      happen first and still fires - from tick (which may run up to the
//      oldest queued sample's time, the Cancel's included) or from an earlier
//      sample's feed - exactly as it would have on a loop that never stalled.
//   8. No hover: a touch never produces MOUSE_ENTER / LEAVE, and no MOVE without
//      a pressed button [iOS: "no hover on touch" divergence].
//
// reset() forgets everything mid-gesture and emits NOTHING: the platform must
// end its own scroll and clear its pressed widget itself.
//
// DEVIATIONS FROM THE HOSTS IT IS MODELLED ON
//   - iOS synthesises neither a long press nor a double tap at all: a touch
//     there can never right-click or double-click. Both come from the web host
//     (long press) and the desktop hosts (double click), because a knob's reset
//     menu and a GRID's row activation must be reachable on a phone.
//   - The double tap follows win32's trailing CLICK, not the macOS / Linux /
//     web xpl hosts (whose DBLCLICK press sets no pressed widget, so its UP
//     finds no CLICK): on a touch screen a swallowed second tap on a button is
//     a visible failure, there is no mouse to make up for it.
//   - The double tap uses a touch-sized distance (32 px), not the desktop's
//     4 px: a fingertip does not come down on the same pixel twice. The target
//     identity check is what keeps that radius from merging two widgets.
//   - A long press is not armed on the DBLCLICK press of an immediate target
//     (the web host would fire it): a double-tap-and-hold on a knob would
//     otherwise reset it AND open its reset menu.
//   - The web host disarms a long press after 8 px on every target; here an
//     immediate target uses the smaller long_press_jitter_px (rule 5).
//   - Distances are Euclidean (Android ViewConfiguration compares squared
//     distance with the squared slop); the web host's long-press check and the
//     desktop double-click check are per-axis boxes. The difference is at most
//     the corners of the box.
//
// SCROLL SIGN AND VELOCITY. SCROLL_DELTA is the incremental FINGER motion in
// logical px (positive = the finger moved right / down). That is exactly what
// the shared kinetics take as ScrollWheelInput::delta_px for a precise input:
// neui subtracts delta_px from the scroll position, so a finger moving down
// reveals the content above - the content follows the finger, as on iOS
// (handleScrollPan: passes the raw pan increment straight through); the test
// suite pins this against scroll_kinetics.h itself. Feed it with
// is_flipped = 0: nothing was inverted by an OS setting, and the physical
// direction is the delta's own. SCROLL_END carries the finger's release
// velocity in px/s with the same sign, what iOS gets from velocityInView: and
// turns into its momentum glide (velocity * dt per frame, decayed by 0.95,
// until 6 px/s). It is estimated from a ring of recent samples: the motion over
// the last velocity_window_ms before the release, and zero when the finger had
// stopped for more than velocity_stop_ms before lifting [Android
// VelocityTracker: a 100 ms horizon, and a pointer assumed stopped after 40 ms
// without motion]. "Stopped" is either no sample for that long, or samples
// that stayed within k_touch_rest_px of the newest sample before the release
// for that long - many panels keep reporting a resting finger at the same
// position, and that must not fling. The circle is anchored on that last
// sample, not on the release point, because a lifting fingertip's contact
// centre shifts by a few px and the release would otherwise read as motion.
// The flip side: a constant-speed release slower than about k_touch_rest_px
// per velocity_stop_ms (1 px / 40 ms, roughly 25 px/s) reports 0, which is
// below anything that would glide visibly anyway.

namespace neui_detail
{
  enum class TouchPhase : uint8_t { Down, Move, Up, Cancel };

  // Mouse is not a tool here: a mouse is a mouse, and goes the desktop path.
  // The stylus follows the finger's rules in v1 (Android's own GestureDetector
  // makes no difference either); the tool is carried so it can diverge later
  // (barrel button, hover) without changing the sample.
  enum class TouchTool : uint8_t { Finger, Stylus };

  struct TouchSample
  {
    TouchPhase phase      = TouchPhase::Down;
    int32_t    pointer_id = 0;
    float      x          = 0.0f;   // frame-local logical px
    float      y          = 0.0f;
    uint64_t   time_ms    = 0;      // any monotonic base (the one tick() uses)
    TouchTool  tool       = TouchTool::Finger;
    // On a DOWN: the first pointer of a new stream, i.e. no other pointer is
    // down (Android: set it on ACTION_DOWN, never on ACTION_POINTER_DOWN).
    // Clears the ignored-pointer list, so a lost UP cannot block touch input.
    bool       new_stream = false;
  };

  // What the widget under a gesture's DOWN wants. The platform layer fills it
  // from its own hit-test; the classifier only reads it at that DOWN.
  struct TouchTargetTraits
  {
    // A control that owns its drag / caret (iOS isImmediateDownWidget:): DOWN
    // at once, never a scroll.
    bool immediate_down = false;
    // Something under the point scrolls (iOS pickScrollTargetAt: latches a
    // target), so a deferred touch past the slop becomes a pan. Ignored for an
    // immediate target.
    bool can_pan = true;
    // Opaque identity of the hit widget (its widget id); 0 = unknown. Compared
    // for the double tap (rule 6) and echoed on every action of the gesture.
    uint32_t target = 0;
  };

  struct TouchGestureConfig
  {
    // Movement (logical px, 1 px = 1 dp on Android) that turns a touch from a
    // tap into a drag. 8: Android ViewConfiguration's TOUCH_SLOP (8 dp) and the
    // web host's long-press tolerance.
    float    slop_px              = 8.0f;
    // A touch held this long without moving is a long press. 500: the web
    // host, and Android's DEFAULT_LONG_PRESS_TIMEOUT before Android 12 (400
    // since); a platform layer may pass ViewConfiguration's value. 0 disables.
    uint32_t long_press_ms        = 500;
    // How far a press on an IMMEDIATE target may wander before its long press
    // is off (deferred targets use slop_px). 3: well above a resting
    // fingertip's tremor and panel noise (about 1 dp), well below the 8 px a
    // slow knob drag (1 px every 80 ms) covers only after 640 ms - the knob
    // shows every pixel of it, so anything past the tremor is intent.
    float    long_press_jitter_px = 3.0f;
    // DOWN-to-DOWN window for a double tap. 400: neui's desktop synthesis
    // (platform_linux.cpp / platform_web.cpp), so a double tap and a double
    // click take the same time. 0 disables double taps.
    uint32_t double_tap_ms        = 400;
    // How far apart the two DOWNs may be. 32: less than one minimum touch
    // target (44 pt iOS HIG, 48 dp Android), but far more than the desktop's
    // 4 px. The two taps must also hit the same target (rule 6).
    float    double_tap_px        = 32.0f;
    // Release-velocity estimate: motion over this window before the release,
    // zero if the finger rested longer than velocity_stop_ms before lifting
    // [Android VelocityTracker horizon 100 ms, ASSUME_POINTER_STOPPED_TIME
    // 40 ms].
    uint32_t velocity_window_ms   = 100;
    uint32_t velocity_stop_ms     = 40;
  };

  // A finger whose samples stay this close (logical px) to the release point
  // is resting, not moving (velocity_stop_ms): panel noise on a still finger.
  inline constexpr float k_touch_rest_px = 1.0f;

  enum class TouchActionKind : uint8_t
  {
    MouseDown,      // MOUSE_BUTTON_DOWN, left button held (set focus + pressed)
    MouseMove,      // MOUSE_MOVE with the left button held (route to pressed)
    MouseUp,        // MOUSE_BUTTON_UP
    Click,          // MOUSE_BUTTON_CLICK (only if the release hits the pressed widget)
    DblClick,       // MOUSE_BUTTON_DBLCLICK, in place of a DOWN (set focus + pressed)
    RButtonDown,    // MOUSE_RBUTTON_DOWN
    RButtonUp,      // MOUSE_RBUTTON_UP (the widget may be gone after the DOWN's popup)
    CancelPress,    // end the left press with no UP / CLICK (clear pressed)
    ScrollBegin,    // latch the scroll target under (x, y) = the DOWN point
    ScrollDelta,    // (dx, dy) finger motion, logical px
    ScrollEnd,      // (vx, vy) release velocity, px/s; `cancelled` = no fling
  };

  struct TouchAction
  {
    TouchActionKind kind = TouchActionKind::MouseMove;
    float    x  = 0.0f, y  = 0.0f;   // mouse actions + ScrollBegin
    float    dx = 0.0f, dy = 0.0f;   // ScrollDelta
    float    vx = 0.0f, vy = 0.0f;   // ScrollEnd
    bool     cancelled = false;      // ScrollEnd
    // Every action: the gesture's DOWN point and traits.target, so a deferred
    // tap can be checked against where it started (see WHAT IT GETS BACK).
    float    ox = 0.0f, oy = 0.0f;
    uint32_t target = 0;
  };

  // The most one call produces is three: a late long press on an immediate
  // target (UP, RBUTTON_DOWN, RBUTTON_UP), or a deferred tap (DOWN or
  // DBLCLICK, UP, CLICK). A `new_stream` DOWN gives at most two (the stale
  // gesture's CANCEL_PRESS or cancelled SCROLL_END, then its own DOWN). Kept
  // with headroom so a future rule does not have to resize it.
  inline constexpr uint32_t k_touch_max_actions = 6;

  struct TouchActions
  {
    TouchAction items[k_touch_max_actions];
    uint32_t    count = 0;

    const TouchAction& operator[](uint32_t i) const { return items[i]; }
    void push(const TouchAction& a)
    {
      if (count < k_touch_max_actions) items[count++] = a;
    }
  };

  inline constexpr uint64_t k_touch_no_deadline      = UINT64_MAX;
  // tick()'s `oldest_pending` when no sample is waiting to be fed.
  inline constexpr uint64_t k_touch_no_pending_input = UINT64_MAX;

  class TouchGesture
  {
  public:
    TouchGesture() = default;
    explicit TouchGesture(const TouchGestureConfig& cfg) : cfg_(cfg) {}

    const TouchGestureConfig& config() const { return cfg_; }

    // True when a plain DOWN would start a new gesture (nothing tracked).
    bool accepts_down() const
    {
      return state_ == State::Idle && others_ == 0 && others_overflow_ == 0;
    }
    // True when feed(s) will start a gesture and read its traits: a DOWN
    // while accepts_down(), or any `new_stream` DOWN (which ends whatever is
    // stale first). The platform hit-tests for traits exactly when this is
    // true, and may pass default traits otherwise.
    bool wants_traits(const TouchSample& s) const
    {
      return s.phase == TouchPhase::Down && (s.new_stream || accepts_down());
    }

    // The platform dropped the deferred tap it was just given (the release
    // landed on another widget than the DOWN): that tap is not the first half
    // of a double tap. A no-op when no tap is remembered.
    void tap_rejected() { forget_tap(); }
    // A gesture is in progress (the owning pointer is down).
    bool active() const { return state_ != State::Idle; }
    int32_t   owner_pointer() const { return owner_; }
    TouchTool owner_tool() const { return tool_; }

    // When tick() must next run; k_touch_no_deadline when nothing is timed.
    // Never k_touch_no_deadline while a long press is armed (saturates below).
    uint64_t next_deadline_ms() const
    {
      return lp_armed_ ? lp_deadline_ : k_touch_no_deadline;
    }

    // Time-driven transitions (the long press). Feed every queued sample
    // first; `now_ms` on the samples' time base; `oldest_pending_ms` = the
    // time of the oldest sample still queued, or k_touch_no_pending_input.
    // No deadline later than oldest_pending_ms fires here.
    TouchActions tick(uint64_t now_ms, uint64_t oldest_pending_ms)
    {
      TouchActions out;
      expire(now_ms < oldest_pending_ms ? now_ms : oldest_pending_ms, out);
      return out;
    }

    // One sample of the stream. `traits` is read only by a DOWN that starts a
    // gesture.
    TouchActions feed(const TouchSample& in, TouchTargetTraits traits = {})
    {
      TouchActions out;
      TouchSample s = in;
      if (!std::isfinite(s.x) || !std::isfinite(s.y)) {
        if (s.phase == TouchPhase::Down || s.phase == TouchPhase::Move)
          return out;                 // dropped
        s.x = last_x_;                // an UP / Cancel still ends the gesture
        s.y = last_y_;
      }
      // A Cancel, and a `new_stream` DOWN that ends a stale gesture as a
      // Cancel does, never first run an expired long press (rules 1, 7).
      const bool ends_stream = s.phase == TouchPhase::Cancel ||
                               (s.phase == TouchPhase::Down && s.new_stream);
      if (!ends_stream) expire(s.time_ms, out);
      switch (s.phase) {
        case TouchPhase::Down:   on_down(s, traits, out); break;
        case TouchPhase::Move:   on_move(s, out);         break;
        case TouchPhase::Up:     on_up(s, out);           break;
        case TouchPhase::Cancel: on_cancel(out);          break;
      }
      return out;
    }

    // Forget everything, emitting nothing (the frame went away). Mid-gesture
    // the platform must end its own scroll and clear its pressed widget.
    void reset()
    {
      const TouchGestureConfig cfg = cfg_;
      *this = TouchGesture(cfg);
    }

  private:
    enum class State : uint8_t
    {
      Idle,
      Pending,     // deferred target, no DOWN sent, may still be a tap
      Pressed,     // immediate target, DOWN (or DBLCLICK) sent
      Panning,     // deferred target, scrolling
      Swallowing,  // a long press fired: ignore the rest of the gesture
    };

    struct Pt { float x, y; uint64_t t; };
    // 32: a 100 ms window at a 240 Hz panel is 24 samples (Android batches
    // historical samples; the platform feeds each one).
    static constexpr uint32_t k_ring = 32;
    static constexpr uint32_t k_max_others = 16;

    static bool within(float dx, float dy, float r)
    {
      return dx * dx + dy * dy <= r * r;
    }

    static uint64_t sat_add(uint64_t a, uint64_t b)
    {
      // Saturates one below k_touch_no_deadline, so an armed deadline is
      // never mistaken for "none".
      const uint64_t cap = k_touch_no_deadline - 1;
      return a > cap - b ? cap : a + b;
    }

    // Stamps the gesture's origin + target and appends.
    void emit(TouchActions& out, TouchAction a) const
    {
      a.ox = down_x_;
      a.oy = down_y_;
      a.target = traits_.target;
      out.push(a);
    }
    void emit_mouse(TouchActions& out, TouchActionKind k, float x, float y) const
    {
      TouchAction a;
      a.kind = k;
      a.x = x;
      a.y = y;
      emit(out, a);
    }

    void record(const TouchSample& s)
    {
      ring_[ring_head_] = { s.x, s.y, s.time_ms };
      ring_head_ = (ring_head_ + 1) % k_ring;
      if (ring_count_ < k_ring) ++ring_count_;
    }
    // i = 0 is the newest recorded sample.
    const Pt& recent(uint32_t i) const
    {
      return ring_[(ring_head_ + k_ring - 1 - i) % k_ring];
    }

    // Finger velocity (px/s) at a release at `up`.
    void velocity(const TouchSample& up, float& vx, float& vy) const
    {
      vx = vy = 0.0f;
      if (ring_count_ == 0) return;
      const Pt& last = recent(0);
      if (up.time_ms < last.t) return;                          // clock oddity
      if (up.time_ms - last.t > cfg_.velocity_stop_ms) return;  // no sample: stopped
      // Samples that kept arriving at one point: walk back from the newest;
      // if every sample back to one older than the stop span sat within
      // k_touch_rest_px of the newest, the finger was resting. Anchored on
      // the newest sample, not the release: lift-off shifts the contact.
      // (With no sample in the stop span this is the return above again.)
      if (up.time_ms >= cfg_.velocity_stop_ms) {
        const uint64_t cutoff = up.time_ms - cfg_.velocity_stop_ms;
        for (uint32_t i = 0; i < ring_count_; ++i) {
          const Pt& p = recent(i);
          if (!within(p.x - last.x, p.y - last.y, k_touch_rest_px)) break;
          if (p.t < cutoff) return;  // at rest for more than the stop span
        }
      }
      // Oldest sample still inside the window.
      const uint64_t from = up.time_ms > cfg_.velocity_window_ms
                              ? up.time_ms - cfg_.velocity_window_ms : 0;
      const Pt* old = nullptr;
      for (uint32_t i = ring_count_; i > 0; --i) {
        const Pt& p = recent(i - 1);  // oldest first
        if (p.t >= from && p.t <= up.time_ms) { old = &p; break; }
      }
      if (!old || up.time_ms == old->t) return;
      const float dt = (float)(up.time_ms - old->t) / 1000.0f;
      vx = (up.x - old->x) / dt;
      vy = (up.y - old->y) / dt;
      if (!std::isfinite(vx) || !std::isfinite(vy)) vx = vy = 0.0f;
    }

    bool is_other(int32_t id) const
    {
      for (uint32_t i = 0; i < others_; ++i)
        if (other_ids_[i] == id) return true;
      return false;
    }
    void add_other(int32_t id)
    {
      if (is_other(id)) return;
      if (others_ < k_max_others) other_ids_[others_++] = id;
      else ++others_overflow_;  // counted, so accepts_down() stays false
    }
    void remove_other(int32_t id)
    {
      for (uint32_t i = 0; i < others_; ++i)
        if (other_ids_[i] == id) { other_ids_[i] = other_ids_[--others_]; return; }
      if (others_overflow_ > 0) --others_overflow_;  // one of the uncounted
    }
    void forget_others() { others_ = 0; others_overflow_ = 0; }

    void end_gesture()
    {
      state_ = State::Idle;
      lp_armed_ = false;
      dbl_ = false;
      tap_abandoned_ = false;
    }
    void forget_tap()  { tap_valid_ = false; }

    void remember_tap()
    {
      tap_valid_  = true;
      tap_x_      = down_x_;
      tap_y_      = down_y_;
      tap_t_      = down_t_;
      tap_target_ = traits_.target;
    }

    void expire(uint64_t now, TouchActions& out)
    {
      if (!lp_armed_ || now < lp_deadline_) return;
      lp_armed_ = false;
      if (state_ == State::Pressed) {
        // The left press ends first, without a CLICK (web long_press).
        emit_mouse(out, TouchActionKind::MouseUp, down_x_, down_y_);
      } else if (state_ != State::Pending) {
        return;
      }
      emit_mouse(out, TouchActionKind::RButtonDown, down_x_, down_y_);
      emit_mouse(out, TouchActionKind::RButtonUp,   down_x_, down_y_);
      state_ = State::Swallowing;
      dbl_ = false;
      // Nor is the next tap a double tap: the tap memory was already cleared
      // at this gesture's DOWN, and a swallowed gesture never remembers one.
    }

    // Ends whatever is in progress the way a Cancel does (rule 7).
    void cancel_gesture(TouchActions& out)
    {
      if (state_ == State::Pressed) {
        emit_mouse(out, TouchActionKind::CancelPress, last_x_, last_y_);
      } else if (state_ == State::Panning) {
        TouchAction a;
        a.kind = TouchActionKind::ScrollEnd;
        a.cancelled = true;
        emit(out, a);
      }
      end_gesture();
      forget_tap();
    }

    void on_down(const TouchSample& s, TouchTargetTraits traits, TouchActions& out)
    {
      if (s.new_stream) {
        // No other pointer is down: whatever we still track was lost.
        if (state_ != State::Idle) cancel_gesture(out);
        forget_others();
      }
      if (state_ != State::Idle || others_ != 0 || others_overflow_ != 0) {
        // Not the owner (rule 1). A real second pointer disarms the long press
        // and abandons a pending deferred tap; a repeated DOWN of the owner's
        // own id is ignored.
        if (state_ == State::Idle || s.pointer_id != owner_) {
          add_other(s.pointer_id);
          lp_armed_ = false;
          // A two-finger touch is no tap: a pending deferred tap is dropped,
          // and neither kind becomes the first tap of a double tap.
          if (state_ != State::Idle) tap_abandoned_ = true;
        }
        return;
      }
      owner_   = s.pointer_id;
      tool_    = s.tool;
      traits_  = traits;
      down_x_  = last_x_ = s.x;
      down_y_  = last_y_ = s.y;
      down_t_  = s.time_ms;
      moved_   = false;
      tap_abandoned_ = false;
      ring_count_ = 0;
      ring_head_  = 0;
      record(s);

      dbl_ = tap_valid_ && cfg_.double_tap_ms > 0 &&
             traits.target == tap_target_ &&
             s.time_ms >= tap_t_ &&
             s.time_ms - tap_t_ <= cfg_.double_tap_ms &&
             within(s.x - tap_x_, s.y - tap_y_, cfg_.double_tap_px);
      forget_tap();  // a third tap starts fresh

      lp_armed_    = cfg_.long_press_ms > 0;
      lp_deadline_ = sat_add(s.time_ms, cfg_.long_press_ms);

      if (traits.immediate_down) {
        state_ = State::Pressed;
        if (dbl_) {
          emit_mouse(out, TouchActionKind::DblClick, s.x, s.y);
          lp_armed_ = false;  // see DEVIATIONS
        } else {
          emit_mouse(out, TouchActionKind::MouseDown, s.x, s.y);
        }
      } else {
        state_ = State::Pending;
      }
    }

    void on_move(const TouchSample& s, TouchActions& out)
    {
      if (state_ == State::Idle || s.pointer_id != owner_) return;
      record(s);
      // Rule 5: an immediate press that wandered past the jitter allowance
      // is a drag; its long press is off for good.
      if (state_ == State::Pressed && lp_armed_ &&
          !within(s.x - down_x_, s.y - down_y_, cfg_.long_press_jitter_px))
        lp_armed_ = false;
      if (!moved_ && !within(s.x - down_x_, s.y - down_y_, cfg_.slop_px)) {
        moved_    = true;
        lp_armed_ = false;
        if (state_ == State::Pending && traits_.can_pan) {
          // Rule 4: a scroll from here on; the slop itself is not scrolled.
          state_ = State::Panning;
          dbl_   = false;
          TouchAction a;
          a.kind = TouchActionKind::ScrollBegin;
          a.x = down_x_;
          a.y = down_y_;
          emit(out, a);
          last_x_ = s.x;
          last_y_ = s.y;
          return;
        }
      }
      switch (state_) {
        case State::Pressed:
          emit_mouse(out, TouchActionKind::MouseMove, s.x, s.y);
          break;
        case State::Panning:
          push_delta(s, out);
          break;
        default:
          break;  // Pending: no DOWN yet, so no MOVE (iOS); Swallowing.
      }
      last_x_ = s.x;
      last_y_ = s.y;
    }

    void push_delta(const TouchSample& s, TouchActions& out)
    {
      const float dx = s.x - last_x_;
      const float dy = s.y - last_y_;
      if (dx == 0.0f && dy == 0.0f) return;
      TouchAction a;
      a.kind = TouchActionKind::ScrollDelta;
      a.dx = dx;
      a.dy = dy;
      emit(out, a);
    }

    void on_up(const TouchSample& s, TouchActions& out)
    {
      if (s.pointer_id != owner_ || state_ == State::Idle) {
        remove_other(s.pointer_id);
        return;
      }
      // The release itself may be the first sample outside the slop (no MOVE
      // came between): a swipe, not a tap. Over something scrollable it is
      // too late to scroll, so it simply ends; otherwise it is the candidate
      // tap of rule 4.
      if (!moved_ && !within(s.x - down_x_, s.y - down_y_, cfg_.slop_px)) {
        moved_ = true;
        if (state_ == State::Pending && traits_.can_pan) {
          end_gesture();
          return;
        }
      }
      switch (state_) {
        case State::Pressed:
          // A DBLCLICK press ends like a DOWN press: UP, then CLICK (rule 6).
          emit_mouse(out, TouchActionKind::MouseUp, s.x, s.y);
          emit_mouse(out, TouchActionKind::Click,   s.x, s.y);
          // A drag, a two-finger press, or a DBLCLICK press is not the first
          // of two taps.
          if (!dbl_ && !moved_ && !tap_abandoned_) remember_tap();
          break;
        case State::Pending:
          if (tap_abandoned_) break;               // a second finger came down (rule 1)
          if (moved_ && traits_.target == 0) break; // drifted, unattributable (rule 4)
          emit_mouse(out, dbl_ && !moved_ ? TouchActionKind::DblClick
                                          : TouchActionKind::MouseDown, s.x, s.y);
          emit_mouse(out, TouchActionKind::MouseUp, s.x, s.y);
          emit_mouse(out, TouchActionKind::Click,   s.x, s.y);
          if (!dbl_ && !moved_) remember_tap();
          break;
        case State::Panning: {
          push_delta(s, out);
          TouchAction a;
          a.kind = TouchActionKind::ScrollEnd;
          velocity(s, a.vx, a.vy);
          emit(out, a);
          break;
        }
        default:
          break;  // Swallowing: the long press was the gesture.
      }
      end_gesture();
    }

    void on_cancel(TouchActions& out)
    {
      cancel_gesture(out);
      forget_others();  // ACTION_CANCEL ends every pointer of the stream
    }

    TouchGestureConfig cfg_;
    State             state_  = State::Idle;
    int32_t           owner_  = -1;
    TouchTool         tool_   = TouchTool::Finger;
    TouchTargetTraits traits_;

    float    down_x_ = 0.0f, down_y_ = 0.0f;
    uint64_t down_t_ = 0;
    float    last_x_ = 0.0f, last_y_ = 0.0f;
    bool     moved_  = false;   // left the slop circle at some point
    bool     dbl_    = false;   // this touch is the second of a double tap
    bool     tap_abandoned_ = false;  // a second pointer joined this gesture

    bool     lp_armed_    = false;
    uint64_t lp_deadline_ = 0;

    // The last completed single tap, for the double tap (DOWN point, time,
    // target).
    bool     tap_valid_  = false;
    float    tap_x_ = 0.0f, tap_y_ = 0.0f;
    uint64_t tap_t_      = 0;
    uint32_t tap_target_ = 0;

    Pt       ring_[k_ring] = {};
    uint32_t ring_head_  = 0;
    uint32_t ring_count_ = 0;

    int32_t  other_ids_[k_max_others] = {};
    uint32_t others_ = 0;
    // Ignored pointers beyond the list, by count only: an UP of an id never
    // seen decrements it, and a repeated DOWN of an overflowed id counts
    // twice. Needs 18+ simultaneous pointers to matter; a `new_stream` DOWN
    // or a Cancel clears it.
    uint32_t others_overflow_ = 0;
  };
}  // namespace neui_detail
