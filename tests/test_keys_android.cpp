// Tier-1 coverage for hosts/shared/android/keys_android.h: the AKEYCODE_* table,
// the meta-state and button-state wrappers, and the KEYCHAR gate. The header has
// no platform guard (the AKEYCODE_* values are written out, as keys_web.h's
// strings are), so this runs on every platform; the Android build additionally
// static_asserts every raw value against the NDK headers.
//
// The key codes below are the platform's numeric values, written out on purpose:
// a table that drifted from <android/keycodes.h> would otherwise drift here too.

#include "neui_test.h"

#include "android/keys_android.h"

using namespace neui_detail;

namespace {
  // AKEYCODE_* as <android/keycodes.h> defines them.
  constexpr int32_t AK_UNKNOWN = 0, AK_HOME = 3, AK_BACK = 4,
    AK_0 = 7, AK_9 = 16, AK_STAR = 17, AK_POUND = 18,
    AK_DPAD_UP = 19, AK_DPAD_DOWN = 20, AK_DPAD_LEFT = 21, AK_DPAD_RIGHT = 22, AK_DPAD_CENTER = 23,
    AK_VOLUME_UP = 24, AK_CAMERA = 27, AK_CLEAR = 28,
    AK_A = 29, AK_B = 30, AK_C = 31, AK_M = 41, AK_Y = 53, AK_Z = 54,
    AK_COMMA = 55, AK_PERIOD = 56, AK_ALT_LEFT = 57, AK_ALT_RIGHT = 58,
    AK_SHIFT_LEFT = 59, AK_SHIFT_RIGHT = 60, AK_TAB = 61, AK_SPACE = 62, AK_SYM = 63,
    AK_ENTER = 66, AK_DEL = 67, AK_GRAVE = 68, AK_MINUS = 69, AK_EQUALS = 70,
    AK_LEFT_BRACKET = 71, AK_BACKSLASH = 73, AK_SEMICOLON = 74, AK_SLASH = 76, AK_AT = 77,
    AK_NUM = 78, AK_PLUS = 81, AK_MENU = 82, AK_SEARCH = 84,
    AK_PAGE_UP = 92, AK_PAGE_DOWN = 93, AK_BUTTON_A = 96,
    AK_ESCAPE = 111, AK_FORWARD_DEL = 112, AK_CTRL_LEFT = 113, AK_CTRL_RIGHT = 114,
    AK_CAPS_LOCK = 115, AK_SCROLL_LOCK = 116, AK_META_LEFT = 117, AK_META_RIGHT = 118,
    AK_FUNCTION = 119, AK_MOVE_HOME = 122, AK_MOVE_END = 123, AK_INSERT = 124,
    AK_F1 = 131, AK_F2 = 132, AK_F5 = 135, AK_F9 = 139, AK_F10 = 140, AK_F12 = 142,
    AK_NUM_LOCK = 143,
    AK_NUMPAD_0 = 144, AK_NUMPAD_4 = 148, AK_NUMPAD_5 = 149, AK_NUMPAD_9 = 153, AK_NUMPAD_DIVIDE = 154,
    AK_NUMPAD_MULTIPLY = 155, AK_NUMPAD_SUBTRACT = 156, AK_NUMPAD_ADD = 157,
    AK_NUMPAD_DOT = 158, AK_NUMPAD_COMMA = 159, AK_NUMPAD_ENTER = 160, AK_NUMPAD_EQUALS = 161,
    AK_APP_SWITCH = 187, AK_F13 = 326, AK_F24 = 337;

  // AMETA_NUM_LOCK_ON, and the ordinary meta bits some tests combine it with.
  constexpr uint32_t META_NUM_LOCK = 0x200000, META_SHIFT = 0x01, META_CTRL = 0x1000;
}

