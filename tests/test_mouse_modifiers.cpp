// Tier-1 coverage for the portable cores of the input-modifier translations:
//   hosts/shared/mouse_modifiers.h - OS state -> NEUI_MK_* (buttonmap)
//   hosts/shared/modifier_keys.h   - the modifier keys as NEUI_KEY_* KEYDOWN /
//                                    KEYUP, and the NEUI_KMOD_* state after one
//
// These exist as plain functions over integers precisely so this machine can test
// all four platforms' decoding: the Win32 / X11 / AppKit / Android wrappers around
// them (hosts/shared/{win32,linux,macos,android}/keys_*.h) only read the live OS
// state, and static_assert that the raw constants used here are the SDK's own. The
// tests below therefore use the OS's numeric values directly (MK_XBUTTON1 =
// 0x0020, ShiftMask = 1, NSEventModifierFlagCommand = 1 << 20, AMETA_CTRL_ON =
// 0x1000 ...), written out.

#include "neui_test.h"

#include "mouse_modifiers.h"
#include "modifier_keys.h"

using namespace neui_detail;

// ---------------------------------------------------------------------------
// The bit values themselves
// ---------------------------------------------------------------------------

TEST_CASE("NEUI_MK_*: Command sits above every Win32 MK_* bit, Alt where OLE has it")
{
  // MK_XBUTTON2 is the highest Win32 mouse-message key-state bit.
  const uint32_t win32_highest = 0x0040;
  CHECK((uint32_t)NEUI_MK_COMMAND > win32_highest);
  CHECK_EQ((uint32_t)NEUI_MK_COMMAND, 0x0080u);
  CHECK_EQ((uint32_t)NEUI_MK_ALT, 0x0020u);

  // All seven are distinct single bits.
  const uint32_t all[] = { NEUI_MK_LBUTTON, NEUI_MK_RBUTTON, NEUI_MK_SHIFT,
                           NEUI_MK_CONTROL, NEUI_MK_MBUTTON, NEUI_MK_ALT,
                           NEUI_MK_COMMAND };
  uint32_t seen = 0;
  for (uint32_t b : all) {
    CHECK_EQ(b & (b - 1), 0u);       // exactly one bit
    CHECK_EQ(seen & b, 0u);          // not used twice
    seen |= b;
  }
}

// ---------------------------------------------------------------------------
// Win32
// ---------------------------------------------------------------------------

TEST_CASE("mk_from_win32: buttons and Shift / Control pass through")
{
  CHECK_EQ(mk_from_win32(0x0001, false, false), (uint32_t)NEUI_MK_LBUTTON);
  CHECK_EQ(mk_from_win32(0x0002, false, false), (uint32_t)NEUI_MK_RBUTTON);
  CHECK_EQ(mk_from_win32(0x0004, false, false), (uint32_t)NEUI_MK_SHIFT);
  CHECK_EQ(mk_from_win32(0x0008, false, false), (uint32_t)NEUI_MK_CONTROL);
  CHECK_EQ(mk_from_win32(0x0010, false, false), (uint32_t)NEUI_MK_MBUTTON);
  CHECK_EQ(mk_from_win32(0x0001 | 0x0004 | 0x0008, false, false),
           (uint32_t)(NEUI_MK_LBUTTON | NEUI_MK_SHIFT | NEUI_MK_CONTROL));
}

TEST_CASE("mk_from_win32: the side buttons are masked, so XBUTTON1 is not a phantom Alt")
{
  const uint32_t MK_XBUTTON1 = 0x0020, MK_XBUTTON2 = 0x0040;
  CHECK_EQ(mk_from_win32(MK_XBUTTON1, false, false), 0u);
  CHECK_EQ(mk_from_win32(MK_XBUTTON2, false, false), 0u);
  CHECK_EQ(mk_from_win32(MK_XBUTTON1 | MK_XBUTTON2 | 0x0001, false, false),
           (uint32_t)NEUI_MK_LBUTTON);
  // Garbage in the high word (a wheel message's delta, if a caller forgot
  // GET_KEYSTATE_WPARAM) must not leak in either.
  CHECK_EQ(mk_from_win32(0x78000000u | 0x0004, false, false),
           (uint32_t)NEUI_MK_SHIFT);
}

TEST_CASE("mk_from_win32: Alt and the Windows key come from the live state, not the message")
{
  CHECK_EQ(mk_from_win32(0, true, false), (uint32_t)NEUI_MK_ALT);
  CHECK_EQ(mk_from_win32(0, false, true), (uint32_t)NEUI_MK_COMMAND);
  CHECK_EQ(mk_from_win32(0x0004 | 0x0010, true, true),
           (uint32_t)(NEUI_MK_SHIFT | NEUI_MK_MBUTTON | NEUI_MK_ALT | NEUI_MK_COMMAND));
  // And a side button next to a held Alt still reports exactly one Alt bit.
  CHECK_EQ(mk_from_win32(0x0020, true, false), (uint32_t)NEUI_MK_ALT);
}

TEST_CASE("mk_from_win32_ole: grfKeyState's 0x0020 IS Alt (MK_ALT), unlike a mouse message's")
{
  CHECK_EQ(mk_from_win32_ole(0x0020, false), (uint32_t)NEUI_MK_ALT);
  CHECK_EQ(mk_from_win32_ole(0x0001 | 0x0008 | 0x0020, false),
           (uint32_t)(NEUI_MK_LBUTTON | NEUI_MK_CONTROL | NEUI_MK_ALT));
  CHECK_EQ(mk_from_win32_ole(0, true), (uint32_t)NEUI_MK_COMMAND);
  // Nothing else is let through: 0x0040 is not an OLE key-state bit.
  CHECK_EQ(mk_from_win32_ole(0x0040 | 0x0080 | 0xFF00, false), 0u);
}

// ---------------------------------------------------------------------------
// X11
// ---------------------------------------------------------------------------

