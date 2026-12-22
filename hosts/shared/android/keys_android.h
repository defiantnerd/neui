#pragma once

#include <neui/d/keys.h>

#include <cstdint>

#include "../mouse_modifiers.h"
#include "../modifier_keys.h"

#if defined(__ANDROID__)
#include <android/input.h>
#include <android/keycodes.h>
#endif

// Android input-event translation primitives for the crossplatform host's Android
// platform layer (plans/android-host.md). Mirror of hosts/shared/linux/keys_linux.h
// and web/keys_web.h:
//
//   - android_key_to_neui:    meta state + AKEYCODE_* -> neui_key_t (matches Win32
//     VK_* values), the modifier keys themselves included (NEUI_KEY_SHIFT /
//     _CONTROL / _ALT / _COMMAND; left and right share a code). The meta state is
//     needed for one thing, Num Lock on the numpad (see below).
//   - android_kmod_from_meta: KeyEvent / MotionEvent meta state -> NEUI_KMOD_*.
//     Per neui's convention NEUI_KMOD_CTRL is the platform's PRIMARY modifier,
//     which on Android is the physical Control key; Meta -> NEUI_KMOD_META.
//   - android_modifiers_after_key: the modifier keys as KEYS - the NEUI_KMOD_*
//     state AFTER one of them changed (modifier_keys.h has the contract).
//   - android_buttonmap:      MotionEvent button + meta state (and whether a
//     finger is down) -> NEUI_MK_*, carried in neui_event_mouse_t::buttonmap.
//     The decoding is the portable hosts/shared/mouse_modifiers.h::mk_from_android.
//   - android_is_printable_codepoint: gates which KeyEvent.getUnicodeChar() values
//     fire KEYCHAR.
//
// Unlike keys_linux.h / keys_macos.h this file is NOT platform-guarded: nothing in
// it needs an SDK type (the AKEYCODE_* values are written out below, as the
// kVK_* values are in keys_macos.h), so the table is Tier-1 tested on every
// platform (tests/test_keys_android.cpp). Only the static_asserts at the bottom
// need <android/keycodes.h>, and they run where it exists: the Android build.
//
// What is deliberately NOT mapped, so a platform layer can tell "not a neui key"
// from a table gap:
//   - AKEYCODE_BACK is not a neui key. The system Back gesture / button is handled
//     by the platform layer itself (dismiss a popup, close the top dialog, else a
//     close request) and never reaches the focused widget. AKEYCODE_HOME,
//     APP_SWITCH, MENU, SEARCH, the volume / media / camera / power keys and the
//     game-controller buttons are system or media keys, not text-editing keys.
//     (AKEYCODE_HOME is the Home BUTTON; the Home key of a keyboard is
//     AKEYCODE_MOVE_HOME.)
//   - Punctuation and symbols (COMMA, PERIOD, MINUS, EQUALS, the brackets, SLASH,
//     GRAVE, NUMPAD_ADD / _DOT ...): <neui/d/keys.h> has no code for them, the
//     same gap the Linux and web tables have. They type characters, which arrive
//     as KEYCHAR through the unicode path.
//   - F13..F24, Caps / Num / Scroll Lock, SYM, FUNCTION (Fn), the context-menu key.
//   - The numpad's digits and its dot while Num Lock is OFF: see below.
//
// Num Lock. The numpad's digits are digits only with Num Lock ON. With it off the
// key is the navigation key printed under the digit (4 = Left, 7 = Home, 0 = Insert,
// dot = Delete ...) - not by this table, but by the system: AOSP's key character
// map (Generic.kcm) gives AKEYCODE_NUMPAD_0..9 / _DOT no character without Num Lock
// and a fallback key (DPAD_LEFT, MOVE_HOME, INSERT, FORWARD_DEL ...) that the
// system delivers only if the app left the first event unhandled. So with Num Lock
// off android_key_to_neui returns 0 for them: the platform layer reports the key
// unhandled, and Android's fallback arrives as the navigation key. Mapping them to
// digits unconditionally would turn numpad 4 into a "4" key press and Ctrl+numpad 4
// into a Ctrl+4 shortcut. Num Lock is the AMETA_NUM_LOCK_ON bit of the event's meta
// state. NUMPAD_ENTER is Enter in both states. THIS IS FROM AOSP's key character
// map, NOT YET CONFIRMED ON A DEVICE or with a keyboard that has a numpad; a
// vendor key map may differ.
//
// Layout: AKEYCODE_A..Z name the key's position in Android's key layout, not what a
// non-US layout prints on it. neui keys follow the layout on the other platforms
// (Win32 virtual keys, the web table's use of `key`), so a Ctrl+Z shortcut on a
// QWERTZ hardware keyboard is one place where this table may disagree with them.
// Not checked on a device; a platform layer that needs layout-correct letters
// would have to look at KeyEvent.getDisplayLabel().

