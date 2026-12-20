#pragma once

#include <cmath>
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
//   - Every touch sample of the stream: phase (down / move / up / cancel),
//     position in frame-local logical px, time in ms (any monotonic base),
//     pointer id, tool.
//   - At a gesture's first DOWN only, the traits of the widget under the point
//     (TouchTargetTraits). The classifier does not hit-test: which widgets want
//     an immediate DOWN is the host's knowledge (iOS: isImmediateDownWidget:).
//   - tick(now) whenever now >= next_deadline_ms(), so a long press fires with
//     no movement at all. (feed() also runs any deadline that has passed before
//     it handles its sample, so a late tick never reorders events.)
//
// WHAT IT GETS BACK: TouchActions, at most k_touch_max_actions per call, to be
// performed in order. Mouse actions carry the frame-local point to deliver at;
// the platform hit-tests it, routes moves to the pressed widget, applies the
// desktop "CLICK only when the release lands on the pressed widget" check
// exactly as its desktop siblings do in their button-up handlers, and does the
// set_focus / set_pressed bookkeeping around DOWN / UP.
//
// THE RULES (source in brackets)
//   1. Single pointer [owner decision, iOS _active_touch, web lp.id]. The first
//      pointer down owns the gesture; every other pointer is ignored until all
//      of them are up, so a gesture can never start from the second finger of a
//      pinch. Pointer ids stay in the API so multi-touch can be added later
//      without changing a signature. A second pointer going down does disarm a
//      pending long press [web: any other pointer's move stops lp]: two fingers
//      are not a right click.
//   2. Immediate-DOWN targets [iOS isImmediateDownWidget: - SLIDER, KNOB,
//      CUSTOMDRAW, INPUTBOX, MULTILINE]: DOWN at touch-down, MOVE for every move
//      (no slop: a knob must follow the first pixel), UP + CLICK at release.
//      They own their drag, so they never become a scroll [iOS _pan_suppressed].
//   3. Deferred targets [iOS "delays content touches", PHASE-2 fix #4 - GRID /
//      LISTBOX / TREEVIEW / COMBOBOX select on DOWN, so an eager DOWN made every
//      swipe select the row under the finger]: nothing at touch-down. A release
//      that never left the slop circle is a tap: DOWN, UP, CLICK, all at the
//      release point [iOS synthesizeTapAt:p with p = the lift point].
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
//      which the platform layer checks.
//   5. Long press [web host, docs/host-web.md: 500 ms within 8 px, primary
//      touch only]: held without leaving the slop circle, the touch becomes the
//      right click. On an immediate target the left press ends first (UP, no
//      CLICK - a knob grab ends its gesture), then RBUTTON_DOWN + RBUTTON_UP at
//      the DOWN point, so a knob's "Reset to default" popup opens while the
//      finger is still down. The rest of the gesture is swallowed (moves and the
//      release), and the release is no click.
//   6. Double tap [desktop xpl hosts: platform_linux.cpp / platform_web.cpp /
//      platform_macos.mm clickCount == 2]: a second tap whose DOWN comes within
//      double_tap_ms of the first tap's DOWN and within double_tap_distance of
//      it replaces its DOWN with DBLCLICK, and its release sends UP with no
//      CLICK. The full stream for two taps is therefore DOWN, UP, CLICK,
//      DBLCLICK, UP - what the xpl host sends on macOS, Linux and the web (the
//      DBLCLICK press sets no pressed widget there, so its UP finds no CLICK).
//      win32 is the outlier: WM_LBUTTONDBLCLK sets the pressed widget, so it
//      adds a trailing CLICK (docs/widget-internals.md, "DBLCLK->CLICK
//      parity"); a platform layer that wants that sets pressed on DBLCLICK and
//      the same-widget check produces it. A third tap starts a fresh single tap
//      [desktop: last_click reset after a DBLCLICK]. On an immediate target the
//      DBLCLICK goes out at touch-down and later moves are MOVEs; on a deferred
//      target it goes out at the release, and only if the second touch is a tap
//      (a pan or a long press wins over it).
//   7. Cancel [iOS touchesCancelled:]: the press ends without UP or CLICK
//      (CANCEL_PRESS - the platform clears the pressed widget), a pan ends
//      without a fling (SCROLL_END with zero velocity and `cancelled` set -
//      iOS: "an interrupted pan must not synthesize release momentum"), a
//      pending tap is dropped. Cancel ends the whole stream whatever its pointer
//      id, as Android's ACTION_CANCEL does.
//   8. No hover: a touch never produces MOUSE_ENTER / LEAVE, and no MOVE without
//      a pressed button [iOS: "no hover on touch" divergence].
//
// DEVIATIONS FROM THE HOSTS IT IS MODELLED ON
//   - iOS synthesises neither a long press nor a double tap at all: a touch
//     there can never right-click or double-click. Both come from the web host
//     (long press) and the desktop hosts (double click), because a knob's reset
//     menu and a GRID's row activation must be reachable on a phone.
//   - The double tap uses a touch-sized distance (32 px), not the desktop's
//     4 px: a fingertip does not come down on the same pixel twice.
//   - A long press is not armed on the DBLCLICK press of an immediate target
//     (the web host would fire it): a double-tap-and-hold on a knob would
//     otherwise reset it AND open its reset menu.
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
// (handleScrollPan: passes the raw pan increment straight through). Feed it
// with is_flipped = 0: nothing was inverted by an OS setting, and the physical
// direction is the delta's own. SCROLL_END carries the finger's release
// velocity in px/s with the same sign, what iOS gets from velocityInView: and
// turns into its momentum glide (velocity * dt per frame, decayed by 0.95,
// until 6 px/s). It is estimated from a ring of recent samples: the motion over
// the last velocity_window_ms before the release, and zero when the finger had
// stopped for velocity_stop_ms before lifting [Android VelocityTracker: a
// 100 ms horizon, and a pointer assumed stopped after 40 ms without motion].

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
    uint64_t   time_ms    = 0;      // any monotonic base
    TouchTool  tool       = TouchTool::Finger;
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
  };

  struct TouchGestureConfig
  {
    // Movement (logical px, 1 px = 1 dp on Android) that turns a touch from a
    // tap into a drag. 8: Android ViewConfiguration's TOUCH_SLOP (8 dp) and the
    // web host's long-press tolerance.
    float    slop_px              = 8.0f;
    // A touch held this long inside the slop is a long press. 500: the web
    // host, and Android's DEFAULT_LONG_PRESS_TIMEOUT before Android 12 (400
    // since); a platform layer may pass ViewConfiguration's value. 0 disables.
    uint32_t long_press_ms        = 500;
    // DOWN-to-DOWN window for a double tap. 400: neui's desktop synthesis
    // (platform_linux.cpp / platform_web.cpp), so a double tap and a double
    // click take the same time.
    uint32_t double_tap_ms        = 400;
    // How far apart the two DOWNs may be. 32: less than one minimum touch
    // target (44 pt iOS HIG, 48 dp Android), so taps on two neighbouring
    // targets' centres do not merge, but far more than the desktop's 4 px.
    float    double_tap_px        = 32.0f;
    // Release-velocity estimate: motion over this window before the release,
    // zero if the finger rested this long before lifting [Android
    // VelocityTracker horizon 100 ms, ASSUME_POINTER_STOPPED_TIME 40 ms].
    uint32_t velocity_window_ms   = 100;
    uint32_t velocity_stop_ms     = 40;
  };

  enum class TouchActionKind : uint8_t
  {
    MouseDown,      // MOUSE_BUTTON_DOWN, left button held
    MouseMove,      // MOUSE_MOVE with the left button held (route to pressed)
    MouseUp,        // MOUSE_BUTTON_UP
    Click,          // MOUSE_BUTTON_CLICK (only if the release hits the pressed widget)
    DblClick,       // MOUSE_BUTTON_DBLCLICK, in place of a DOWN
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
    float x  = 0.0f, y  = 0.0f;   // mouse actions + ScrollBegin
    float dx = 0.0f, dy = 0.0f;   // ScrollDelta
    float vx = 0.0f, vy = 0.0f;   // ScrollEnd
    bool  cancelled = false;      // ScrollEnd
  };

  // The most one call can produce: a late long press on an immediate target
  // (UP, RBUTTON_DOWN, RBUTTON_UP), or a deferred tap (DOWN, UP, CLICK). Kept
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

  inline constexpr uint64_t k_touch_no_deadline = UINT64_MAX;

  class TouchGesture
  {
  public:
    TouchGesture() = default;
    explicit TouchGesture(const TouchGestureConfig& cfg) : cfg_(cfg) {}

    const TouchGestureConfig& config() const { return cfg_; }

    // True when a DOWN would start a new gesture - the platform layer only
    // needs to hit-test for traits then.
    bool accepts_down() const { return state_ == State::Idle && others_ == 0; }
    // A gesture is in progress (the owning pointer is down).
    bool active() const { return state_ != State::Idle; }
    int32_t   owner_pointer() const { return owner_; }
    TouchTool owner_tool() const { return tool_; }

    // When tick() must next run; k_touch_no_deadline when nothing is timed.
    uint64_t next_deadline_ms() const
    {
      return lp_armed_ ? lp_deadline_ : k_touch_no_deadline;
    }

    // Time-driven transitions (the long press).
    TouchActions tick(uint64_t now_ms)
    {
      TouchActions out;
      expire(now_ms, out);
      return out;
    }

    // One sample of the stream. `traits` is read only by a DOWN that starts a
    // gesture.
    TouchActions feed(const TouchSample& s, TouchTargetTraits traits = {})
    {
      TouchActions out;
      expire(s.time_ms, out);
      switch (s.phase) {
        case TouchPhase::Down:   on_down(s, traits, out); break;
        case TouchPhase::Move:   on_move(s, out);         break;
        case TouchPhase::Up:     on_up(s, out);           break;
        case TouchPhase::Cancel: on_cancel(out);          break;
      }
      return out;
    }

    // Forget everything, emitting nothing (the frame went away).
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
    static constexpr uint32_t k_ring = 8;
    static constexpr uint32_t k_max_others = 16;

    static TouchAction mouse(TouchActionKind k, float x, float y)
    {
      TouchAction a;
      a.kind = k;
      a.x = x;
      a.y = y;
      return a;
    }

    static bool within(float dx, float dy, float r)
    {
      return dx * dx + dy * dy <= r * r;
    }

    void record(const TouchSample& s)
    {
      ring_[ring_head_] = { s.x, s.y, s.time_ms };
      ring_head_ = (ring_head_ + 1) % k_ring;
      if (ring_count_ < k_ring) ++ring_count_;
    }

    // Finger velocity (px/s) at a release at `up`.
    void velocity(const TouchSample& up, float& vx, float& vy) const
    {
      vx = vy = 0.0f;
      if (ring_count_ == 0) return;
      // Newest recorded sample before the release.
      const Pt& last = ring_[(ring_head_ + k_ring - 1) % k_ring];
      if (up.time_ms < last.t) return;                       // clock oddity
      if (up.time_ms - last.t > cfg_.velocity_stop_ms) return; // finger had stopped
      // Oldest sample still inside the window.
      const uint64_t from = up.time_ms > cfg_.velocity_window_ms
                              ? up.time_ms - cfg_.velocity_window_ms : 0;
      const Pt* old = nullptr;
      for (uint32_t i = ring_count_; i > 0; --i) {
        const Pt& p = ring_[(ring_head_ + k_ring - i) % k_ring];  // oldest first
        if (p.t >= from && p.t <= up.time_ms) { old = &p; break; }
      }
      if (!old || up.time_ms == old->t) return;
      const float dt = (float)(up.time_ms - old->t) / 1000.0f;
      vx = (up.x - old->x) / dt;
      vy = (up.y - old->y) / dt;
    }

    bool is_other(int32_t id) const
    {
      for (uint32_t i = 0; i < others_; ++i)
        if (other_ids_[i] == id) return true;
      return false;
    }
    void add_other(int32_t id)
    {
      if (!is_other(id) && others_ < k_max_others) other_ids_[others_++] = id;
    }
    void remove_other(int32_t id)
    {
      for (uint32_t i = 0; i < others_; ++i)
        if (other_ids_[i] == id) { other_ids_[i] = other_ids_[--others_]; return; }
    }

    void end_gesture() { state_ = State::Idle; lp_armed_ = false; dbl_ = false; }
    void forget_tap()  { tap_valid_ = false; }

    void remember_tap()
    {
      tap_valid_ = true;
      tap_x_ = down_x_;
      tap_y_ = down_y_;
      tap_t_ = down_t_;
    }

    void expire(uint64_t now, TouchActions& out)
    {
      if (!lp_armed_ || now < lp_deadline_) return;
      lp_armed_ = false;
      if (state_ == State::Pressed) {
        // The left press ends first, without a CLICK (web long_press).
        out.push(mouse(TouchActionKind::MouseUp, down_x_, down_y_));
      } else if (state_ != State::Pending) {
        return;
      }
      out.push(mouse(TouchActionKind::RButtonDown, down_x_, down_y_));
      out.push(mouse(TouchActionKind::RButtonUp,   down_x_, down_y_));
      state_ = State::Swallowing;
      dbl_ = false;
      forget_tap();  // nor is the next tap a double tap
    }

    void on_down(const TouchSample& s, TouchTargetTraits traits, TouchActions& out)
    {
      if (state_ != State::Idle || others_ != 0) {
        // Not the owner (rule 1). A real second pointer disarms the long press.
        if (state_ == State::Idle || s.pointer_id != owner_) {
          add_other(s.pointer_id);
          lp_armed_ = false;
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
      ring_count_ = 0;
      ring_head_  = 0;
      record(s);

      dbl_ = tap_valid_ && s.time_ms >= tap_t_ &&
             s.time_ms - tap_t_ <= cfg_.double_tap_ms &&
             within(s.x - tap_x_, s.y - tap_y_, cfg_.double_tap_px);
      forget_tap();  // a third tap starts fresh

      lp_armed_    = cfg_.long_press_ms > 0;
      lp_deadline_ = s.time_ms + cfg_.long_press_ms;

      if (traits.immediate_down) {
        state_ = State::Pressed;
        if (dbl_) {
          out.push(mouse(TouchActionKind::DblClick, s.x, s.y));
          lp_armed_ = false;  // see DEVIATIONS
        } else {
          out.push(mouse(TouchActionKind::MouseDown, s.x, s.y));
        }
      } else {
        state_ = State::Pending;
      }
    }

    void on_move(const TouchSample& s, TouchActions& out)
    {
      if (state_ == State::Idle || s.pointer_id != owner_) return;
      record(s);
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
          out.push(a);
          last_x_ = s.x;
          last_y_ = s.y;
          return;
        }
      }
      switch (state_) {
        case State::Pressed:
          out.push(mouse(TouchActionKind::MouseMove, s.x, s.y));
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
      out.push(a);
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
          out.push(mouse(TouchActionKind::MouseUp, s.x, s.y));
          if (!dbl_) {
            out.push(mouse(TouchActionKind::Click, s.x, s.y));
            if (!moved_) remember_tap();  // a drag is not the first of two taps
          }
          break;
        case State::Pending:
          if (dbl_ && !moved_) {
            out.push(mouse(TouchActionKind::DblClick, s.x, s.y));
            out.push(mouse(TouchActionKind::MouseUp,  s.x, s.y));
          } else {
            out.push(mouse(TouchActionKind::MouseDown, s.x, s.y));
            out.push(mouse(TouchActionKind::MouseUp,   s.x, s.y));
            out.push(mouse(TouchActionKind::Click,     s.x, s.y));
            if (!moved_) remember_tap();
          }
          break;
        case State::Panning: {
          push_delta(s, out);
          TouchAction a;
          a.kind = TouchActionKind::ScrollEnd;
          velocity(s, a.vx, a.vy);
          out.push(a);
          break;
        }
        default:
          break;  // Swallowing: the long press was the gesture.
      }
      end_gesture();
    }

    void on_cancel(TouchActions& out)
    {
      if (state_ == State::Pressed) {
        out.push(mouse(TouchActionKind::CancelPress, last_x_, last_y_));
      } else if (state_ == State::Panning) {
        TouchAction a;
        a.kind = TouchActionKind::ScrollEnd;
        a.cancelled = true;
        out.push(a);
      }
      end_gesture();
      forget_tap();
      others_ = 0;  // ACTION_CANCEL ends every pointer of the stream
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

    bool     lp_armed_    = false;
    uint64_t lp_deadline_ = 0;

    // The last completed single tap, for the double tap (DOWN point + time).
    bool     tap_valid_ = false;
    float    tap_x_ = 0.0f, tap_y_ = 0.0f;
    uint64_t tap_t_ = 0;

    Pt       ring_[k_ring] = {};
    uint32_t ring_head_  = 0;
    uint32_t ring_count_ = 0;

    int32_t  other_ids_[k_max_others] = {};
    uint32_t others_ = 0;
  };
}  // namespace neui_detail
