// Tier-1 coverage for hosts/shared/android/input_android.h (the Android platform
// layer's decisions that need no Session), theme_provider_android.h, and the
// bundled-file reader seam in resource_provider.h that the Android layer installs
// for the APK's assets. Only the emulator or a device produces the real input;
// the rules are pinned here, on every platform.

#include "neui_test.h"

#include "android/input_android.h"
#include "android/theme_provider_android.h"
#include "cursor_kind.h"
#include "resource_provider.h"
#include "wheel_direction.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

using namespace neui_detail;
using neui_test::Approx;

namespace {
  // AKEYCODE_* / AMETA_* as the NDK defines them (keys_android.h asserts them
  // against the headers on Android).
  constexpr int32_t AK_BACK = 4, AK_VOLUME_UP = 24, AK_A = 29, AK_C = 31, AK_Z = 54,
    AK_PERIOD = 56, AK_SHIFT_LEFT = 59, AK_TAB = 61, AK_ENTER = 66, AK_ESCAPE = 111,
    AK_CTRL_LEFT = 113, AK_META_LEFT = 117, AK_NUMPAD_4 = 148, AK_MEDIA_PLAY = 126;
  constexpr uint32_t META_SHIFT = 0x01, META_SHIFT_LEFT = 0x40, META_CTRL = 0x1000,
    META_CTRL_LEFT = 0x2000, META_META = 0x10000, META_ALT = 0x02, META_NUM_LOCK = 0x200000;
}

// ---- Keys --------------------------------------------------------------------

TEST_CASE("android_key_wanted: neui keys and typing keys are taken, system keys are not")
{
  CHECK(android_key_wanted(0, AK_A, 'a'));
  CHECK(android_key_wanted(0, AK_TAB, '\t'));        // a neui key, though not printable
  CHECK(android_key_wanted(0, AK_ESCAPE, 0));        // taken: its fallback would be Back
  CHECK(android_key_wanted(0, AK_SHIFT_LEFT, 0));    // the modifiers are keys
  CHECK(android_key_wanted(0, AK_PERIOD, '.'));      // no neui code, but it types
  CHECK(!android_key_wanted(0, AK_BACK, 0));         // Back is never a key
  CHECK(!android_key_wanted(0, AK_VOLUME_UP, 0));    // the system's
  CHECK(!android_key_wanted(0, AK_MEDIA_PLAY, 0));
  // Numpad 4 without Num Lock: no character, no neui key - Android's fallback
  // (DPAD_LEFT) only comes for an unhandled key.
  CHECK(!android_key_wanted(0, AK_NUMPAD_4, 0));
  CHECK(android_key_wanted(META_NUM_LOCK, AK_NUMPAD_4, '4'));
}

TEST_CASE("android_key_plan: a letter is KEYDOWN then KEYCHAR, its release KEYUP")
{
  auto d = android_key_plan(true, 0, AK_A, 0, 'a');
  CHECK(!d.drop);
  CHECK_EQ(d.key, (uint32_t)NEUI_KEY_A);
  CHECK_EQ(d.ch, (uint32_t)'a');
  CHECK_EQ(d.mods, 0u);
  CHECK(!d.modifier);
  auto shifted = android_key_plan(true, META_SHIFT | META_SHIFT_LEFT, AK_A, 0, 'A');
  CHECK_EQ(shifted.ch, (uint32_t)'A');
  CHECK_EQ(shifted.mods, (uint32_t)NEUI_KMOD_SHIFT);
  auto u = android_key_plan(false, 0, AK_A, 0, 'a');
  CHECK(!u.drop);
  CHECK_EQ(u.key, (uint32_t)NEUI_KEY_A);
  CHECK_EQ(u.ch, 0u);                    // a release types nothing
}

TEST_CASE("android_key_plan: a shortcut types nothing")
{
  auto c = android_key_plan(true, META_CTRL | META_CTRL_LEFT, AK_C, 0, 'c');
  CHECK_EQ(c.key, (uint32_t)NEUI_KEY_C);
  CHECK_EQ(c.mods, (uint32_t)NEUI_KMOD_CTRL);
  CHECK_EQ(c.ch, 0u);
  auto m = android_key_plan(true, META_META, AK_Z, 0, 'z');
  CHECK_EQ(m.ch, 0u);
  CHECK_EQ(m.mods, (uint32_t)NEUI_KMOD_META);
  // Alt is not a shortcut modifier here: Alt+key characters still type.
  auto alt = android_key_plan(true, META_ALT, AK_A, 0, 0xE5);
  CHECK_EQ(alt.ch, 0xE5u);
}