namespace neui_detail
{

// AKEYCODE_* values (<android/keycodes.h>) of the non-modifier keys the table
// maps. The modifier keys are in modifier_keys.h (android_keycode). All fixed by
// the platform's ABI.
namespace android_keycode
{
  constexpr int32_t kHome        = 3;     // AKEYCODE_HOME   - the system button, NOT mapped
  constexpr int32_t kBack        = 4;     // AKEYCODE_BACK   - the system button, NOT mapped
  constexpr int32_t k0           = 7;     // AKEYCODE_0 .. AKEYCODE_9, contiguous
  constexpr int32_t k9           = 16;
  constexpr int32_t kDpadUp      = 19;
  constexpr int32_t kDpadDown    = 20;
  constexpr int32_t kDpadLeft    = 21;
  constexpr int32_t kDpadRight   = 22;
  constexpr int32_t kDpadCenter  = 23;
  constexpr int32_t kA           = 29;    // AKEYCODE_A .. AKEYCODE_Z, contiguous
  constexpr int32_t kZ           = 54;
  constexpr int32_t kTab         = 61;
  constexpr int32_t kSpace       = 62;
  constexpr int32_t kEnter       = 66;
  constexpr int32_t kDel         = 67;    // Android's name for Backspace
  constexpr int32_t kPageUp      = 92;
  constexpr int32_t kPageDown    = 93;
  constexpr int32_t kEscape      = 111;
  constexpr int32_t kForwardDel  = 112;   // the Delete key
  constexpr int32_t kMoveHome    = 122;   // the Home key of a keyboard
  constexpr int32_t kMoveEnd     = 123;
  constexpr int32_t kInsert      = 124;
  constexpr int32_t kF1          = 131;   // AKEYCODE_F1 .. AKEYCODE_F12, contiguous
  constexpr int32_t kF12         = 142;
  constexpr int32_t kNumpad0     = 144;   // AKEYCODE_NUMPAD_0 .. _9, contiguous
  constexpr int32_t kNumpad9     = 153;
  constexpr int32_t kNumpadEnter = 160;