TEST_CASE("android_key_to_neui: letters")
{
  CHECK_EQ(android_key_to_neui(0, AK_A), (uint32_t)NEUI_KEY_A);
  CHECK_EQ(android_key_to_neui(0, AK_B), (uint32_t)NEUI_KEY_B);
  CHECK_EQ(android_key_to_neui(0, AK_C), (uint32_t)NEUI_KEY_C);
  CHECK_EQ(android_key_to_neui(0, AK_M), (uint32_t)NEUI_KEY_M);
  CHECK_EQ(android_key_to_neui(0, AK_Y), (uint32_t)NEUI_KEY_Y);
  CHECK_EQ(android_key_to_neui(0, AK_Z), (uint32_t)NEUI_KEY_Z);
  // The whole run, key for key.
  for (int i = 0; i < 26; ++i)
    CHECK_EQ(android_key_to_neui(0, AK_A + i), (uint32_t)(NEUI_KEY_A + i));
}

TEST_CASE("android_key_to_neui: digits and the top row")
{
  CHECK_EQ(android_key_to_neui(0, AK_0), (uint32_t)NEUI_KEY_0);
  CHECK_EQ(android_key_to_neui(0, AK_9), (uint32_t)NEUI_KEY_9);
  // The top row does not depend on Num Lock, which is no business of it.
  for (int i = 0; i < 10; ++i) {
    CHECK_EQ(android_key_to_neui(0,             AK_0 + i), (uint32_t)(NEUI_KEY_0 + i));
    CHECK_EQ(android_key_to_neui(META_NUM_LOCK, AK_0 + i), (uint32_t)(NEUI_KEY_0 + i));
  }
  // STAR / POUND are the phone keypad's * and #: characters, not keys.
  CHECK_EQ(android_key_to_neui(0, AK_STAR),  0u);
  CHECK_EQ(android_key_to_neui(0, AK_POUND), 0u);
}

TEST_CASE("android_key_to_neui: numpad digits are digits only with Num Lock on")
{
  // Num Lock ON: the digits.
  CHECK_EQ(android_key_to_neui(META_NUM_LOCK, AK_NUMPAD_0), (uint32_t)NEUI_KEY_0);
  CHECK_EQ(android_key_to_neui(META_NUM_LOCK, AK_NUMPAD_5), (uint32_t)NEUI_KEY_5);
  CHECK_EQ(android_key_to_neui(META_NUM_LOCK, AK_NUMPAD_9), (uint32_t)NEUI_KEY_9);
  for (int i = 0; i < 10; ++i)
    CHECK_EQ(android_key_to_neui(META_NUM_LOCK, AK_NUMPAD_0 + i), (uint32_t)(NEUI_KEY_0 + i));
  // Num Lock OFF: no neui key, so the platform layer reports the key unhandled and
  // Android falls back to the navigation key (numpad 4 -> Left ...). It must NOT be
  // a digit: that would make numpad 4 a "4" and Ctrl+numpad 4 a Ctrl+4 shortcut.
  for (int i = 0; i < 10; ++i)
    CHECK_EQ(android_key_to_neui(0, AK_NUMPAD_0 + i), 0u);
  CHECK_EQ(android_key_to_neui(0, AK_NUMPAD_0), 0u);
  CHECK_EQ(android_key_to_neui(0, AK_NUMPAD_5), 0u);
  CHECK_EQ(android_key_to_neui(0, AK_NUMPAD_9), 0u);
  // The other meta bits do not stand in for Num Lock, and Num Lock is read by itself.
  CHECK_EQ(android_key_to_neui(META_CTRL, AK_NUMPAD_4), 0u);
  CHECK_EQ(android_key_to_neui(META_SHIFT | META_CTRL, AK_NUMPAD_4), 0u);
  CHECK_EQ(android_key_to_neui(~META_NUM_LOCK, AK_NUMPAD_4), 0u);
  CHECK_EQ(android_key_to_neui(META_NUM_LOCK | META_CTRL, AK_NUMPAD_4), (uint32_t)NEUI_KEY_4);
  CHECK_EQ(android_key_to_neui(~0u, AK_NUMPAD_4), (uint32_t)NEUI_KEY_4);
}

