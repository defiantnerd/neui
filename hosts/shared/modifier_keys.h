#pragma once

#include <cstdint>

#include <neui/d/keys.h>

#include "mouse_modifiers.h"

// The modifier keys AS KEYS: NEUI_KEY_SHIFT / _CONTROL / _ALT / _COMMAND
// (<neui/d/keys.h>), delivered as NEUI_EVENT_KEYDOWN / NEUI_EVENT_KEYUP when a
// modifier is pressed or released on its own.
//
// Like mouse_modifiers.h this is the portable, Tier-1 tested core of the
// platform translations (Win32, X11, macOS, Android), written over plain integers
// so the one machine that builds the suite covers all of them. The OS-header-
// specific wrappers live in hosts/shared/{win32/keys_win32.h,macos/keys_macos.h,
// linux/keys_linux.h,android/keys_android.h}, which static_assert that the raw
// constants below are the SDKs' own.
//
// THE CONTRACT every platform layer implements with these:
//   - one KEYDOWN when a modifier goes down, one KEYUP when it comes up; a held
//     modifier does NOT repeat (Win32's typematic WM_KEYDOWN is filtered out);
//   - the left and right key of a kind share one code;
//   - `modifiers` is the NEUI_KMOD_* state AFTER the change, so the KEYDOWN of
//     Shift already carries NEUI_KMOD_SHIFT and its KEYUP no longer does;
//   - never a KEYCHAR - a modifier produces no text.

namespace neui_detail
{
  // ---- Win32 ---------------------------------------------------------------

  // VK_* of the modifier keys. The generic ones (SHIFT / CONTROL / MENU) are what
  // WM_KEYDOWN reports; the left / right variants are folded in as well so a
  // synthesized or driver-specific message cannot slip past as an unknown key.
  // Returns 0 for any other virtual key.
  inline uint32_t vk_to_modifier_key(uint32_t vk)
  {
    switch (vk) {
      case 0x10: case 0xA0: case 0xA1: return NEUI_KEY_SHIFT;     // VK_SHIFT, VK_LSHIFT, VK_RSHIFT
      case 0x11: case 0xA2: case 0xA3: return NEUI_KEY_CONTROL;   // VK_CONTROL, VK_LCONTROL, VK_RCONTROL
      case 0x12: case 0xA4: case 0xA5: return NEUI_KEY_ALT;       // VK_MENU, VK_LMENU, VK_RMENU
      case 0x5B: case 0x5C:            return NEUI_KEY_COMMAND;   // VK_LWIN, VK_RWIN
      default:                         return 0;
    }
  }

  // ---- X11 -----------------------------------------------------------------

  // KeySym values (<X11/keysymdef.h>); keys_linux.h static_asserts them.
  namespace x11_keysym
  {
    constexpr unsigned long kShiftL   = 0xffe1;
    constexpr unsigned long kShiftR   = 0xffe2;
    constexpr unsigned long kControlL = 0xffe3;
    constexpr unsigned long kControlR = 0xffe4;
    constexpr unsigned long kMetaL    = 0xffe7;
    constexpr unsigned long kMetaR    = 0xffe8;
    constexpr unsigned long kAltL     = 0xffe9;
    constexpr unsigned long kAltR     = 0xffea;
    constexpr unsigned long kSuperL   = 0xffeb;
    constexpr unsigned long kSuperR   = 0xffec;
  }

  // The modifier keysyms. Alt and Meta are one kind here (both are Mod1, which is
  // what NEUI_MK_ALT / NEUI_KMOD_ALT read). Lock keys, AltGr (ISO_Level3_Shift)
  // and Hyper are not modifiers neui reports. Returns 0 for any other keysym.
  inline uint32_t x11_keysym_to_modifier_key(unsigned long ks)
  {
    switch (ks) {
      case x11_keysym::kShiftL:   case x11_keysym::kShiftR:   return NEUI_KEY_SHIFT;
      case x11_keysym::kControlL: case x11_keysym::kControlR: return NEUI_KEY_CONTROL;
      case x11_keysym::kAltL:     case x11_keysym::kAltR:
      case x11_keysym::kMetaL:    case x11_keysym::kMetaR:    return NEUI_KEY_ALT;
      case x11_keysym::kSuperL:   case x11_keysym::kSuperR:   return NEUI_KEY_COMMAND;
      default:                                                return 0;
    }
  }

