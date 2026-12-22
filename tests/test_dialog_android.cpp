// Tier-1 coverage for hosts/shared/android/dialog_android.h: the blocking-UI
// decisions of the Android platform layer (Stage 4) that need no Session - a
// DIALOG window's size, a message box as an AlertDialog, and what Back closes
// first. Only the emulator or a device shows the windows; the rules are
// pinned here, on every platform.

#include "neui_test.h"

#include "android/dialog_android.h"

#include <limits>
#include <string>

using namespace neui_detail;

// ---- Dialog size ----------------------------------------------------------------

TEST_CASE("android_dialog_size: the create size in dp becomes px at the density")
{
  // 336 x 140 dp at 2.625 (420 dpi) on a 1080 x 2400 px area: fits.
  auto r = android_dialog_size(336, 140, 2.625f, 1080, 2400);
  CHECK(r.w_px == 882);
  CHECK(r.h_px == 368);   // 367.5 rounds up
  CHECK(!r.clamped);
  // Density 1: px = dp.
  r = android_dialog_size(200, 100, 1.0f, 800, 600);
  CHECK(r.w_px == 200);
  CHECK(r.h_px == 100);
  CHECK(!r.clamped);
}

TEST_CASE("android_dialog_size: a dialog larger than the display is clamped, margin kept")
{
  // 600 dp wide at 2.625 = 1575 px on a 1080 px wide area: 1080 - 2 * 42 = 996.
  auto r = android_dialog_size(600, 140, 2.625f, 1080, 2400);
  CHECK(r.w_px == 996);
  CHECK(r.h_px == 368);
  CHECK(r.clamped);
  // Both axes.
  r = android_dialog_size(2000, 2000, 1.0f, 800, 600);
  CHECK(r.w_px == 800 - 32);
  CHECK(r.h_px == 600 - 32);
  CHECK(r.clamped);
  // Exactly at the limit is not clamped.
  r = android_dialog_size(768, 568, 1.0f, 800, 600);
  CHECK(!r.clamped);
  CHECK(r.w_px == 768);
}

TEST_CASE("android_dialog_size: degenerate inputs")
{
  // Unknown area: no clamp.
  auto r = android_dialog_size(5000, 4000, 1.0f, 0, -1);
  CHECK(r.w_px == 5000);
  CHECK(r.h_px == 4000);
  CHECK(!r.clamped);
  // Zero / negative sizes are 1 dp; a bad density is 1.
  r = android_dialog_size(0, -5, 0.0f, 800, 600);
  CHECK(r.w_px == 1);
  CHECK(r.h_px == 1);
  // An area smaller than the margins: the area itself, not zero.
  r = android_dialog_size(100, 100, 1.0f, 20, 10);
  CHECK(r.w_px == 20);
  CHECK(r.h_px == 10);
  CHECK(r.clamped);
}

TEST_CASE("android_dialog_size: rounding, not truncation, for sizes and the margin")
{
  // 141 dp at 1.5 = 211.5 px: rounds to 212.
  auto r = android_dialog_size(141, 100, 1.5f, 0, 0);
  CHECK(r.w_px == 212);
  CHECK(r.h_px == 150);
  // The margin at 1.3: 16 dp = 20.8 px, rounded to 21 - the limit is 800 - 42.
  r = android_dialog_size(1000, 100, 1.3f, 800, 0);
  CHECK(r.w_px == 758);
  CHECK(r.clamped);
}

TEST_CASE("android_dialog_size: a non-finite density is 1, a negative margin is none")
{
  auto r = android_dialog_size(100, 50, std::numeric_limits<float>::infinity(), 0, 0);
  CHECK(r.w_px == 100);
  CHECK(r.h_px == 50);
  r = android_dialog_size(100, 50, std::numeric_limits<float>::quiet_NaN(), 0, 0);
  CHECK(r.w_px == 100);
  // -10 dp is taken as 0: the limit is the area itself, not 20 px past it.
  r = android_dialog_size(900, 100, 1.0f, 800, 600, -10);
  CHECK(r.w_px == 800);
  CHECK(r.clamped);
}

// ---- Message box ------------------------------------------------------------------

