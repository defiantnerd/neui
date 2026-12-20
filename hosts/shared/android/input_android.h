#pragma once

#include <neui/d/keys.h>
#include <neui/d/widgets.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

#include "keys_android.h"

// The decisions of the Android platform layer (hosts/crossplatform/
// platform_android.cpp) that need no Session and no JNI, kept here so they are
// Tier-1 tested on every platform (tests/test_input_android.cpp) - only the
// emulator or a device can produce the input, and that is the last place to
// find out a rule is wrong. Like keys_android.h this header is not platform-
// guarded and includes no SDK header.
//
//   - android_key_wanted / android_key_plan: what a hardware KeyEvent becomes.
//   - android_wheel_notches: ACTION_SCROLL axis values -> neui wheel notches,
//     with the platform-owned Shift -> horizontal flip.
//   - android_px_to_dp_cover: a system-bar / cutout inset in physical px -> dp.
//   - android_asset_name: which file names are looked up among the APK's assets.
//   - touch_immediate_down_type: the widgets that get their DOWN at touch-down.
//   - TouchFling: the momentum glide after a flick.

namespace neui_detail
{
  // ---- Keys ------------------------------------------------------------------

  // Whether the platform layer takes a key event, decided on the UI thread
  // when Android asks (Activity.dispatchKeyEvent must answer at once, and the
  // UI thread never waits on the neui thread). A key neui has a code for, or
  // one that types a character, is taken; everything else - volume, media,
  // camera, the numpad's digits with Num Lock off (keys_android.h: their
  // navigation fallback only arrives for an unhandled key) - goes back to
  // Android. BACK never comes here: the platform layer handles it as Back.
  // `unicode` is KeyEvent.getUnicodeChar(meta_state).
  //
  // "Taken" is not "consumed": neui may still do nothing with it (an arrow
  // key with no focused widget). The web host can report consumption because
  // the browser lets the decision wait for the dispatch; Android does not.
  inline bool android_key_wanted(uint32_t meta_state, int32_t akeycode, uint32_t unicode)
  {
    if (akeycode == android_keycode::kBack) return false;
    return android_key_to_neui(meta_state, akeycode) != 0 ||
           android_is_printable_codepoint(unicode);
  }

  // What one KeyEvent (ACTION_DOWN / ACTION_UP) dispatches, in the order the
  // desktop layers use (platform_linux.cpp dispatch_key_press): KEYDOWN with
  // `key`, then - for a down that types something - KEYCHAR with `ch`.
  struct AndroidKeyPlan
  {
    uint32_t key      = 0;      // neui_key_t for KEYDOWN / KEYUP, 0 = none
    uint32_t mods     = 0;      // NEUI_KMOD_* AFTER the event (modifier_keys.h)
    uint32_t ch       = 0;      // KEYCHAR codepoint (a down only), 0 = none
    bool     modifier = false;  // the key is Shift / Ctrl / Alt / Meta itself
    bool     drop     = false;  // nothing to dispatch at all
  };

  // `repeat` is KeyEvent.getRepeatCount(). A modifier's typematic repeat is
  // dropped (the modifier keys as keys: one KEYDOWN per press, as on macOS,
  // win32 and X11); any other key's repeat is another KEYDOWN (+ KEYCHAR), as
  // a desktop's typematic repeat. No KEYCHAR while Ctrl (the primary
  // modifier) or Meta is held: those are shortcuts, and getUnicodeChar
  // ignores both, so Ctrl+C would otherwise also type a "c" (the Linux and web
  // layers skip it for Ctrl; Meta is Android's system-shortcut key).
  inline AndroidKeyPlan android_key_plan(bool down, uint32_t meta_state, int32_t akeycode,
                                         int32_t repeat, uint32_t unicode)
  {
    AndroidKeyPlan p;
    if (akeycode == android_keycode::kBack) { p.drop = true; return p; }
    p.key      = android_key_to_neui(meta_state, akeycode);
    p.modifier = android_keycode_to_modifier_key(akeycode) != 0;
    p.mods     = android_modifiers_after_key(meta_state, akeycode, down);
    if (p.modifier && repeat > 0) { p.drop = true; return p; }
    if (down && !p.modifier && android_is_printable_codepoint(unicode) &&
        !(p.mods & (NEUI_KMOD_CTRL | NEUI_KMOD_META)))
      p.ch = unicode;
    if (p.key == 0 && p.ch == 0) p.drop = true;
    return p;
  }

  // ---- Mouse buttons ---------------------------------------------------------------

  // A mouse MotionEvent's buttons as the desktop path reads them: the button
  // state's transitions are the presses and releases. AMOTION_EVENT_ACTION_*:
  // DOWN 0, UP 1, CANCEL 3.
  struct AndroidMouseButtons
  {
    uint32_t buttons = 0;     // primary / secondary / tertiary bits held after the event
    bool     cancel  = false; // the press was cancelled: releases are no CLICK
  };