  // ---- macOS ---------------------------------------------------------------

  // One modifier that changed between two flagsChanged: events.
  struct ModifierKeyChange
  {
    uint32_t keycode;   // NEUI_KEY_SHIFT / _CONTROL / _ALT / _COMMAND
    bool     down;      // true = pressed, false = released
  };

  // The modifier keys whose state differs between two NSEventModifierFlags
  // values, in a fixed order (Shift, Control, Option, Command). AppKit reports a
  // modifier as one flag however many physical keys of that kind are down, so
  // releasing the left Shift while the right one is still held changes nothing
  // and yields no entry. Caps Lock, Fn and the device-dependent bits are not in
  // the four flags this looks at. Returns how many entries of `out` were filled.
  inline int mac_modifier_key_changes(uint64_t prev_flags, uint64_t next_flags,
                                      ModifierKeyChange out[4])
  {
    struct Row { uint64_t flag; uint32_t key; };
    static const Row rows[4] = {
      { ns_input::kShift,   NEUI_KEY_SHIFT   },
      { ns_input::kControl, NEUI_KEY_CONTROL },
      { ns_input::kOption,  NEUI_KEY_ALT     },
      { ns_input::kCommand, NEUI_KEY_COMMAND },
    };
    int n = 0;
    for (const Row& r : rows) {
      const bool was = (prev_flags & r.flag) != 0;
      const bool is  = (next_flags & r.flag) != 0;
      if (was != is) out[n++] = { r.key, is };
    }
    return n;
  }

  // ---- Android -------------------------------------------------------------

  // AKEYCODE_* of the modifier keys (<android/keycodes.h>); keys_android.h
  // static_asserts them. Android has a code per side and no generic one.
  namespace android_keycode
  {
    constexpr int32_t kAltLeft    = 57;    // AKEYCODE_ALT_LEFT
    constexpr int32_t kAltRight   = 58;    // AKEYCODE_ALT_RIGHT
    constexpr int32_t kShiftLeft  = 59;    // AKEYCODE_SHIFT_LEFT
    constexpr int32_t kShiftRight = 60;    // AKEYCODE_SHIFT_RIGHT
    constexpr int32_t kCtrlLeft   = 113;   // AKEYCODE_CTRL_LEFT
    constexpr int32_t kCtrlRight  = 114;   // AKEYCODE_CTRL_RIGHT
    constexpr int32_t kMetaLeft   = 117;   // AKEYCODE_META_LEFT
    constexpr int32_t kMetaRight  = 118;   // AKEYCODE_META_RIGHT
  }

  // The modifier key codes, either side one code. Not modifiers neui reports: Caps
  // / Num / Scroll Lock, SYM, FUNCTION (Fn). Returns 0 for any other key code.
  inline uint32_t android_keycode_to_modifier_key(int32_t akeycode)
  {
    switch (akeycode) {
      case android_keycode::kShiftLeft: case android_keycode::kShiftRight: return NEUI_KEY_SHIFT;
      case android_keycode::kCtrlLeft:  case android_keycode::kCtrlRight:  return NEUI_KEY_CONTROL;
      case android_keycode::kAltLeft:   case android_keycode::kAltRight:   return NEUI_KEY_ALT;
      case android_keycode::kMetaLeft:  case android_keycode::kMetaRight:  return NEUI_KEY_COMMAND;
      default:                                                             return 0;
    }
  }

  // ---- NEUI_KMOD_* state after a modifier key changed ------------------------

  // The NEUI_KMOD_* bit a modifier KEY sets. KMOD_CTRL is the platform's PRIMARY
  // modifier, so the physical Control key and the Command / Windows / Super key
  // trade places between macOS and the other two - the table next to NEUI_MK_*
  // in <neui/d/events.h>. 0 for a key that is not a modifier.
  inline uint32_t kmod_bit_for_modifier_key(uint32_t neui_key, bool mac)
  {
    switch (neui_key) {
      case NEUI_KEY_SHIFT:   return NEUI_KMOD_SHIFT;
      case NEUI_KEY_ALT:     return NEUI_KMOD_ALT;
      case NEUI_KEY_CONTROL: return mac ? NEUI_KMOD_META : NEUI_KMOD_CTRL;
      case NEUI_KEY_COMMAND: return mac ? NEUI_KMOD_CTRL : NEUI_KMOD_META;
      default:               return 0;
    }
  }