TEST_CASE("android_key_to_neui: numpad dot is unmapped, numpad Enter is Enter, either Num Lock state")
{
  // Dot types a character (Num Lock on) or is Delete via the fallback (off).
  CHECK_EQ(android_key_to_neui(0,             AK_NUMPAD_DOT), 0u);
  CHECK_EQ(android_key_to_neui(META_NUM_LOCK, AK_NUMPAD_DOT), 0u);
  // Enter does not depend on Num Lock.
  CHECK_EQ(android_key_to_neui(0,             AK_NUMPAD_ENTER), (uint32_t)NEUI_KEY_RETURN);
  CHECK_EQ(android_key_to_neui(META_NUM_LOCK, AK_NUMPAD_ENTER), (uint32_t)NEUI_KEY_RETURN);
  // The numpad's other keys have no neui code in either state.
  for (uint32_t meta : { 0u, META_NUM_LOCK }) {
    CHECK_EQ(android_key_to_neui(meta, AK_NUMPAD_DIVIDE),   0u);
    CHECK_EQ(android_key_to_neui(meta, AK_NUMPAD_MULTIPLY), 0u);
    CHECK_EQ(android_key_to_neui(meta, AK_NUMPAD_SUBTRACT), 0u);
    CHECK_EQ(android_key_to_neui(meta, AK_NUMPAD_ADD),      0u);
    CHECK_EQ(android_key_to_neui(meta, AK_NUMPAD_COMMA),    0u);
    CHECK_EQ(android_key_to_neui(meta, AK_NUMPAD_EQUALS),   0u);
  }
}

TEST_CASE("android_key_to_neui: function keys F1..F12 only")
{
  CHECK_EQ(android_key_to_neui(0, AK_F1),  (uint32_t)NEUI_KEY_F1);
  CHECK_EQ(android_key_to_neui(0, AK_F2),  (uint32_t)NEUI_KEY_F2);
  CHECK_EQ(android_key_to_neui(0, AK_F5),  (uint32_t)NEUI_KEY_F5);
  CHECK_EQ(android_key_to_neui(0, AK_F9),  (uint32_t)NEUI_KEY_F9);
  CHECK_EQ(android_key_to_neui(0, AK_F10), (uint32_t)NEUI_KEY_F10);
  CHECK_EQ(android_key_to_neui(0, AK_F12), (uint32_t)NEUI_KEY_F12);
  for (int i = 0; i < 12; ++i)
    CHECK_EQ(android_key_to_neui(0, AK_F1 + i), (uint32_t)(NEUI_KEY_F1 + i));
  // neui has no F13..F24, and the key code after F12 is Num Lock, not F13.
  CHECK_EQ(android_key_to_neui(0, AK_F13), 0u);
  CHECK_EQ(android_key_to_neui(0, AK_F24), 0u);
  CHECK_EQ(android_key_to_neui(0, AK_NUM_LOCK), 0u);
}

TEST_CASE("android_key_to_neui: navigation")
{
  CHECK_EQ(android_key_to_neui(0, AK_DPAD_LEFT),  (uint32_t)NEUI_KEY_LEFT);
  CHECK_EQ(android_key_to_neui(0, AK_DPAD_UP),    (uint32_t)NEUI_KEY_UP);
  CHECK_EQ(android_key_to_neui(0, AK_DPAD_RIGHT), (uint32_t)NEUI_KEY_RIGHT);
  CHECK_EQ(android_key_to_neui(0, AK_DPAD_DOWN),  (uint32_t)NEUI_KEY_DOWN);
  CHECK_EQ(android_key_to_neui(0, AK_PAGE_UP),    (uint32_t)NEUI_KEY_PAGEUP);
  CHECK_EQ(android_key_to_neui(0, AK_PAGE_DOWN),  (uint32_t)NEUI_KEY_PAGEDOWN);
  // The Home / End keys of a keyboard...
  CHECK_EQ(android_key_to_neui(0, AK_MOVE_HOME),  (uint32_t)NEUI_KEY_HOME);
  CHECK_EQ(android_key_to_neui(0, AK_MOVE_END),   (uint32_t)NEUI_KEY_END);
  // ...are not the system's Home button.
  CHECK_EQ(android_key_to_neui(0, AK_HOME),       0u);
}