  inline AndroidMouseButtons android_mouse_buttons(int32_t action, uint32_t button_state)
  {
    AndroidMouseButtons m;
    m.buttons = button_state & (android_input::kButtonPrimary | android_input::kButtonSecondary |
                                android_input::kButtonTertiary);
    // A DOWN injected with no button state is the primary button (`adb shell
    // input mouse tap` sends it that way on some releases).
    if (action == 0 && m.buttons == 0) m.buttons = android_input::kButtonPrimary;
    if (action == 1) m.buttons = 0;
    // ACTION_CANCEL (the system took the pointer away: a gesture, a window
    // change): every button is released, but nothing was "clicked" - the
    // pressed widget hears its UP and no CLICK, as a touch's CancelPress.
    if (action == 3) { m.buttons = 0; m.cancel = true; }
    return m;
  }

  // ---- Wheel -------------------------------------------------------------------

  // Notches as the desktop layers route them: +dv = up, +dh = left (X11
  // buttons 4 / 6, win32's line path).
  struct AndroidWheel { double dv = 0.0, dh = 0.0; };

  // MotionEvent ACTION_SCROLL: AXIS_VSCROLL is +1 for one notch up, AXIS_HSCROLL
  // +1 for one notch right (so it is negated here). A trackpad reports
  // fractions; the caller accumulates them into whole lines.
  //
  // Shift + a vertical notch is a horizontal one with the delta negated - the
  // flip neui's platform layers own (wheel_direction.h; win32 is the
  // precedent: wheel up + Shift scrolls right). Only a purely vertical event is
  // flipped: a trackpad that already reports a horizontal component keeps it.
  inline AndroidWheel android_wheel_notches(float vscroll, float hscroll, uint32_t meta_state)
  {
    AndroidWheel w;
    if (std::isfinite(vscroll)) w.dv = vscroll;
    if (std::isfinite(hscroll)) w.dh = -static_cast<double>(hscroll);
    if ((meta_state & android_input::kAnyShift) && w.dh == 0.0 && w.dv != 0.0) {
      w.dh = -w.dv;
      w.dv = 0.0;
    }
    return w;
  }

  // ---- Insets ---------------------------------------------------------------------

  // A system-bar / display-cutout inset in physical px -> logical px (dp),
  // rounded UP so content laid out below it is never under the bar: a 63 px
  // status bar at 2.625 is 24 dp, at 2.75 (63 / 2.75 = 22.9) it is 23. The
  // epsilon keeps an exact quotient that float arithmetic lands a hair above
  // a whole number from growing by one.
  inline int android_px_to_dp_cover(int px, float density)
  {
    if (px <= 0) return 0;
    if (!(density > 0.0f) || !std::isfinite(density)) return px;
    return static_cast<int>(std::ceil(static_cast<double>(px) / density - 1e-3));
  }

  // ---- APK assets -------------------------------------------------------------------

  // The AAssetManager name for a path a client handed neui, or false when the
  // path is not looked up among the APK's assets. A RELATIVE path is: the
  // examples' (and a client's) bundled resources are named the way the other
  // platforms find them next to the executable, in the app bundle or in the
  // web page's file system ("myimage.png", "components/knob.json"), and
  // neui_android_apk packs them under assets/ with exactly those names. An
  // absolute path is the file system's alone. Leading "./" segments and
  // repeated slashes are dropped (AAssetManager does not normalise); a path
  // with a ".." segment is refused rather than resolved, since an asset
  // name cannot leave assets/.
  inline bool android_asset_name(const char* path, std::string& out)
  {
    out.clear();
    if (!path || !*path || path[0] == '/') return false;
    const char* p = path;
    std::string seg;
    auto flush = [&]() -> bool {
      if (seg.empty() || seg == ".") { seg.clear(); return true; }
      if (seg == "..") return false;
      if (!out.empty()) out += '/';
      out += seg;
      seg.clear();
      return true;
    };
    for (; *p; ++p) {
      if (*p == '/') {
        if (!flush()) { out.clear(); return false; }
      } else {
        seg += *p;
      }
    }
    if (!flush()) { out.clear(); return false; }
    return !out.empty();
  }

  // ---- Cursor -----------------------------------------------------------------------