TEST_CASE("android_key_plan: a modifier alone is a key, its repeats are dropped")
{
  auto down = android_key_plan(true, META_SHIFT | META_SHIFT_LEFT, AK_SHIFT_LEFT, 0, 0);
  CHECK(!down.drop);
  CHECK(down.modifier);
  CHECK_EQ(down.key, (uint32_t)NEUI_KEY_SHIFT);
  CHECK_EQ(down.mods, (uint32_t)NEUI_KMOD_SHIFT);       // the state AFTER the press
  CHECK_EQ(down.ch, 0u);
  auto rep = android_key_plan(true, META_SHIFT | META_SHIFT_LEFT, AK_SHIFT_LEFT, 3, 0);
  CHECK(rep.drop);
  CHECK(android_key_plan(true, META_SHIFT | META_SHIFT_LEFT, AK_SHIFT_LEFT, 1, 0).drop);   // the first repeat too
  auto up = android_key_plan(false, 0, AK_SHIFT_LEFT, 0, 0);
  CHECK(!up.drop);
  CHECK_EQ(up.mods, 0u);
  // Ctrl's own press, with the meta state either already holding it or not
  // (the platform may build it either way, modifier_keys.h).
  CHECK_EQ(android_key_plan(true, 0, AK_CTRL_LEFT, 0, 0).mods, (uint32_t)NEUI_KMOD_CTRL);
  CHECK_EQ(android_key_plan(true, META_CTRL, AK_CTRL_LEFT, 0, 0).mods, (uint32_t)NEUI_KMOD_CTRL);
  CHECK_EQ(android_key_plan(true, META_META, AK_META_LEFT, 0, 0).key, (uint32_t)NEUI_KEY_COMMAND);
}

TEST_CASE("android_key_plan: a held key's repeat is another KEYDOWN + KEYCHAR")
{
  auto r = android_key_plan(true, 0, AK_A, 5, 'a');
  CHECK(!r.drop);
  CHECK_EQ(r.key, (uint32_t)NEUI_KEY_A);
  CHECK_EQ(r.ch, (uint32_t)'a');
  auto e = android_key_plan(true, 0, AK_ENTER, 2, '\n');
  CHECK_EQ(e.key, (uint32_t)NEUI_KEY_RETURN);
  CHECK_EQ(e.ch, 0u);                   // a control character is no KEYCHAR
}

TEST_CASE("android_key_plan: dead keys, Back and keys with nothing to say are dropped")
{
  // A dead accent comes back with KeyCharacterMap.COMBINING_ACCENT (bit 31).
  auto dead = android_key_plan(true, 0, AK_PERIOD, 0, 0x80000000u | 0x0301u);
  CHECK(dead.drop);
  CHECK(android_key_plan(true, 0, AK_BACK, 0, 0).drop);
  CHECK(android_key_plan(true, 0, AK_VOLUME_UP, 0, 0).drop);
  auto punct = android_key_plan(true, 0, AK_PERIOD, 0, '.');
  CHECK(!punct.drop);
  CHECK_EQ(punct.key, 0u);              // no neui key: KEYCHAR only
  CHECK_EQ(punct.ch, (uint32_t)'.');
}

// ---- Mouse buttons ----------------------------------------------------------

TEST_CASE("android_mouse_buttons: presses, releases, and a cancel that is no click")
{
  constexpr int DOWN = 0, UP = 1, MOVE = 2, CANCEL = 3, BUTTON_PRESS = 11;
  auto d = android_mouse_buttons(DOWN, 0x1);
  CHECK_EQ(d.buttons, 0x1u);
  CHECK(!d.cancel);
  CHECK_EQ(android_mouse_buttons(DOWN, 0).buttons, 0x1u);         // no state: primary
  CHECK_EQ(android_mouse_buttons(DOWN, 0x2).buttons, 0x2u);       // secondary alone
  CHECK_EQ(android_mouse_buttons(BUTTON_PRESS, 0x3).buttons, 0x3u);
  CHECK_EQ(android_mouse_buttons(MOVE, 0x1 | 0x8 | 0x20).buttons, 0x1u);   // back / stylus bits dropped
  auto u = android_mouse_buttons(UP, 0x1);                        // state may lag: UP releases all
  CHECK_EQ(u.buttons, 0u);
  CHECK(!u.cancel);
  auto c = android_mouse_buttons(CANCEL, 0x1);
  CHECK_EQ(c.buttons, 0u);
  CHECK(c.cancel);
}