  // The arithmetic below relies on each run being contiguous.
  static_assert(kZ - kA == 25 && k9 - k0 == 9 && kF12 - kF1 == 11 && kNumpad9 - kNumpad0 == 9,
                "AKEYCODE ranges are no longer the lengths the table assumes");
}

// AKEYCODE_* -> neui_key_t, 0 when neui has no key for it (see the list at the top).
// `meta_state` is the key event's KeyEvent.getMetaState() (the same bits as the
// other functions here); only the Num Lock bit matters, and only for the numpad's
// digits. Same argument order as android_modifiers_after_key: meta state first.
inline uint32_t android_key_to_neui(uint32_t meta_state, int32_t akeycode)
{
  namespace ak = android_keycode;

  // The modifier keys, as keys. Either side maps to one code.
  if (const uint32_t mod = android_keycode_to_modifier_key(akeycode)) return mod;

  if (akeycode >= ak::kA && akeycode <= ak::kZ)
    return NEUI_KEY_A + static_cast<uint32_t>(akeycode - ak::kA);
  if (akeycode >= ak::k0 && akeycode <= ak::k9)
    return NEUI_KEY_0 + static_cast<uint32_t>(akeycode - ak::k0);
  // The numpad's digits are the digits, as on the web (Linux maps only KP_Enter and
  // KP_Delete) - but only with Num Lock on; without it they are navigation keys the
  // system supplies when told the key is unhandled (see the top). The numpad's
  // other keys (+ - * / . = ( ) ,) have no neui code in either state; the dot is
  // 0 here with Num Lock off as well as on, and its fallback is Delete.
  if (akeycode >= ak::kNumpad0 && akeycode <= ak::kNumpad9)
    return (meta_state & android_input::kMetaNumLock)
             ? NEUI_KEY_0 + static_cast<uint32_t>(akeycode - ak::kNumpad0)
             : 0u;
  if (akeycode >= ak::kF1 && akeycode <= ak::kF12)
    return NEUI_KEY_F1 + static_cast<uint32_t>(akeycode - ak::kF1);

  switch (akeycode) {
    case ak::kDel:         return NEUI_KEY_BACK;
    case ak::kTab:         return NEUI_KEY_TAB;
    case ak::kEnter:
    case ak::kNumpadEnter:
    // The confirm key of a D-pad / remote / gamepad: Android's own views treat it
    // as Enter.
    case ak::kDpadCenter:  return NEUI_KEY_RETURN;
    case ak::kEscape:      return NEUI_KEY_ESCAPE;
    case ak::kSpace:       return NEUI_KEY_SPACE;
    case ak::kPageUp:      return NEUI_KEY_PAGEUP;
    case ak::kPageDown:    return NEUI_KEY_PAGEDOWN;
    case ak::kMoveEnd:     return NEUI_KEY_END;
    case ak::kMoveHome:    return NEUI_KEY_HOME;
    case ak::kDpadLeft:    return NEUI_KEY_LEFT;
    case ak::kDpadUp:      return NEUI_KEY_UP;
    case ak::kDpadRight:   return NEUI_KEY_RIGHT;
    case ak::kDpadDown:    return NEUI_KEY_DOWN;
    case ak::kInsert:      return NEUI_KEY_INSERT;
    case ak::kForwardDel:  return NEUI_KEY_DELETE;
    default:               return 0;
  }
}

// KeyEvent / MotionEvent meta state -> NEUI_KMOD_* (the KEYDOWN `modifiers`).
inline uint32_t android_kmod_from_meta(uint32_t meta_state)
{
  return kmod_from_android_meta(meta_state);
}

// The NEUI_KMOD_* state a key down / key up of `akeycode` (a modifier key or any
// other) leaves behind, given the meta state the event carries. Use it for the
// `modifiers` of every KEYDOWN / KEYUP: it is android_kmod_from_meta for a key
// that is not a modifier, and the state AFTER the change for one that is whichever
// way Android builds that meta state - see modifier_keys.h. A modifier's
// typematic repeat (repeat count above 0) is the caller's to drop.
inline uint32_t android_modifiers_after_key(uint32_t meta_state, int32_t akeycode,
                                            bool down)
{
  return android_kmod_after_modifier_key(meta_state, akeycode, down);
}

// NEUI_MK_* bits the host's mouse events carry in buttonmap. `touch_contact` is
// true while a finger / stylus tip is pressed on the glass (DOWN and MOVE of that
// contact; false for its UP / CANCEL, for a mouse, and for a hovering tool): a
// bare touch has no button bit of its own and is the primary button here.
inline uint32_t android_buttonmap(uint32_t button_state, uint32_t meta_state,
                                  bool touch_contact)
{
  return mk_from_android(button_state, meta_state, touch_contact);
}

// Whether a codepoint from KeyEvent.getUnicodeChar() should fire KEYCHAR: not a
// control character (Ctrl+letter comes back as 0x01..0x1A), not DEL, and not the
// dead-key marker. A dead key (KeyCharacterMap.COMBINING_ACCENT, bit 31) returns
// its accent with that bit set and types nothing yet, so a value above the Unicode
// range is no character. Whether the primary modifier is held (a shortcut, not
// text) is the caller's to check, as on every platform.
inline bool android_is_printable_codepoint(uint32_t cp)
{
  if (cp < 0x20)     return false;
  if (cp == 0x7F)    return false;   // DEL
  if (cp > 0x10FFFF) return false;   // COMBINING_ACCENT flag, or garbage
  return true;
}

#if defined(__ANDROID__)

// Everything above that hard-codes a platform constant is the NDK's own. Checked
// here, where <android/input.h> / <android/keycodes.h> are on hand. Every raw value
// the portable cores decode (mouse_modifiers.h, modifier_keys.h) and every one the
// table maps is covered.
#define NEUI_ASSERT_ANDROID_VALUE(ndk, ours) \
  static_assert(static_cast<int64_t>(ndk) == static_cast<int64_t>(ours), \
                #ndk " no longer matches the value hosts/shared uses")

// MotionEvent button state.
NEUI_ASSERT_ANDROID_VALUE(AMOTION_EVENT_BUTTON_PRIMARY,          android_input::kButtonPrimary);
NEUI_ASSERT_ANDROID_VALUE(AMOTION_EVENT_BUTTON_SECONDARY,        android_input::kButtonSecondary);
NEUI_ASSERT_ANDROID_VALUE(AMOTION_EVENT_BUTTON_TERTIARY,         android_input::kButtonTertiary);
NEUI_ASSERT_ANDROID_VALUE(AMOTION_EVENT_BUTTON_BACK,             android_input::kButtonBack);
NEUI_ASSERT_ANDROID_VALUE(AMOTION_EVENT_BUTTON_FORWARD,          android_input::kButtonForward);
NEUI_ASSERT_ANDROID_VALUE(AMOTION_EVENT_BUTTON_STYLUS_PRIMARY,   android_input::kButtonStylusPrimary);
NEUI_ASSERT_ANDROID_VALUE(AMOTION_EVENT_BUTTON_STYLUS_SECONDARY, android_input::kButtonStylusSecondary);

// Meta state.
NEUI_ASSERT_ANDROID_VALUE(AMETA_SHIFT_ON,        android_input::kMetaShift);
NEUI_ASSERT_ANDROID_VALUE(AMETA_SHIFT_LEFT_ON,   android_input::kMetaShiftLeft);
NEUI_ASSERT_ANDROID_VALUE(AMETA_SHIFT_RIGHT_ON,  android_input::kMetaShiftRight);
NEUI_ASSERT_ANDROID_VALUE(AMETA_CTRL_ON,         android_input::kMetaCtrl);
NEUI_ASSERT_ANDROID_VALUE(AMETA_CTRL_LEFT_ON,    android_input::kMetaCtrlLeft);
NEUI_ASSERT_ANDROID_VALUE(AMETA_CTRL_RIGHT_ON,   android_input::kMetaCtrlRight);
NEUI_ASSERT_ANDROID_VALUE(AMETA_ALT_ON,          android_input::kMetaAlt);
NEUI_ASSERT_ANDROID_VALUE(AMETA_ALT_LEFT_ON,     android_input::kMetaAltLeft);
NEUI_ASSERT_ANDROID_VALUE(AMETA_ALT_RIGHT_ON,    android_input::kMetaAltRight);
NEUI_ASSERT_ANDROID_VALUE(AMETA_META_ON,         android_input::kMetaMeta);
NEUI_ASSERT_ANDROID_VALUE(AMETA_META_LEFT_ON,    android_input::kMetaMetaLeft);
NEUI_ASSERT_ANDROID_VALUE(AMETA_META_RIGHT_ON,   android_input::kMetaMetaRight);
NEUI_ASSERT_ANDROID_VALUE(AMETA_NUM_LOCK_ON,     android_input::kMetaNumLock);

// The modifier key codes (modifier_keys.h).
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_ALT_LEFT,    android_keycode::kAltLeft);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_ALT_RIGHT,   android_keycode::kAltRight);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_SHIFT_LEFT,  android_keycode::kShiftLeft);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_SHIFT_RIGHT, android_keycode::kShiftRight);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_CTRL_LEFT,   android_keycode::kCtrlLeft);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_CTRL_RIGHT,  android_keycode::kCtrlRight);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_META_LEFT,   android_keycode::kMetaLeft);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_META_RIGHT,  android_keycode::kMetaRight);