TEST_CASE("mk_from_x11: buttons, Shift, Control, Alt (Mod1), Command (Mod4)")
{
  // The X protocol's values: ShiftMask 1<<0, LockMask 1<<1, ControlMask 1<<2,
  // Mod1Mask 1<<3, Mod2Mask 1<<4 (NumLock), Mod4Mask 1<<6, Button1Mask 1<<8,
  // Button2Mask 1<<9, Button3Mask 1<<10.
  CHECK_EQ(mk_from_x11(1u << 0), (uint32_t)NEUI_MK_SHIFT);
  CHECK_EQ(mk_from_x11(1u << 2), (uint32_t)NEUI_MK_CONTROL);
  CHECK_EQ(mk_from_x11(1u << 3), (uint32_t)NEUI_MK_ALT);
  CHECK_EQ(mk_from_x11(1u << 6), (uint32_t)NEUI_MK_COMMAND);
  CHECK_EQ(mk_from_x11(1u << 8), (uint32_t)NEUI_MK_LBUTTON);
  CHECK_EQ(mk_from_x11(1u << 9), (uint32_t)NEUI_MK_MBUTTON);
  CHECK_EQ(mk_from_x11(1u << 10), (uint32_t)NEUI_MK_RBUTTON);   // X button 3 = right
  CHECK_EQ(mk_from_x11((1u << 3) | (1u << 6) | (1u << 8)),
           (uint32_t)(NEUI_MK_ALT | NEUI_MK_COMMAND | NEUI_MK_LBUTTON));
}

TEST_CASE("mk_from_x11: Caps Lock, NumLock and the other modifiers are ignored")
{
  const uint32_t lock = 1u << 1, mod2 = 1u << 4, mod3 = 1u << 5, mod5 = 1u << 7;
  CHECK_EQ(mk_from_x11(lock | mod2 | mod3 | mod5), 0u);
  // ...also with the real modifiers present: NumLock is nearly always on.
  CHECK_EQ(mk_from_x11(mod2 | (1u << 3)), (uint32_t)NEUI_MK_ALT);
  // Button4Mask / Button5Mask (1<<11, 1<<12) are the wheel's, not buttons here.
  CHECK_EQ(mk_from_x11((1u << 11) | (1u << 12)), 0u);
}

// ---------------------------------------------------------------------------
// macOS
// ---------------------------------------------------------------------------

namespace {
  // NSEventModifierFlag* values as AppKit defines them.
  constexpr uint64_t kShift = 1ull << 17, kControl = 1ull << 18,
                     kOption = 1ull << 19, kCommand = 1ull << 20;
  constexpr uint64_t kCapsLock = 1ull << 16, kFunction = 1ull << 23;
}

TEST_CASE("mk_from_mac: Option is Alt, Command is Command, Control is the physical Control")
{
  CHECK_EQ(mk_from_mac(0, kShift),   (uint32_t)NEUI_MK_SHIFT);
  CHECK_EQ(mk_from_mac(0, kControl), (uint32_t)NEUI_MK_CONTROL);
  CHECK_EQ(mk_from_mac(0, kOption),  (uint32_t)NEUI_MK_ALT);
  CHECK_EQ(mk_from_mac(0, kCommand), (uint32_t)NEUI_MK_COMMAND);
  CHECK_EQ(mk_from_mac(0, kOption | kCommand),
           (uint32_t)(NEUI_MK_ALT | NEUI_MK_COMMAND));
  // Cmd does NOT show up as Control, which is where NEUI_KMOD_CTRL differs.
  CHECK_EQ(mk_from_mac(0, kCommand) & NEUI_MK_CONTROL, 0u);
}

TEST_CASE("mk_from_mac: pressed buttons, and Caps Lock / Fn are not reported")
{
  CHECK_EQ(mk_from_mac(0x1, 0), (uint32_t)NEUI_MK_LBUTTON);
  CHECK_EQ(mk_from_mac(0x2, 0), (uint32_t)NEUI_MK_RBUTTON);
  CHECK_EQ(mk_from_mac(0x3, kOption),
           (uint32_t)(NEUI_MK_LBUTTON | NEUI_MK_RBUTTON | NEUI_MK_ALT));
  CHECK_EQ(mk_from_mac(0, kCapsLock | kFunction), 0u);
  // Device-dependent low bits of the flags word (NX_DEVICELSHIFTKEYMASK ...) are
  // not modifiers on their own.
  CHECK_EQ(mk_from_mac(0, 0x0000FFFFull), 0u);
}

// ---------------------------------------------------------------------------
// Android
// ---------------------------------------------------------------------------

namespace {
  // MotionEvent button state and meta state as the platform defines them
  // (AMOTION_EVENT_BUTTON_*, AMETA_*), written out.
  constexpr uint32_t kBtnPrimary = 1u << 0, kBtnSecondary = 1u << 1, kBtnTertiary = 1u << 2,
                     kBtnBack = 1u << 3, kBtnForward = 1u << 4,
                     kBtnStylusPrimary = 1u << 5, kBtnStylusSecondary = 1u << 6;
  constexpr uint32_t kMetaShift = 0x01, kMetaAlt = 0x02, kMetaSym = 0x04, kMetaFunction = 0x08,
                     kMetaAltLeft = 0x10, kMetaAltRight = 0x20, kMetaShiftLeft = 0x40,
                     kMetaShiftRight = 0x80, kMetaCtrl = 0x1000, kMetaCtrlLeft = 0x2000,
                     kMetaCtrlRight = 0x4000, kMetaMeta = 0x10000, kMetaMetaLeft = 0x20000,
                     kMetaMetaRight = 0x40000, kMetaCapsLock = 0x100000,
                     kMetaNumLock = 0x200000, kMetaScrollLock = 0x400000;
}