// ---- Wheel ------------------------------------------------------------------

TEST_CASE("android_wheel_notches: signs follow the desktop's notches")
{
  auto up = android_wheel_notches(1.0f, 0.0f, 0);
  CHECK(up.dv == 1.0);
  CHECK(up.dh == 0.0);
  auto down = android_wheel_notches(-1.0f, 0.0f, 0);
  CHECK(down.dv == -1.0);
  // AXIS_HSCROLL +1 is right; a neui notch is + = left.
  auto right = android_wheel_notches(0.0f, 1.0f, 0);
  CHECK(right.dh == -1.0);
  CHECK(right.dv == 0.0);
  auto frac = android_wheel_notches(0.25f, 0.0f, 0);
  CHECK(frac.dv == Approx(0.25));
  auto nan = android_wheel_notches(std::nanf(""), 0.0f, 0);
  CHECK(nan.dv == 0.0);
}

TEST_CASE("android_wheel_notches: Shift turns a vertical notch horizontal, negated")
{
  // win32's flip: wheel up + Shift scrolls right (positive horizontal = left).
  auto su = android_wheel_notches(1.0f, 0.0f, META_SHIFT);
  CHECK(su.dv == 0.0);
  CHECK(su.dh == -1.0);
  auto sd = android_wheel_notches(-1.0f, 0.0f, META_SHIFT_LEFT);
  CHECK(sd.dh == 1.0);
  // A real horizontal component is left alone, Shift or not.
  auto both = android_wheel_notches(0.5f, 0.5f, META_SHIFT);
  CHECK(both.dv == Approx(0.5));
  CHECK(both.dh == Approx(-0.5));
}

TEST_CASE("android_wheel_notches + wheel_physical_delta: a value control sees the finger direction")
{
  // The flipped notch carries Shift in its buttonmap; wheel_direction.h undoes
  // the negation for a consumer with no horizontal axis.
  auto su = android_wheel_notches(1.0f, 0.0f, META_SHIFT);
  const int delta = static_cast<int>(su.dh);
  const uint32_t bm = android_buttonmap(0, META_SHIFT, false);
  CHECK((bm & NEUI_MK_SHIFT) != 0u);
  CHECK_EQ(wheel_physical_delta(delta, 1, bm, 0), 1);   // the physical up
}

// ---- Insets / density -------------------------------------------------------------

TEST_CASE("android_px_to_dp_cover: rounds up, exact quotients stay exact")
{
  CHECK_EQ(android_px_to_dp_cover(63, 2.625f), 24);   // a 24 dp status bar at 420 dpi
  CHECK_EQ(android_px_to_dp_cover(63, 2.75f), 23);    // 22.9 -> 23
  CHECK_EQ(android_px_to_dp_cover(36, 1.5f), 24);
  CHECK_EQ(android_px_to_dp_cover(37, 1.5f), 25);     // never under the bar
  CHECK_EQ(android_px_to_dp_cover(0, 2.0f), 0);
  CHECK_EQ(android_px_to_dp_cover(-5, 2.0f), 0);
  CHECK_EQ(android_px_to_dp_cover(10, 0.0f), 10);     // no density: px as they are
  // Up, also for a fraction below one half (61 / 2.625 = 23.2).
  CHECK_EQ(android_px_to_dp_cover(61, 2.625f), 24);
  // A whole quotient that float density makes a hair larger (1.3f is
  // 1.29999995): 13 px is 10 dp, not 11.
  CHECK_EQ(android_px_to_dp_cover(13, 1.3f), 10);
}

// ---- Assets -----------------------------------------------------------------------