// The table. For each contiguous run the two ends are checked here and the run's
// length where the constants are defined, so every key in between is covered too.
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_HOME,          android_keycode::kHome);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_BACK,          android_keycode::kBack);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_0,             android_keycode::k0);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_9,             android_keycode::k9);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_DPAD_UP,       android_keycode::kDpadUp);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_DPAD_DOWN,     android_keycode::kDpadDown);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_DPAD_LEFT,     android_keycode::kDpadLeft);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_DPAD_RIGHT,    android_keycode::kDpadRight);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_DPAD_CENTER,   android_keycode::kDpadCenter);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_A,             android_keycode::kA);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_Z,             android_keycode::kZ);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_TAB,           android_keycode::kTab);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_SPACE,         android_keycode::kSpace);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_ENTER,         android_keycode::kEnter);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_DEL,           android_keycode::kDel);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_PAGE_UP,       android_keycode::kPageUp);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_PAGE_DOWN,     android_keycode::kPageDown);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_ESCAPE,        android_keycode::kEscape);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_FORWARD_DEL,   android_keycode::kForwardDel);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_MOVE_HOME,     android_keycode::kMoveHome);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_MOVE_END,      android_keycode::kMoveEnd);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_INSERT,        android_keycode::kInsert);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_F1,            android_keycode::kF1);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_F12,           android_keycode::kF12);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_NUMPAD_0,      android_keycode::kNumpad0);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_NUMPAD_9,      android_keycode::kNumpad9);
NEUI_ASSERT_ANDROID_VALUE(AKEYCODE_NUMPAD_ENTER,  android_keycode::kNumpadEnter);

// The runs are contiguous in the NDK, not just in our constants.
static_assert(AKEYCODE_Z - AKEYCODE_A == 25 && AKEYCODE_9 - AKEYCODE_0 == 9
              && AKEYCODE_F12 - AKEYCODE_F1 == 11 && AKEYCODE_NUMPAD_9 - AKEYCODE_NUMPAD_0 == 9,
              "an AKEYCODE run is no longer contiguous");

#undef NEUI_ASSERT_ANDROID_VALUE

#endif // __ANDROID__

} // namespace neui_detail