TEST_CASE("mk_from_android: the mouse buttons")
{
  CHECK_EQ(mk_from_android(kBtnPrimary,   0, false), (uint32_t)NEUI_MK_LBUTTON);
  CHECK_EQ(mk_from_android(kBtnSecondary, 0, false), (uint32_t)NEUI_MK_RBUTTON);
  CHECK_EQ(mk_from_android(kBtnTertiary,  0, false), (uint32_t)NEUI_MK_MBUTTON);
  CHECK_EQ(mk_from_android(kBtnPrimary | kBtnSecondary | kBtnTertiary, 0, false),
           (uint32_t)(NEUI_MK_LBUTTON | NEUI_MK_RBUTTON | NEUI_MK_MBUTTON));
  CHECK_EQ(mk_from_android(0, 0, false), 0u);   // a hovering mouse
}

TEST_CASE("mk_from_android: Back / Forward are dropped, like Win32's side buttons")
{
  CHECK_EQ(mk_from_android(kBtnBack, 0, false), 0u);
  CHECK_EQ(mk_from_android(kBtnForward, 0, false), 0u);
  CHECK_EQ(mk_from_android(kBtnBack | kBtnForward | kBtnPrimary, 0, false),
           (uint32_t)NEUI_MK_LBUTTON);
  // Bits above the seven defined ones must not leak in.
  CHECK_EQ(mk_from_android(0xFFFFFF80u, 0, false), 0u);
}

TEST_CASE("mk_from_android: the stylus barrel button is a right click")
{
  CHECK_EQ(mk_from_android(kBtnStylusPrimary, 0, false), (uint32_t)NEUI_MK_RBUTTON);
  // The platform may report it together with BUTTON_SECONDARY: still one right button.
  CHECK_EQ(mk_from_android(kBtnStylusPrimary | kBtnSecondary, 0, false),
           (uint32_t)NEUI_MK_RBUTTON);
  // The second stylus button has no neui meaning of its own: middle.
  CHECK_EQ(mk_from_android(kBtnStylusSecondary, 0, false), (uint32_t)NEUI_MK_MBUTTON);
  CHECK_EQ(mk_from_android(kBtnStylusPrimary | kBtnStylusSecondary, 0, false),
           (uint32_t)(NEUI_MK_RBUTTON | NEUI_MK_MBUTTON));
}

TEST_CASE("mk_from_android: a touch contact has no button bit and reads as the left button")
{
  // A finger on the glass: BUTTON_PRIMARY is NOT set for simple touches.
  CHECK_EQ(mk_from_android(0, 0, true),  (uint32_t)NEUI_MK_LBUTTON);
  // The contact ending (UP / CANCEL), or a tool that is only hovering: nothing held.
  CHECK_EQ(mk_from_android(0, 0, false), 0u);
  // Contact plus the primary bit is still one left button.
  CHECK_EQ(mk_from_android(kBtnPrimary, 0, true), (uint32_t)NEUI_MK_LBUTTON);
  // A stylus tip with its barrel button down is the right click, not a left one on top.
  CHECK_EQ(mk_from_android(kBtnStylusPrimary, 0, true), (uint32_t)NEUI_MK_RBUTTON);
  CHECK_EQ(mk_from_android(kBtnSecondary, 0, true),     (uint32_t)NEUI_MK_RBUTTON);
  CHECK_EQ(mk_from_android(kBtnStylusSecondary, 0, true), (uint32_t)NEUI_MK_MBUTTON);
  // Back / Forward do not turn a contact into something else.
  CHECK_EQ(mk_from_android(kBtnBack, 0, true), (uint32_t)NEUI_MK_LBUTTON);
  // A touch with a hardware modifier held (an Android tablet with a keyboard).
  CHECK_EQ(mk_from_android(0, kMetaShift, true),
           (uint32_t)(NEUI_MK_LBUTTON | NEUI_MK_SHIFT));
}

TEST_CASE("mk_from_android: Shift, Control, Alt and Meta map to the physical keys")
{
  CHECK_EQ(mk_from_android(0, kMetaShift, false), (uint32_t)NEUI_MK_SHIFT);
  CHECK_EQ(mk_from_android(0, kMetaCtrl,  false), (uint32_t)NEUI_MK_CONTROL);
  CHECK_EQ(mk_from_android(0, kMetaAlt,   false), (uint32_t)NEUI_MK_ALT);
  CHECK_EQ(mk_from_android(0, kMetaMeta,  false), (uint32_t)NEUI_MK_COMMAND);
  CHECK_EQ(mk_from_android(0, kMetaShift | kMetaCtrl | kMetaAlt | kMetaMeta, false),
           (uint32_t)(NEUI_MK_SHIFT | NEUI_MK_CONTROL | NEUI_MK_ALT | NEUI_MK_COMMAND));
  // Meta is not Control, and Control is not Command: the MK_* bits are physical.
  CHECK_EQ(mk_from_android(0, kMetaMeta, false) & NEUI_MK_CONTROL, 0u);
  CHECK_EQ(mk_from_android(0, kMetaCtrl, false) & NEUI_MK_COMMAND, 0u);
}

TEST_CASE("mk_from_android: either spelling of a modifier counts, left or right")
{
  // The platform sets the generic bit with a side bit, but a synthesized event
  // may carry only a side bit: both read as the modifier.
  CHECK_EQ(mk_from_android(0, kMetaShiftLeft,  false), (uint32_t)NEUI_MK_SHIFT);
  CHECK_EQ(mk_from_android(0, kMetaShiftRight, false), (uint32_t)NEUI_MK_SHIFT);
  CHECK_EQ(mk_from_android(0, kMetaCtrlLeft,   false), (uint32_t)NEUI_MK_CONTROL);
  CHECK_EQ(mk_from_android(0, kMetaCtrlRight,  false), (uint32_t)NEUI_MK_CONTROL);
  CHECK_EQ(mk_from_android(0, kMetaAltLeft,    false), (uint32_t)NEUI_MK_ALT);
  CHECK_EQ(mk_from_android(0, kMetaAltRight,   false), (uint32_t)NEUI_MK_ALT);
  CHECK_EQ(mk_from_android(0, kMetaMetaLeft,   false), (uint32_t)NEUI_MK_COMMAND);
  CHECK_EQ(mk_from_android(0, kMetaMetaRight,  false), (uint32_t)NEUI_MK_COMMAND);
  // Both sides plus the generic bit is still one bit of each.
  CHECK_EQ(mk_from_android(0, kMetaShift | kMetaShiftLeft | kMetaShiftRight, false),
           (uint32_t)NEUI_MK_SHIFT);
}