TEST_CASE("android_asset_name: relative names are asset names, absolute ones are not")
{
  std::string n;
  CHECK(android_asset_name("myimage.png", n));
  CHECK_EQ(n, std::string("myimage.png"));
  CHECK(android_asset_name("components/knob.json", n));
  CHECK_EQ(n, std::string("components/knob.json"));
  CHECK(android_asset_name("./myimage@2x.png", n));
  CHECK_EQ(n, std::string("myimage@2x.png"));
  CHECK(android_asset_name("a//./b.png", n));
  CHECK_EQ(n, std::string("a/b.png"));
  CHECK(!android_asset_name("/system/fonts/Roboto-Regular.ttf", n));
  CHECK(n.empty());
  CHECK(!android_asset_name("../escape.png", n));
  CHECK(!android_asset_name("a/../../b", n));
  CHECK(!android_asset_name("", n));
  CHECK(!android_asset_name(nullptr, n));
  CHECK(!android_asset_name("./", n));
}

TEST_CASE("bundled_bytes_reader: asked first, then the file system; absent changes nothing")
{
  std::string out;
  // No reader: the plain read (a name that does not exist fails as before).
  CHECK(bundled_bytes_reader() == nullptr);
  CHECK(!read_file_bytes("no/such/file/anywhere.bin", out));
  static int asked = 0;
  bundled_bytes_reader() = [](const char* path, std::string& o) -> bool {
    ++asked;
    if (std::string(path) == "components/knob.json") { o = "{bundled}"; return true; }
    o = "garbage left behind";   // a miss must not leak into the result
    return false;
  };
  CHECK(read_file_bytes("components/knob.json", out));
  CHECK_EQ(out, std::string("{bundled}"));
  CHECK(!read_file_bytes("no/such/file/anywhere.bin", out));
  CHECK(out.empty());
  CHECK_EQ(asked, 2);
  // The ResourceProvider route (component JSON, sidecars, a client-served
  // font's fallback) reaches it. A font by file path goes to the backend's
  // register_font_file instead, which on Android reads through
  // read_file_bytes too (backends/hwui/hwui_backend.cpp); the emulator
  // harness checks that one with a font packed into the APK.
  ResourceProvider rp;
  CHECK(rp.read_bytes(NEUI_RESOURCE_KIND_COMPONENT, "components/knob.json", out));
  CHECK_EQ(out, std::string("{bundled}"));
  bundled_bytes_reader() = nullptr;
}

namespace {
  // A writable scratch file for the order checks below: the first directory
  // that takes it (the test runs on the desktop, under ctest's emulator
  // wrapper on Android, and in a browser's in-memory file system).
  std::string scratch_file(const char* name, const char* content)
  {
    std::error_code ec;
    const std::string tmp = std::filesystem::temp_directory_path(ec).string();
    const char* env = std::getenv("TMPDIR");
    const std::string dirs[] = { ec ? std::string() : tmp, env ? env : "", "/data/local/tmp",
                                 "/tmp", "." };
    for (const std::string& d : dirs) {
      if (d.empty()) continue;
      std::string path = (std::filesystem::path(d) / name).string();
      if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
        const bool ok = std::fputs(content, f) >= 0;
        std::fclose(f);
        if (ok) return path;
      }
    }
    return {};
  }
}

TEST_CASE("bundled_bytes_reader: wins over a file of the same name; an empty answer falls through")
{
  const std::string path = scratch_file("neui_bundle_order_probe.txt", "from the file");
  if (path.empty()) {
    // Nowhere to write a file: the order cannot be checked here (skipped, not
    // failed - the bundle-only half above still ran).
    std::printf("  (skipped: no writable directory for a scratch file)\n");
    return;
  }
  std::string out;
  CHECK(read_file_bytes(path.c_str(), out));
  CHECK_EQ(out, std::string("from the file"));        // no reader: the file
  static std::string served;
  bundled_bytes_reader() = [](const char*, std::string& o) -> bool { o = served; return true; };
  served = "from the bundle";
  CHECK(read_file_bytes(path.c_str(), out));
  CHECK_EQ(out, std::string("from the bundle"));      // asked first
  served = "";                                        // "found", but empty
  CHECK(read_file_bytes(path.c_str(), out));
  CHECK_EQ(out, std::string("from the file"));        // not an answer: the file
  bundled_bytes_reader() = nullptr;
  std::remove(path.c_str());
}

// ---- Cursor ------------------------------------------------------------------------