TEST_CASE("android_key_to_neui: editing and control keys")
{
  CHECK_EQ(android_key_to_neui(0, AK_DEL),         (uint32_t)NEUI_KEY_BACK);      // Backspace
  CHECK_EQ(android_key_to_neui(0, AK_FORWARD_DEL), (uint32_t)NEUI_KEY_DELETE);
  CHECK_EQ(android_key_to_neui(0, AK_INSERT),      (uint32_t)NEUI_KEY_INSERT);
  CHECK_EQ(android_key_to_neui(0, AK_TAB),         (uint32_t)NEUI_KEY_TAB);
  CHECK_EQ(android_key_to_neui(0, AK_ENTER),       (uint32_t)NEUI_KEY_RETURN);
  CHECK_EQ(android_key_to_neui(0, AK_NUMPAD_ENTER),(uint32_t)NEUI_KEY_RETURN);
  CHECK_EQ(android_key_to_neui(0, AK_DPAD_CENTER), (uint32_t)NEUI_KEY_RETURN);    // the confirm key
  CHECK_EQ(android_key_to_neui(0, AK_ESCAPE),      (uint32_t)NEUI_KEY_ESCAPE);
  CHECK_EQ(android_key_to_neui(0, AK_SPACE),       (uint32_t)NEUI_KEY_SPACE);
}

TEST_CASE("android_key_to_neui: the modifier keys are keys, either side one code")
{
  CHECK_EQ(android_key_to_neui(0, AK_SHIFT_LEFT),  (uint32_t)NEUI_KEY_SHIFT);
  CHECK_EQ(android_key_to_neui(0, AK_SHIFT_RIGHT), (uint32_t)NEUI_KEY_SHIFT);
  CHECK_EQ(android_key_to_neui(0, AK_CTRL_LEFT),   (uint32_t)NEUI_KEY_CONTROL);
  CHECK_EQ(android_key_to_neui(0, AK_CTRL_RIGHT),  (uint32_t)NEUI_KEY_CONTROL);
  CHECK_EQ(android_key_to_neui(0, AK_ALT_LEFT),    (uint32_t)NEUI_KEY_ALT);
  CHECK_EQ(android_key_to_neui(0, AK_ALT_RIGHT),   (uint32_t)NEUI_KEY_ALT);
  CHECK_EQ(android_key_to_neui(0, AK_META_LEFT),   (uint32_t)NEUI_KEY_COMMAND);
  CHECK_EQ(android_key_to_neui(0, AK_META_RIGHT),  (uint32_t)NEUI_KEY_COMMAND);
  // Not modifiers neui reports: lock keys, SYM, Fn.
  CHECK_EQ(android_key_to_neui(0, AK_CAPS_LOCK),   0u);
  CHECK_EQ(android_key_to_neui(0, AK_SCROLL_LOCK), 0u);
  CHECK_EQ(android_key_to_neui(0, AK_NUM),         0u);
  CHECK_EQ(android_key_to_neui(0, AK_SYM),         0u);
  CHECK_EQ(android_key_to_neui(0, AK_FUNCTION),    0u);
}

TEST_CASE("android_key_to_neui: Back is the platform layer's, not a neui key")
{
  CHECK_EQ(android_key_to_neui(0, AK_BACK), 0u);
  CHECK_EQ(android_key_to_neui(0, AK_HOME), 0u);
  CHECK_EQ(android_key_to_neui(0, AK_APP_SWITCH), 0u);
  CHECK_EQ(android_key_to_neui(0, AK_MENU),   0u);
  CHECK_EQ(android_key_to_neui(0, AK_SEARCH), 0u);
}