TEST_CASE("mk_from_android: SYM, Fn and the lock states are not reported")
{
  CHECK_EQ(mk_from_android(0, kMetaSym | kMetaFunction, false), 0u);
  CHECK_EQ(mk_from_android(0, kMetaCapsLock | kMetaNumLock | kMetaScrollLock, false), 0u);
  // ...also with the real modifiers present: NumLock is nearly always on.
  CHECK_EQ(mk_from_android(0, kMetaNumLock | kMetaAlt, false), (uint32_t)NEUI_MK_ALT);
}

TEST_CASE("mk_from_android: buttons and modifiers combine")
{
  CHECK_EQ(mk_from_android(kBtnPrimary, kMetaShift | kMetaAlt, false),
           (uint32_t)(NEUI_MK_LBUTTON | NEUI_MK_SHIFT | NEUI_MK_ALT));
  CHECK_EQ(mk_from_android(kBtnSecondary | kBtnTertiary, kMetaMeta | kMetaCtrl, false),
           (uint32_t)(NEUI_MK_RBUTTON | NEUI_MK_MBUTTON | NEUI_MK_COMMAND | NEUI_MK_CONTROL));
}

// ---------------------------------------------------------------------------
// The modifier keys as keys
// ---------------------------------------------------------------------------

TEST_CASE("modifier key codes: identity-mapped on Windows, distinct, clear of the other keys")
{
  CHECK_EQ((uint32_t)NEUI_KEY_SHIFT,   0x10u);   // VK_SHIFT
  CHECK_EQ((uint32_t)NEUI_KEY_CONTROL, 0x11u);   // VK_CONTROL
  CHECK_EQ((uint32_t)NEUI_KEY_ALT,     0x12u);   // VK_MENU
  CHECK_EQ((uint32_t)NEUI_KEY_COMMAND, 0x5Bu);   // VK_LWIN
  // Nothing else in the enum shares those values.
  const uint32_t others[] = { NEUI_KEY_BACK, NEUI_KEY_TAB, NEUI_KEY_RETURN,
    NEUI_KEY_ESCAPE, NEUI_KEY_SPACE, NEUI_KEY_PAGEUP, NEUI_KEY_PAGEDOWN,
    NEUI_KEY_END, NEUI_KEY_HOME, NEUI_KEY_LEFT, NEUI_KEY_UP, NEUI_KEY_RIGHT,
    NEUI_KEY_DOWN, NEUI_KEY_INSERT, NEUI_KEY_DELETE, NEUI_KEY_0, NEUI_KEY_9,
    NEUI_KEY_A, NEUI_KEY_Z, NEUI_KEY_F1, NEUI_KEY_F12 };
  for (uint32_t k : others) {
    CHECK(k != (uint32_t)NEUI_KEY_SHIFT);
    CHECK(k != (uint32_t)NEUI_KEY_CONTROL);
    CHECK(k != (uint32_t)NEUI_KEY_ALT);
    CHECK(k != (uint32_t)NEUI_KEY_COMMAND);
  }
}

TEST_CASE("vk_to_modifier_key: both sides of each Win32 modifier fold to one code")
{
  CHECK_EQ(vk_to_modifier_key(0x10), (uint32_t)NEUI_KEY_SHIFT);     // VK_SHIFT
  CHECK_EQ(vk_to_modifier_key(0xA0), (uint32_t)NEUI_KEY_SHIFT);     // VK_LSHIFT
  CHECK_EQ(vk_to_modifier_key(0xA1), (uint32_t)NEUI_KEY_SHIFT);     // VK_RSHIFT
  CHECK_EQ(vk_to_modifier_key(0x11), (uint32_t)NEUI_KEY_CONTROL);   // VK_CONTROL
  CHECK_EQ(vk_to_modifier_key(0xA2), (uint32_t)NEUI_KEY_CONTROL);
  CHECK_EQ(vk_to_modifier_key(0xA3), (uint32_t)NEUI_KEY_CONTROL);
  CHECK_EQ(vk_to_modifier_key(0x12), (uint32_t)NEUI_KEY_ALT);       // VK_MENU
  CHECK_EQ(vk_to_modifier_key(0xA4), (uint32_t)NEUI_KEY_ALT);
  CHECK_EQ(vk_to_modifier_key(0xA5), (uint32_t)NEUI_KEY_ALT);
  CHECK_EQ(vk_to_modifier_key(0x5B), (uint32_t)NEUI_KEY_COMMAND);   // VK_LWIN
  CHECK_EQ(vk_to_modifier_key(0x5C), (uint32_t)NEUI_KEY_COMMAND);   // VK_RWIN
}

TEST_CASE("vk_to_modifier_key: every other virtual key is not a modifier")
{
  CHECK_EQ(vk_to_modifier_key('A'), 0u);
  CHECK_EQ(vk_to_modifier_key(0x20), 0u);   // VK_SPACE
  CHECK_EQ(vk_to_modifier_key(0x14), 0u);   // VK_CAPITAL
  CHECK_EQ(vk_to_modifier_key(0x5D), 0u);   // VK_APPS (the menu key)
  CHECK_EQ(vk_to_modifier_key(0x70), 0u);   // VK_F1
  CHECK_EQ(vk_to_modifier_key(0), 0u);
}