  // neui_cursor_kind (cursor_kind.h; the ints, so this header needs no neui
  // internals) -> android.view.PointerIcon.TYPE_*. Android has no "busy but
  // still accepting input" shape, so PROGRESS is WAIT; MOVE is the four-way
  // ALL_SCROLL arrow; NONE is TYPE_NULL (the pointer hidden).
  inline int android_pointer_icon(int kind)
  {
    switch (kind) {
      case 2:  return 1008;   // IBEAM        -> TYPE_TEXT
      case 3:  return 1007;   // CROSSHAIR    -> TYPE_CROSSHAIR
      case 4:  return 1002;   // HAND         -> TYPE_HAND
      case 5:  return 1020;   // OPEN_HAND    -> TYPE_GRAB
      case 6:  return 1021;   // CLOSED_HAND  -> TYPE_GRABBING
      case 7:  return 1014;   // EW_RESIZE    -> TYPE_HORIZONTAL_DOUBLE_ARROW
      case 8:  return 1015;   // NS_RESIZE    -> TYPE_VERTICAL_DOUBLE_ARROW
      case 9:  return 1016;   // NESW_RESIZE  -> TYPE_TOP_RIGHT_DIAGONAL_DOUBLE_ARROW
      case 10: return 1017;   // NWSE_RESIZE  -> TYPE_TOP_LEFT_DIAGONAL_DOUBLE_ARROW
      case 11: return 1013;   // MOVE         -> TYPE_ALL_SCROLL
      case 12:                // WAIT
      case 13: return 1004;   // PROGRESS     -> TYPE_WAIT
      case 14: return 1003;   // HELP         -> TYPE_HELP
      case 15: return 1012;   // NOT_ALLOWED  -> TYPE_NO_DROP
      case 16: return 0;      // NONE         -> TYPE_NULL
      case 0:                 // DEFAULT
      case 1:                 // ARROW
      default: return 1000;   //              -> TYPE_ARROW
    }
  }

  // ---- Touch ------------------------------------------------------------------------

  // The widgets a touch presses at once (touch_gesture.h rule 2): they own
  // their drag or their caret, so they must see the DOWN at touch-down and
  // never become a scroll. Everything else is a deferred tap. The list is iOS's
  // isImmediateDownWidget: (platform_ios.mm), which has carried it since
  // PHASE-2 fix #4.
  inline bool touch_immediate_down_type(const char* type)
  {
    if (!type) return false;
    return !std::strcmp(type, NEUI_W_SLIDER)     ||
           !std::strcmp(type, NEUI_W_KNOB)       ||
           !std::strcmp(type, NEUI_W_CUSTOMDRAW) ||
           !std::strcmp(type, NEUI_W_INPUTBOX)   ||
           !std::strcmp(type, NEUI_W_MULTILINE);
  }

  // The glide after a flick (touch_gesture.h SCROLL_END's release velocity).
  // iOS's synthesised momentum (platform_ios.mm scrollTick:): every 1/60 s
  // the scroll moves by v * dt and v is multiplied by 0.95; below 6 px/s on
  // both axes the glide is spent. Android's loop ticks on a 16 ms heartbeat
  // that a busy frame can stretch, so step() takes the real elapsed time and
  // applies the decay per 1/60 s of it (0.95^(60 dt)) - at exactly 1/60 s
  // per step this is iOS's sequence; a late tick moves further instead of
  // making the glide last longer in wall time.
  struct TouchFling
  {
    static constexpr double k_decay  = 0.95;  // per 1/60 s
    static constexpr double k_cutoff = 6.0;   // px/s
    static constexpr double k_max_dt = 0.1;   // a stall counts as this much

    double vx = 0.0, vy = 0.0;   // px/s, finger direction (SCROLL_DELTA's sign)
    bool   active = false;

    // Starts a glide; false (and inactive) when the release was too slow.
    bool start(double vx0, double vy0)
    {
      if (!std::isfinite(vx0)) vx0 = 0.0;
      if (!std::isfinite(vy0)) vy0 = 0.0;
      vx = vx0;
      vy = vy0;
      active = std::fabs(vx) > k_cutoff || std::fabs(vy) > k_cutoff;
      if (!active) vx = vy = 0.0;
      return active;
    }

    void stop() { vx = vy = 0.0; active = false; }

    // One step of `dt` seconds: the motion to feed as (dx, dy). Returns true
    // when this was the last step (the glide is spent; feed it as
    // momentum_ended). A no-op returning true when inactive.
    bool step(double dt, double& dx, double& dy)
    {
      dx = dy = 0.0;
      if (!active) return true;
      if (!(dt > 0.0)) dt = 0.0;
      if (dt > k_max_dt) dt = k_max_dt;
      dx = vx * dt;
      dy = vy * dt;
      const double f = std::pow(k_decay, dt * 60.0);
      vx *= f;
      vy *= f;
      if (std::fabs(vx) <= k_cutoff && std::fabs(vy) <= k_cutoff) {
        vx = vy = 0.0;
        active = false;
        return true;
      }
      return false;
    }
  };

} // namespace neui_detail