TEST_CASE("android_key_to_neui: punctuation has no neui code, and unknown codes are 0")
{
  // <neui/d/keys.h> has no punctuation keys; these type characters instead.
  const int32_t punct[] = { AK_COMMA, AK_PERIOD, AK_GRAVE, AK_MINUS, AK_EQUALS,
                            AK_LEFT_BRACKET, AK_BACKSLASH, AK_SEMICOLON, AK_SLASH,
                            AK_AT, AK_PLUS };
  for (int32_t k : punct) CHECK_EQ(android_key_to_neui(0, k), 0u);
  // System, media and game-controller keys.
  CHECK_EQ(android_key_to_neui(0, AK_VOLUME_UP), 0u);
  CHECK_EQ(android_key_to_neui(0, AK_CAMERA),    0u);
  CHECK_EQ(android_key_to_neui(0, AK_CLEAR),     0u);
  CHECK_EQ(android_key_to_neui(0, AK_BUTTON_A),  0u);
  // Nothing at all, and values no key has.
  CHECK_EQ(android_key_to_neui(0, AK_UNKNOWN), 0u);
  CHECK_EQ(android_key_to_neui(0, -1), 0u);
  CHECK_EQ(android_key_to_neui(0, 100000), 0u);
  CHECK_EQ(android_key_to_neui(0, INT32_MIN), 0u);
  CHECK_EQ(android_key_to_neui(0, INT32_MAX), 0u);
}

TEST_CASE("android_key_to_neui: no two key codes collide on a neui key except the documented aliases")
{
  // Every Android code in the 0..400 range, mapped, with the neui keys counted.
  // Distinct sources of one neui key are exactly: the two sides of each modifier,
  // Enter + numpad Enter + D-pad centre, and the top-row digit plus - with Num Lock
  // on only - the numpad digit.
  for (const uint32_t meta : { 0u, META_NUM_LOCK }) {
    const bool num_lock = meta != 0;
    int per_key[256] = {};
    for (int32_t k = 0; k < 400; ++k) {
      const uint32_t n = android_key_to_neui(meta, k);
      if (n) { REQUIRE(n < 256u); ++per_key[n]; }
    }
    CHECK_EQ(per_key[NEUI_KEY_SHIFT],   2);
    CHECK_EQ(per_key[NEUI_KEY_CONTROL], 2);
    CHECK_EQ(per_key[NEUI_KEY_ALT],     2);
    CHECK_EQ(per_key[NEUI_KEY_COMMAND], 2);
    CHECK_EQ(per_key[NEUI_KEY_RETURN],  3);
    for (int i = 0; i < 10; ++i) CHECK_EQ(per_key[NEUI_KEY_0 + i], num_lock ? 2 : 1);
    for (int i = 0; i < 26; ++i) CHECK_EQ(per_key[NEUI_KEY_A + i], 1);
    for (int i = 0; i < 12; ++i) CHECK_EQ(per_key[NEUI_KEY_F1 + i], 1);
    const uint32_t singles[] = { NEUI_KEY_BACK, NEUI_KEY_TAB, NEUI_KEY_ESCAPE, NEUI_KEY_SPACE,
      NEUI_KEY_PAGEUP, NEUI_KEY_PAGEDOWN, NEUI_KEY_END, NEUI_KEY_HOME, NEUI_KEY_LEFT,
      NEUI_KEY_UP, NEUI_KEY_RIGHT, NEUI_KEY_DOWN, NEUI_KEY_INSERT, NEUI_KEY_DELETE };
    for (uint32_t k : singles) CHECK_EQ(per_key[k], 1);
  }
}

TEST_CASE("android_kmod_from_meta: the wrapper decodes the platform's meta bits")
{
  CHECK_EQ(android_kmod_from_meta(0), 0u);
  CHECK_EQ(android_kmod_from_meta(0x01),    (uint32_t)NEUI_KMOD_SHIFT);   // AMETA_SHIFT_ON
  CHECK_EQ(android_kmod_from_meta(0x1000),  (uint32_t)NEUI_KMOD_CTRL);    // AMETA_CTRL_ON
  CHECK_EQ(android_kmod_from_meta(0x02),    (uint32_t)NEUI_KMOD_ALT);     // AMETA_ALT_ON
  CHECK_EQ(android_kmod_from_meta(0x10000), (uint32_t)NEUI_KMOD_META);    // AMETA_META_ON
  CHECK_EQ(android_kmod_from_meta(0x1000 | 0x01 | 0x200000 /*NUM_LOCK*/),
           (uint32_t)(NEUI_KMOD_CTRL | NEUI_KMOD_SHIFT));
}