TEST_CASE("x11_keysym_to_modifier_key: Shift / Control / Alt+Meta / Super, either side")
{
  CHECK_EQ(x11_keysym_to_modifier_key(0xffe1), (uint32_t)NEUI_KEY_SHIFT);     // Shift_L
  CHECK_EQ(x11_keysym_to_modifier_key(0xffe2), (uint32_t)NEUI_KEY_SHIFT);     // Shift_R
  CHECK_EQ(x11_keysym_to_modifier_key(0xffe3), (uint32_t)NEUI_KEY_CONTROL);   // Control_L
  CHECK_EQ(x11_keysym_to_modifier_key(0xffe4), (uint32_t)NEUI_KEY_CONTROL);   // Control_R
  CHECK_EQ(x11_keysym_to_modifier_key(0xffe9), (uint32_t)NEUI_KEY_ALT);       // Alt_L
  CHECK_EQ(x11_keysym_to_modifier_key(0xffea), (uint32_t)NEUI_KEY_ALT);       // Alt_R
  CHECK_EQ(x11_keysym_to_modifier_key(0xffe7), (uint32_t)NEUI_KEY_ALT);       // Meta_L
  CHECK_EQ(x11_keysym_to_modifier_key(0xffe8), (uint32_t)NEUI_KEY_ALT);       // Meta_R
  CHECK_EQ(x11_keysym_to_modifier_key(0xffeb), (uint32_t)NEUI_KEY_COMMAND);   // Super_L
  CHECK_EQ(x11_keysym_to_modifier_key(0xffec), (uint32_t)NEUI_KEY_COMMAND);   // Super_R
}

TEST_CASE("x11_keysym_to_modifier_key: lock keys, AltGr, Hyper and ordinary keys are not modifiers")
{
  CHECK_EQ(x11_keysym_to_modifier_key(0xffe5), 0u);   // Caps_Lock
  CHECK_EQ(x11_keysym_to_modifier_key(0xffe6), 0u);   // Shift_Lock
  CHECK_EQ(x11_keysym_to_modifier_key(0xff7f), 0u);   // Num_Lock
  CHECK_EQ(x11_keysym_to_modifier_key(0xfe03), 0u);   // ISO_Level3_Shift (AltGr)
  CHECK_EQ(x11_keysym_to_modifier_key(0xffed), 0u);   // Hyper_L
  CHECK_EQ(x11_keysym_to_modifier_key('a'), 0u);
  CHECK_EQ(x11_keysym_to_modifier_key(0), 0u);
}

// ---------------------------------------------------------------------------
// Android modifier keys
// ---------------------------------------------------------------------------

namespace {
  // AKEYCODE_* of the modifier keys as the platform defines them, written out.
  constexpr int32_t kAKeyAltLeft = 57, kAKeyAltRight = 58, kAKeyShiftLeft = 59,
                    kAKeyShiftRight = 60, kAKeyCtrlLeft = 113, kAKeyCtrlRight = 114,
                    kAKeyMetaLeft = 117, kAKeyMetaRight = 118;
}

TEST_CASE("android_keycode_to_modifier_key: both sides of each modifier fold to one code")
{
  CHECK_EQ(android_keycode_to_modifier_key(kAKeyShiftLeft),  (uint32_t)NEUI_KEY_SHIFT);
  CHECK_EQ(android_keycode_to_modifier_key(kAKeyShiftRight), (uint32_t)NEUI_KEY_SHIFT);
  CHECK_EQ(android_keycode_to_modifier_key(kAKeyCtrlLeft),   (uint32_t)NEUI_KEY_CONTROL);
  CHECK_EQ(android_keycode_to_modifier_key(kAKeyCtrlRight),  (uint32_t)NEUI_KEY_CONTROL);
  CHECK_EQ(android_keycode_to_modifier_key(kAKeyAltLeft),    (uint32_t)NEUI_KEY_ALT);
  CHECK_EQ(android_keycode_to_modifier_key(kAKeyAltRight),   (uint32_t)NEUI_KEY_ALT);
  CHECK_EQ(android_keycode_to_modifier_key(kAKeyMetaLeft),   (uint32_t)NEUI_KEY_COMMAND);
  CHECK_EQ(android_keycode_to_modifier_key(kAKeyMetaRight),  (uint32_t)NEUI_KEY_COMMAND);
}

TEST_CASE("android_keycode_to_modifier_key: every other key code is not a modifier")
{
  CHECK_EQ(android_keycode_to_modifier_key(29), 0u);    // AKEYCODE_A
  CHECK_EQ(android_keycode_to_modifier_key(62), 0u);    // AKEYCODE_SPACE
  CHECK_EQ(android_keycode_to_modifier_key(63), 0u);    // AKEYCODE_SYM
  CHECK_EQ(android_keycode_to_modifier_key(78), 0u);    // AKEYCODE_NUM (the Num modifier key)
  CHECK_EQ(android_keycode_to_modifier_key(115), 0u);   // AKEYCODE_CAPS_LOCK
  CHECK_EQ(android_keycode_to_modifier_key(116), 0u);   // AKEYCODE_SCROLL_LOCK
  CHECK_EQ(android_keycode_to_modifier_key(119), 0u);   // AKEYCODE_FUNCTION (Fn)
  CHECK_EQ(android_keycode_to_modifier_key(143), 0u);   // AKEYCODE_NUM_LOCK
  CHECK_EQ(android_keycode_to_modifier_key(4), 0u);     // AKEYCODE_BACK
  CHECK_EQ(android_keycode_to_modifier_key(0), 0u);     // AKEYCODE_UNKNOWN
  CHECK_EQ(android_keycode_to_modifier_key(-1), 0u);
  CHECK_EQ(android_keycode_to_modifier_key(0x7FFFFFFF), 0u);
}

// ---------------------------------------------------------------------------
// macOS flagsChanged: diff
// ---------------------------------------------------------------------------