TEST_CASE("android_pointer_icon: neui cursor kinds -> PointerIcon types")
{
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_DEFAULT), 1000);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_ARROW), 1000);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_IBEAM), 1008);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_HAND), 1002);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_OPEN_HAND), 1020);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_CLOSED_HAND), 1021);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_EW_RESIZE), 1014);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_NS_RESIZE), 1015);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_NESW_RESIZE), 1016);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_NWSE_RESIZE), 1017);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_MOVE), 1013);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_WAIT), 1004);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_PROGRESS), 1004);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_HELP), 1003);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_CROSSHAIR), 1007);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_NOT_ALLOWED), 1012);
  CHECK_EQ(android_pointer_icon(NEUI_CURSOR_NONE), 0);
  CHECK_EQ(android_pointer_icon(999), 1000);
}

// ---- Touch --------------------------------------------------------------------------

TEST_CASE("touch_immediate_down_type: iOS's immediate-DOWN set")
{
  CHECK(touch_immediate_down_type(NEUI_W_KNOB));
  CHECK(touch_immediate_down_type(NEUI_W_SLIDER));
  CHECK(touch_immediate_down_type(NEUI_W_CUSTOMDRAW));
  CHECK(touch_immediate_down_type(NEUI_W_INPUTBOX));
  CHECK(touch_immediate_down_type(NEUI_W_MULTILINE));
  CHECK(!touch_immediate_down_type(NEUI_W_BUTTON));
  CHECK(!touch_immediate_down_type(NEUI_W_LISTBOX));
  CHECK(!touch_immediate_down_type(NEUI_W_GRID));
  CHECK(!touch_immediate_down_type(nullptr));
}

TEST_CASE("TouchFling: at 1/60 s per step it is iOS's glide")
{
  TouchFling f;
  CHECK(f.start(600.0, 0.0));
  double dx = 0, dy = 0;
  CHECK(!f.step(1.0 / 60.0, dx, dy));
  CHECK(dx == Approx(10.0));            // v * dt with the velocity before the decay
  CHECK(dy == 0.0);
  CHECK(f.vx == Approx(570.0));         // * 0.95
  // It ends once both axes are at or below 6 px/s, and the total distance is
  // the geometric sum v dt / (1 - 0.95) less the part below the cutoff.
  double total = dx;
  int steps = 1;
  bool spent = false;
  while (!spent && steps < 1000) { spent = f.step(1.0 / 60.0, dx, dy); total += dx; ++steps; }
  CHECK(spent);
  CHECK(!f.active);
  CHECK(total > 190.0);
  CHECK(total < 200.0);                 // 600/60/0.05 = 200
  CHECK(steps < 100);                   // 600 -> 6 px/s takes ln(100)/-ln(0.95) = 90 steps
}

TEST_CASE("TouchFling: a slow release does not glide, a late tick is a longer step")
{
  TouchFling f;
  CHECK(!f.start(5.0, -5.0));
  CHECK(!f.active);
  double dx = 1, dy = 1;
  CHECK(f.step(0.016, dx, dy));
  CHECK(dx == 0.0);
  CHECK(f.start(0.0, -300.0));
  CHECK(!f.step(2.0 / 60.0, dx, dy));  // two frames' worth in one tick
  CHECK(dy == Approx(-10.0));
  CHECK(f.vy == Approx(-300.0 * 0.95 * 0.95));
  CHECK(!f.step(5.0, dx, dy));          // a stall counts as k_max_dt
  CHECK(dy == Approx(-300.0 * 0.95 * 0.95 * TouchFling::k_max_dt));
  CHECK(f.start(std::nan(""), 100.0));
  CHECK(f.vx == 0.0);
}

// ---- Theme ---------------------------------------------------------------------------

TEST_CASE("theme_apply_android_night: switches the default palette once per change")
{
  Palette saved = mutable_current_palette();
  mutable_current_palette() = default_dark_palette();
  const uint32_t v0 = mutable_current_palette().version;
  CHECK(!theme_apply_android_night(true));                // already dark
  CHECK_EQ(mutable_current_palette().version, v0);
  CHECK(theme_apply_android_night(false));
  CHECK(!mutable_current_palette().is_dark);
  CHECK_EQ(mutable_current_palette().version, v0 + 1);    // caches notice
  CHECK(!theme_apply_android_night(false));
  CHECK(theme_apply_android_night(true));
  CHECK(mutable_current_palette().is_dark);
  CHECK_EQ(mutable_current_palette().version, v0 + 2);
  mutable_current_palette() = saved;
}