TEST_CASE("android_msgbox: each button set on the AlertDialog slots, by meaning")
{
  auto m = android_msgbox(NEUI_MB_OK);
  CHECK(m.id[k_msgbox_positive] == NEUI_ID_OK);
  CHECK(m.id[k_msgbox_negative] == 0);
  CHECK(m.id[k_msgbox_neutral] == 0);
  CHECK(m.back_result == NEUI_ID_OK);   // a sole OK is the cancel button
  CHECK(m.cancel_on_outside);

  m = android_msgbox(NEUI_MB_OKCANCEL);
  CHECK(m.id[k_msgbox_positive] == NEUI_ID_OK);
  CHECK(m.id[k_msgbox_negative] == NEUI_ID_CANCEL);
  CHECK(m.back_result == NEUI_ID_CANCEL);

  m = android_msgbox(NEUI_MB_ABORTRETRYIGNORE);
  CHECK(m.id[k_msgbox_positive] == NEUI_ID_RETRY);
  CHECK(m.id[k_msgbox_negative] == NEUI_ID_ABORT);
  CHECK(m.id[k_msgbox_neutral] == NEUI_ID_IGNORE);
  CHECK(m.back_result == 0);            // no Cancel: Back returns 0
  CHECK(!m.cancel_on_outside);          // and a tap outside does nothing

  m = android_msgbox(NEUI_MB_YESNOCANCEL);
  CHECK(m.id[k_msgbox_positive] == NEUI_ID_YES);
  CHECK(m.id[k_msgbox_negative] == NEUI_ID_NO);
  CHECK(m.id[k_msgbox_neutral] == NEUI_ID_CANCEL);
  CHECK(m.back_result == NEUI_ID_CANCEL);
  CHECK(m.cancel_on_outside);

  m = android_msgbox(NEUI_MB_YESNO);
  CHECK(m.id[k_msgbox_positive] == NEUI_ID_YES);
  CHECK(m.id[k_msgbox_negative] == NEUI_ID_NO);
  CHECK(m.back_result == 0);
  CHECK(!m.cancel_on_outside);

  m = android_msgbox(NEUI_MB_RETRYCANCEL);
  CHECK(m.id[k_msgbox_positive] == NEUI_ID_RETRY);
  CHECK(m.id[k_msgbox_negative] == NEUI_ID_CANCEL);
  CHECK(m.back_result == NEUI_ID_CANCEL);

  m = android_msgbox(NEUI_MB_CANCELTRYCONTINUE);
  CHECK(m.id[k_msgbox_positive] == NEUI_ID_CONTINUE);
  CHECK(m.id[k_msgbox_negative] == NEUI_ID_CANCEL);
  CHECK(m.id[k_msgbox_neutral] == NEUI_ID_TRYAGAIN);
  CHECK(m.back_result == NEUI_ID_CANCEL);
}

TEST_CASE("android_msgbox: labels, icon and the default button")
{
  auto m = android_msgbox(NEUI_MB_YESNOCANCEL | NEUI_MB_ICONWARNING | NEUI_MB_DEFBUTTON1);
  CHECK(std::string(m.label[k_msgbox_positive]) == "Yes");
  CHECK(std::string(m.label[k_msgbox_neutral]) == "Cancel");
  CHECK(m.icon == NEUI_MB_ICONWARNING);
  CHECK(m.default_slot == k_msgbox_positive);
  // DEFBUTTON2 of Yes / No / Cancel is No: the negative slot.
  m = android_msgbox(NEUI_MB_YESNOCANCEL | NEUI_MB_DEFBUTTON2);
  CHECK(m.default_slot == k_msgbox_negative);
  // DEFBUTTON3 is Cancel: the neutral slot.
  m = android_msgbox(NEUI_MB_YESNOCANCEL | NEUI_MB_DEFBUTTON3);
  CHECK(m.default_slot == k_msgbox_neutral);
  // DEFBUTTON1 of Cancel / Try Again / Continue is Cancel: the negative slot.
  m = android_msgbox(NEUI_MB_CANCELTRYCONTINUE);
  CHECK(m.default_slot == k_msgbox_negative);
  // A default past the set's last button is the first (msgbox_parse).
  m = android_msgbox(NEUI_MB_OK | NEUI_MB_DEFBUTTON3);
  CHECK(m.default_slot == k_msgbox_positive);
  // An unknown button set is OK.
  m = android_msgbox(0x000Fu);
  CHECK(m.id[k_msgbox_positive] == NEUI_ID_OK);
  CHECK(m.icon == 0);
}

// ---- Back -------------------------------------------------------------------------

TEST_CASE("android_back_action: a waiting message box first, then popups, the top modal dialog, the frame")
{
  using A = AndroidBackAction;
  CHECK(android_back_action(true, true, true, true, true, true) == A::CancelMessageBox);
  CHECK(android_back_action(true, false, false, false, false, false) == A::CancelMessageBox);
  CHECK(android_back_action(false, false, false, false, false, false) == A::CloseFrame);
  CHECK(android_back_action(false, false, false, false, false, true) == A::CloseTopDialog);
  CHECK(android_back_action(false, false, false, false, true, true) == A::CloseCombo);
  CHECK(android_back_action(false, false, false, true, true, true) == A::CloseMenubarMenu);
  CHECK(android_back_action(false, false, true, true, true, true) == A::CloseOverlayPopup);
  CHECK(android_back_action(false, true, true, true, true, true) == A::ClosePopupMenu);
  // Each one alone.
  CHECK(android_back_action(false, true, false, false, false, false) == A::ClosePopupMenu);
  CHECK(android_back_action(false, false, false, true, false, false) == A::CloseMenubarMenu);
  CHECK(android_back_action(false, false, false, false, true, false) == A::CloseCombo);
}