TEST_CASE("mac_modifier_key_changes: one modifier going down, then up")
{
  ModifierKeyChange c[4];
  REQUIRE_EQ(mac_modifier_key_changes(0, kOption, c), 1);
  CHECK_EQ(c[0].keycode, (uint32_t)NEUI_KEY_ALT);
  CHECK(c[0].down);

  REQUIRE_EQ(mac_modifier_key_changes(kOption, 0, c), 1);
  CHECK_EQ(c[0].keycode, (uint32_t)NEUI_KEY_ALT);
  CHECK_FALSE(c[0].down);
}

TEST_CASE("mac_modifier_key_changes: each of the four reports its own key")
{
  ModifierKeyChange c[4];
  REQUIRE_EQ(mac_modifier_key_changes(0, kShift, c), 1);
  CHECK_EQ(c[0].keycode, (uint32_t)NEUI_KEY_SHIFT);
  REQUIRE_EQ(mac_modifier_key_changes(0, kControl, c), 1);
  CHECK_EQ(c[0].keycode, (uint32_t)NEUI_KEY_CONTROL);
  REQUIRE_EQ(mac_modifier_key_changes(0, kCommand, c), 1);
  CHECK_EQ(c[0].keycode, (uint32_t)NEUI_KEY_COMMAND);
}

TEST_CASE("mac_modifier_key_changes: a flag that did not move reports nothing")
{
  ModifierKeyChange c[4];
  CHECK_EQ(mac_modifier_key_changes(0, 0, c), 0);
  // Option held, Command pressed: only Command is news.
  REQUIRE_EQ(mac_modifier_key_changes(kOption, kOption | kCommand, c), 1);
  CHECK_EQ(c[0].keycode, (uint32_t)NEUI_KEY_COMMAND);
  CHECK(c[0].down);
  // Caps Lock and Fn flip flagsChanged: too, but are not neui's modifiers.
  CHECK_EQ(mac_modifier_key_changes(0, kCapsLock, c), 0);
  CHECK_EQ(mac_modifier_key_changes(kShift, kShift | kFunction, c), 0);
}

TEST_CASE("mac_modifier_key_changes: several at once come out in a fixed order")
{
  ModifierKeyChange c[4];
  // Releasing Command while pressing Shift in one event (a chord handoff).
  REQUIRE_EQ(mac_modifier_key_changes(kCommand, kShift, c), 2);
  CHECK_EQ(c[0].keycode, (uint32_t)NEUI_KEY_SHIFT);
  CHECK(c[0].down);
  CHECK_EQ(c[1].keycode, (uint32_t)NEUI_KEY_COMMAND);
  CHECK_FALSE(c[1].down);

  // All four released together (the window lost them all at once).
  REQUIRE_EQ(mac_modifier_key_changes(kShift | kControl | kOption | kCommand, 0, c), 4);
  CHECK_EQ(c[0].keycode, (uint32_t)NEUI_KEY_SHIFT);
  CHECK_EQ(c[1].keycode, (uint32_t)NEUI_KEY_CONTROL);
  CHECK_EQ(c[2].keycode, (uint32_t)NEUI_KEY_ALT);
  CHECK_EQ(c[3].keycode, (uint32_t)NEUI_KEY_COMMAND);
  for (int i = 0; i < 4; ++i) CHECK_FALSE(c[i].down);
}

// ---------------------------------------------------------------------------
// NEUI_KMOD_* state after a modifier key
// ---------------------------------------------------------------------------

TEST_CASE("kmod_bit_for_modifier_key: Control and Command trade roles between macOS and the rest")
{
  CHECK_EQ(kmod_bit_for_modifier_key(NEUI_KEY_SHIFT, false), (uint32_t)NEUI_KMOD_SHIFT);
  CHECK_EQ(kmod_bit_for_modifier_key(NEUI_KEY_SHIFT, true),  (uint32_t)NEUI_KMOD_SHIFT);
  CHECK_EQ(kmod_bit_for_modifier_key(NEUI_KEY_ALT, false),   (uint32_t)NEUI_KMOD_ALT);
  CHECK_EQ(kmod_bit_for_modifier_key(NEUI_KEY_ALT, true),    (uint32_t)NEUI_KMOD_ALT);
  // Windows / Linux: Control is the primary modifier, Win / Super the secondary.
  CHECK_EQ(kmod_bit_for_modifier_key(NEUI_KEY_CONTROL, false), (uint32_t)NEUI_KMOD_CTRL);
  CHECK_EQ(kmod_bit_for_modifier_key(NEUI_KEY_COMMAND, false), (uint32_t)NEUI_KMOD_META);
  // macOS: Command is the primary modifier, Control the secondary.
  CHECK_EQ(kmod_bit_for_modifier_key(NEUI_KEY_COMMAND, true),  (uint32_t)NEUI_KMOD_CTRL);
  CHECK_EQ(kmod_bit_for_modifier_key(NEUI_KEY_CONTROL, true),  (uint32_t)NEUI_KMOD_META);
  // Not a modifier.
  CHECK_EQ(kmod_bit_for_modifier_key(NEUI_KEY_A, false), 0u);
  CHECK_EQ(kmod_bit_for_modifier_key(0, true), 0u);
}