TEST_CASE("android_modifiers_after_key: KEYDOWN / KEYUP modifiers for modifier and ordinary keys")
{
  // Ctrl goes down: its KEYDOWN already carries NEUI_KMOD_CTRL.
  CHECK_EQ(android_modifiers_after_key(0x1000 | 0x2000, AK_CTRL_LEFT, true),
           (uint32_t)NEUI_KMOD_CTRL);
  // ...and the KEYUP no longer does.
  CHECK_EQ(android_modifiers_after_key(0, AK_CTRL_LEFT, false), 0u);
  // Ctrl+Z: an ordinary key carries the held state through.
  CHECK_EQ(android_modifiers_after_key(0x1000 | 0x2000, AK_Z, true), (uint32_t)NEUI_KMOD_CTRL);
  CHECK_EQ(android_modifiers_after_key(0x1000 | 0x2000, AK_Z, false), (uint32_t)NEUI_KMOD_CTRL);
  // Shift Left up with Shift Right still held.
  CHECK_EQ(android_modifiers_after_key(0x01 | 0x80, AK_SHIFT_LEFT, false),
           (uint32_t)NEUI_KMOD_SHIFT);
}

TEST_CASE("android_buttonmap: the wrapper decodes the platform's button and meta bits")
{
  CHECK_EQ(android_buttonmap(0, 0, false), 0u);
  CHECK_EQ(android_buttonmap(0, 0, true),  (uint32_t)NEUI_MK_LBUTTON);   // a finger down
  CHECK_EQ(android_buttonmap(1u << 0, 0, false), (uint32_t)NEUI_MK_LBUTTON);
  CHECK_EQ(android_buttonmap(1u << 1, 0, false), (uint32_t)NEUI_MK_RBUTTON);
  CHECK_EQ(android_buttonmap(1u << 2, 0, false), (uint32_t)NEUI_MK_MBUTTON);
  CHECK_EQ(android_buttonmap(1u << 5, 0, false), (uint32_t)NEUI_MK_RBUTTON);   // stylus barrel
  CHECK_EQ(android_buttonmap(1u << 0, 0x01 | 0x1000 | 0x02 | 0x10000, false),
           (uint32_t)(NEUI_MK_LBUTTON | NEUI_MK_SHIFT | NEUI_MK_CONTROL | NEUI_MK_ALT
                      | NEUI_MK_COMMAND));
}

TEST_CASE("android_is_printable_codepoint: text yes; control characters, DEL and dead keys no")
{
  CHECK(android_is_printable_codepoint('a'));
  CHECK(android_is_printable_codepoint(' '));
  CHECK(android_is_printable_codepoint(0xE4));       // a-umlaut
  CHECK(android_is_printable_codepoint(0x20AC));     // euro sign
  CHECK(android_is_printable_codepoint(0x1F600));    // emoji
  CHECK(android_is_printable_codepoint(0x10FFFF));
  CHECK_FALSE(android_is_printable_codepoint(0));
  CHECK_FALSE(android_is_printable_codepoint('\n'));
  CHECK_FALSE(android_is_printable_codepoint(0x01));  // Ctrl+A
  CHECK_FALSE(android_is_printable_codepoint(0x1F));
  CHECK_FALSE(android_is_printable_codepoint(0x7F));
  // KeyCharacterMap.COMBINING_ACCENT (bit 31) marks a dead key: its accent, not yet typed.
  CHECK_FALSE(android_is_printable_codepoint(0x80000000u | 0x00B4));
  CHECK_FALSE(android_is_printable_codepoint(0x110000));
}