  // `kmod` is the modifier state an OS reports WITH a key event. X11 reports the
  // state from BEFORE the event (a Shift press arrives with the Shift bit still
  // clear; its release with the bit still set), whereas the contract above wants
  // the state after. Apply the change of the key itself.
  inline uint32_t kmod_after_modifier_key(uint32_t kmod, uint32_t neui_key,
                                          bool down, bool mac)
  {
    const uint32_t bit = kmod_bit_for_modifier_key(neui_key, mac);
    return down ? (kmod | bit) : (kmod & ~bit);
  }

  // ---- NEUI_KMOD_* from an Android meta state --------------------------------

  // KeyEvent / MotionEvent meta state -> NEUI_KMOD_*. Android has no primary-
  // modifier swap: Control is the primary modifier (NEUI_KMOD_CTRL) and the Meta
  // key (Windows / Search) the secondary one (NEUI_KMOD_META), as on Windows and
  // Linux. Shift, Alt and Ctrl count with either spelling (generic bit or a side
  // bit); SYM, FUNCTION and the lock states are ignored.
  inline uint32_t kmod_from_android_meta(uint32_t meta_state)
  {
    uint32_t m = 0;
    if (meta_state & android_input::kAnyShift) m |= NEUI_KMOD_SHIFT;
    if (meta_state & android_input::kAnyCtrl)  m |= NEUI_KMOD_CTRL;
    if (meta_state & android_input::kAnyAlt)   m |= NEUI_KMOD_ALT;
    if (meta_state & android_input::kAnyMeta)  m |= NEUI_KMOD_META;
    return m;
  }

  // The NEUI_KMOD_* state a key down / key up of `akeycode` leaves behind, from
  // the meta state that event carries - the contract at the top wants the state
  // AFTER the change.
  //
  // ASSUMPTION, NOT YET CONFIRMED ON A DEVICE: Android builds a key event's meta
  // state with the key's own change already applied (the DOWN of Shift Left has
  // AMETA_SHIFT_ON | AMETA_SHIFT_LEFT_ON, its UP no longer has them). The NDK says
  // only "the meta key state". This function does NOT depend on it: the change of
  // the key itself is applied on top (as kmod_after_modifier_key does for X11,
  // whose state is from BEFORE the event), which is idempotent, so both readings
  // give the same answer. One refinement over the X11 path: a side bit of the
  // OTHER key of the same kind keeps the modifier held when this side is
  // released - Shift Left up with Shift Right still down stays NEUI_KMOD_SHIFT.
  // A key code that is not a modifier is no change at all.
  //
  // The caller must still drop the typematic repeat of a held modifier (a key
  // event whose repeat count is above 0): the contract is one KEYDOWN per press.
  inline uint32_t android_kmod_after_modifier_key(uint32_t meta_state, int32_t akeycode,
                                                  bool down)
  {
    const uint32_t kmod = kmod_from_android_meta(meta_state);
    const uint32_t key  = android_keycode_to_modifier_key(akeycode);
    if (!key) return kmod;

    uint32_t other_side = 0;   // the side bit of the opposite key of this kind
    switch (akeycode) {
      case android_keycode::kShiftLeft:  other_side = android_input::kMetaShiftRight; break;
      case android_keycode::kShiftRight: other_side = android_input::kMetaShiftLeft;  break;
      case android_keycode::kCtrlLeft:   other_side = android_input::kMetaCtrlRight;  break;
      case android_keycode::kCtrlRight:  other_side = android_input::kMetaCtrlLeft;   break;
      case android_keycode::kAltLeft:    other_side = android_input::kMetaAltRight;   break;
      case android_keycode::kAltRight:   other_side = android_input::kMetaAltLeft;    break;
      case android_keycode::kMetaLeft:   other_side = android_input::kMetaMetaRight;  break;
      case android_keycode::kMetaRight:  other_side = android_input::kMetaMetaLeft;   break;
      default: break;
    }
    const uint32_t after = kmod_after_modifier_key(kmod, key, down, /*mac=*/false);
    if (!down && (meta_state & other_side))
      return after | kmod_bit_for_modifier_key(key, /*mac=*/false);
    return after;
  }
}