TEST_CASE("kmod_after_modifier_key: the state AFTER the change, from X11's state BEFORE it")
{
  // X11: a Shift press arrives with the Shift bit still clear...
  CHECK_EQ(kmod_after_modifier_key(0, NEUI_KEY_SHIFT, true, false),
           (uint32_t)NEUI_KMOD_SHIFT);
  // ...and its release with the bit still set.
  CHECK_EQ(kmod_after_modifier_key(NEUI_KMOD_SHIFT, NEUI_KEY_SHIFT, false, false), 0u);
  // Other held modifiers are left alone.
  CHECK_EQ(kmod_after_modifier_key(NEUI_KMOD_SHIFT | NEUI_KMOD_ALT, NEUI_KEY_ALT, false, false),
           (uint32_t)NEUI_KMOD_SHIFT);
  CHECK_EQ(kmod_after_modifier_key(NEUI_KMOD_SHIFT, NEUI_KEY_COMMAND, true, false),
           (uint32_t)(NEUI_KMOD_SHIFT | NEUI_KMOD_META));
  // Idempotent: a press of a modifier already in the state changes nothing.
  CHECK_EQ(kmod_after_modifier_key(NEUI_KMOD_CTRL, NEUI_KEY_CONTROL, true, false),
           (uint32_t)NEUI_KMOD_CTRL);
  // A non-modifier key is no change at all.
  CHECK_EQ(kmod_after_modifier_key(NEUI_KMOD_SHIFT, NEUI_KEY_A, true, false),
           (uint32_t)NEUI_KMOD_SHIFT);
}

TEST_CASE("kmod_from_android_meta: Control is the primary modifier, Meta the secondary")
{
  CHECK_EQ(kmod_from_android_meta(0), 0u);
  CHECK_EQ(kmod_from_android_meta(kMetaShift), (uint32_t)NEUI_KMOD_SHIFT);
  CHECK_EQ(kmod_from_android_meta(kMetaCtrl),  (uint32_t)NEUI_KMOD_CTRL);
  CHECK_EQ(kmod_from_android_meta(kMetaAlt),   (uint32_t)NEUI_KMOD_ALT);
  CHECK_EQ(kmod_from_android_meta(kMetaMeta),  (uint32_t)NEUI_KMOD_META);
  // Side bits alone count, left or right.
  CHECK_EQ(kmod_from_android_meta(kMetaShiftLeft | kMetaCtrlRight | kMetaAltLeft | kMetaMetaRight),
           (uint32_t)(NEUI_KMOD_SHIFT | NEUI_KMOD_CTRL | NEUI_KMOD_ALT | NEUI_KMOD_META));
  // SYM, Fn and the lock states are not modifiers.
  CHECK_EQ(kmod_from_android_meta(kMetaSym | kMetaFunction | kMetaCapsLock | kMetaNumLock
                                  | kMetaScrollLock), 0u);
}

TEST_CASE("android_kmod_after_modifier_key: the state AFTER the change, whichever way the meta state is built")
{
  // Android reports the key's own change already applied (assumed, see the header)...
  CHECK_EQ(android_kmod_after_modifier_key(kMetaShift | kMetaShiftLeft, kAKeyShiftLeft, true),
           (uint32_t)NEUI_KMOD_SHIFT);
  CHECK_EQ(android_kmod_after_modifier_key(0, kAKeyShiftLeft, false), 0u);
  // ...and if it did not (the state from BEFORE, as X11's is), the answer is the same.
  CHECK_EQ(android_kmod_after_modifier_key(0, kAKeyShiftLeft, true),
           (uint32_t)NEUI_KMOD_SHIFT);
  CHECK_EQ(android_kmod_after_modifier_key(kMetaShift | kMetaShiftLeft, kAKeyShiftLeft, false), 0u);
}

TEST_CASE("android_kmod_after_modifier_key: each modifier key sets its own role bit")
{
  CHECK_EQ(android_kmod_after_modifier_key(0, kAKeyCtrlLeft,  true), (uint32_t)NEUI_KMOD_CTRL);
  CHECK_EQ(android_kmod_after_modifier_key(0, kAKeyCtrlRight, true), (uint32_t)NEUI_KMOD_CTRL);
  CHECK_EQ(android_kmod_after_modifier_key(0, kAKeyAltLeft,   true), (uint32_t)NEUI_KMOD_ALT);
  CHECK_EQ(android_kmod_after_modifier_key(0, kAKeyAltRight,  true), (uint32_t)NEUI_KMOD_ALT);
  CHECK_EQ(android_kmod_after_modifier_key(0, kAKeyMetaLeft,  true), (uint32_t)NEUI_KMOD_META);
  CHECK_EQ(android_kmod_after_modifier_key(0, kAKeyMetaRight, true), (uint32_t)NEUI_KMOD_META);
  // Other held modifiers are left alone, in both directions.
  CHECK_EQ(android_kmod_after_modifier_key(kMetaShift | kMetaAlt | kMetaAltLeft, kAKeyAltLeft, false),
           (uint32_t)NEUI_KMOD_SHIFT);
  CHECK_EQ(android_kmod_after_modifier_key(kMetaShift | kMetaShiftLeft | kMetaCtrl | kMetaCtrlLeft,
                                           kAKeyCtrlLeft, true),
           (uint32_t)(NEUI_KMOD_SHIFT | NEUI_KMOD_CTRL));
}

TEST_CASE("android_kmod_after_modifier_key: releasing one side keeps the modifier while the other is down")
{
  // Shift Left up, Shift Right still down - the meta state read either way.
  const uint32_t after_state  = kMetaShift | kMetaShiftRight;                    // left already gone
  const uint32_t before_state = kMetaShift | kMetaShiftLeft | kMetaShiftRight;   // left still in
  CHECK_EQ(android_kmod_after_modifier_key(after_state,  kAKeyShiftLeft, false), (uint32_t)NEUI_KMOD_SHIFT);
  CHECK_EQ(android_kmod_after_modifier_key(before_state, kAKeyShiftLeft, false), (uint32_t)NEUI_KMOD_SHIFT);
  // The same for every kind, either side.
  CHECK_EQ(android_kmod_after_modifier_key(kMetaCtrl | kMetaCtrlLeft, kAKeyCtrlRight, false),
           (uint32_t)NEUI_KMOD_CTRL);
  CHECK_EQ(android_kmod_after_modifier_key(kMetaAlt | kMetaAltRight, kAKeyAltLeft, false),
           (uint32_t)NEUI_KMOD_ALT);
  CHECK_EQ(android_kmod_after_modifier_key(kMetaMeta | kMetaMetaLeft, kAKeyMetaRight, false),
           (uint32_t)NEUI_KMOD_META);
  // The second key's own release then clears it.
  CHECK_EQ(android_kmod_after_modifier_key(0, kAKeyShiftRight, false), 0u);
  CHECK_EQ(android_kmod_after_modifier_key(kMetaShift | kMetaShiftRight, kAKeyShiftRight, false), 0u);
  // A press never loses a bit.
  CHECK_EQ(android_kmod_after_modifier_key(kMetaShift | kMetaShiftLeft | kMetaShiftRight,
                                           kAKeyShiftRight, true),
           (uint32_t)NEUI_KMOD_SHIFT);
}

TEST_CASE("android_kmod_after_modifier_key: every key, both sides - the mirror key's bit is what keeps the modifier")
{
  // One row per KEY (4 kinds x 2 sides): the key code, the generic meta bit of its
  // kind, its own side bit, the opposite key's side bit, and the NEUI_KMOD_* bit it
  // drives. A wrong `other_side` for any one of the eight rows fails below.
  struct Row {
    int32_t  key;
    uint32_t generic, own, other, kmod;
  };
  const Row rows[] = {
    { kAKeyShiftLeft,  kMetaShift, kMetaShiftLeft,  kMetaShiftRight, NEUI_KMOD_SHIFT },
    { kAKeyShiftRight, kMetaShift, kMetaShiftRight, kMetaShiftLeft,  NEUI_KMOD_SHIFT },
    { kAKeyCtrlLeft,   kMetaCtrl,  kMetaCtrlLeft,   kMetaCtrlRight,  NEUI_KMOD_CTRL  },
    { kAKeyCtrlRight,  kMetaCtrl,  kMetaCtrlRight,  kMetaCtrlLeft,   NEUI_KMOD_CTRL  },
    { kAKeyAltLeft,    kMetaAlt,   kMetaAltLeft,    kMetaAltRight,   NEUI_KMOD_ALT   },
    { kAKeyAltRight,   kMetaAlt,   kMetaAltRight,   kMetaAltLeft,    NEUI_KMOD_ALT   },
    { kAKeyMetaLeft,   kMetaMeta,  kMetaMetaLeft,   kMetaMetaRight,  NEUI_KMOD_META  },
    { kAKeyMetaRight,  kMetaMeta,  kMetaMetaRight,  kMetaMetaLeft,   NEUI_KMOD_META  },
  };
  // The side bits of every OTHER kind of modifier, to show they keep nothing.
  const uint32_t all_sides = kMetaShiftLeft | kMetaShiftRight | kMetaCtrlLeft | kMetaCtrlRight
                           | kMetaAltLeft | kMetaAltRight | kMetaMetaLeft | kMetaMetaRight;

  for (const Row& r : rows) {
    // The mirror key is still down: the key goes up and the modifier stays - with
    // the meta state read as the state after (own side already gone) and as the
    // state before (own side still in), and with the generic bit or without it.
    CHECK_EQ(android_kmod_after_modifier_key(r.generic | r.other,         r.key, false), r.kmod);
    CHECK_EQ(android_kmod_after_modifier_key(r.generic | r.own | r.other, r.key, false), r.kmod);
    CHECK_EQ(android_kmod_after_modifier_key(r.other,                     r.key, false), r.kmod);
    CHECK_EQ(android_kmod_after_modifier_key(r.own | r.other,             r.key, false), r.kmod);

    // Only its own side bit is set: the release clears the modifier.
    CHECK_EQ(android_kmod_after_modifier_key(r.generic | r.own, r.key, false), 0u);
    CHECK_EQ(android_kmod_after_modifier_key(r.own,             r.key, false), 0u);
    CHECK_EQ(android_kmod_after_modifier_key(r.generic,         r.key, false), 0u);
    CHECK_EQ(android_kmod_after_modifier_key(0,                 r.key, false), 0u);

    // The side bits of the OTHER kinds do not keep this one: only the mirror key's
    // does. The other kinds stay as they were.
    const uint32_t foreign = all_sides & ~(r.own | r.other);
    const uint32_t others  = kmod_from_android_meta(foreign);
    CHECK_EQ(others & r.kmod, 0u);   // the row's own kind is not among them
    CHECK_EQ(android_kmod_after_modifier_key(foreign | r.generic | r.own, r.key, false), others);
    CHECK_EQ(android_kmod_after_modifier_key(foreign | r.own,             r.key, false), others);
    // ...while with the mirror key down as well, the modifier stays among them.
    CHECK_EQ(android_kmod_after_modifier_key(foreign | r.generic | r.other, r.key, false),
             others | r.kmod);

    // A press never loses a bit, whatever the mirror key does.
    CHECK_EQ(android_kmod_after_modifier_key(r.generic | r.own,             r.key, true), r.kmod);
    CHECK_EQ(android_kmod_after_modifier_key(r.generic | r.own | r.other,   r.key, true), r.kmod);
    CHECK_EQ(android_kmod_after_modifier_key(0,                             r.key, true), r.kmod);
  }
}

TEST_CASE("android_kmod_after_modifier_key: a key that is not a modifier is no change")
{
  CHECK_EQ(android_kmod_after_modifier_key(kMetaShift, 29 /*AKEYCODE_A*/, true),
           (uint32_t)NEUI_KMOD_SHIFT);
  CHECK_EQ(android_kmod_after_modifier_key(kMetaCtrl | kMetaCtrlLeft, 29, false),
           (uint32_t)NEUI_KMOD_CTRL);
  CHECK_EQ(android_kmod_after_modifier_key(0, 4 /*AKEYCODE_BACK*/, true), 0u);
  CHECK_EQ(android_kmod_after_modifier_key(0, -1, false), 0u);
}
