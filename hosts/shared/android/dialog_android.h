#pragma once

#include <neui/d/notify.h>

#include <cmath>
#include <cstdint>

#include "../message_box_painted.h"

// The blocking-UI decisions of the Android platform layer (hosts/crossplatform/
// platform_android.cpp, Stage 4 of plans/android-host.md) that need no Session
// and no JNI, kept here so they are Tier-1 tested on every platform
// (tests/test_dialog_android.cpp). Like input_android.h this header is not
// platform-guarded and includes no SDK header.
//
//   - android_dialog_size: a DIALOG's create size (logical px = dp) as the px
//     size of its android.app.Dialog window, clamped to the display.
//   - android_msgbox: a NEUI_MB_* message box as an AlertDialog's three button
//     slots, what Back and a tap outside return, and the default button.
//   - android_back_action: what the system Back closes first.

namespace neui_detail
{
  // ---- DIALOG window size ------------------------------------------------------

  // The space a dialog window keeps from each edge of the area it may use
  // (the display minus the system bars and the cutout), in dp: a dialog the
  // size of the screen still reads as a dialog over its owner.
  constexpr int k_android_dialog_margin_dp = 16;

  struct AndroidDialogSize
  {
    int  w_px    = 1;
    int  h_px    = 1;
    bool clamped = false;   // smaller than asked for (the frame gets a RESIZE)
  };

  // `w_dp` x `h_dp`: the dialog's create size, its logical client area (1
  // logical px = 1 dp, as for every frame on Android). `avail_*_px`: the area
  // the window may use, in physical px (<= 0: unknown, no clamp). A size below
  // 1 dp is taken as 1 dp. Called from the UI thread through JNI
  // (NeuiBridge.nativeDialogSize): a pure function of its arguments.
  inline AndroidDialogSize android_dialog_size(int w_dp, int h_dp, float density,
                                               int avail_w_px, int avail_h_px,
                                               int margin_dp = k_android_dialog_margin_dp)
  {
    AndroidDialogSize r;
    if (!(density > 0.0f) || !std::isfinite(density)) density = 1.0f;
    if (w_dp < 1) w_dp = 1;
    if (h_dp < 1) h_dp = 1;
    if (margin_dp < 0) margin_dp = 0;
    r.w_px = static_cast<int>(std::lround(static_cast<double>(w_dp) * density));
    r.h_px = static_cast<int>(std::lround(static_cast<double>(h_dp) * density));
    if (r.w_px < 1) r.w_px = 1;
    if (r.h_px < 1) r.h_px = 1;
    const int margin_px = static_cast<int>(std::lround(static_cast<double>(margin_dp) * density));
    auto clamp = [&](int& v, int avail) {
      if (avail <= 0) return;
      int limit = avail - 2 * margin_px;
      if (limit < 1) limit = avail;          // a tiny area: no margin rather than nothing
      if (limit < 1) limit = 1;
      if (v > limit) { v = limit; r.clamped = true; }
    };
    clamp(r.w_px, avail_w_px);
    clamp(r.h_px, avail_h_px);
    return r;
  }

  // ---- Message box --------------------------------------------------------------

  // AlertDialog's button slots, in Android's order of meaning: the positive
  // (affirmative) button sits at the right, the negative (dismissive) one left
  // of it, the neutral one at the far left. The Win32 button sets map onto
  // them by meaning, not by position: Cancel is always the negative button,
  // the action the box asks about the positive one.
  enum AndroidMsgBoxSlot : int { k_msgbox_positive = 0, k_msgbox_negative = 1, k_msgbox_neutral = 2 };

  struct AndroidMsgBox
  {
    int         id[3]    = { 0, 0, 0 };            // NEUI_ID_* per slot, 0 = no button there
    const char* label[3] = { nullptr, nullptr, nullptr };
    // Back dismisses every box (it must never trap the user): it returns the
    // box's cancel result - its Cancel button, a sole OK, else 0 (no button
    // means "cancel" there; the Linux and web boxes return 0 for closing such
    // a box too). A tap outside only dismisses a box that has a cancel button.
    int         back_result   = 0;
    bool        cancel_on_outside = false;
    int         default_slot  = k_msgbox_positive;  // NEUI_MB_DEFBUTTON*: focused for Enter
    uint32_t    icon          = 0;                  // NEUI_MB_ICON* nibble or 0
  };

  inline AndroidMsgBox android_msgbox(uint32_t flags)
  {
    const MsgBoxSpec spec = msgbox_parse(flags);
    AndroidMsgBox m;
    m.icon = spec.icon;
    auto put = [&](int slot, int button) {
      if (button < 0 || button >= spec.count) return;
      m.id[slot]    = spec.btn[button].id;
      m.label[slot] = spec.btn[button].label;
    };
    // Indices into msgbox_parse's Win32 visual order.
    switch (flags & 0x000Fu) {
      default:
      case NEUI_MB_OK:                put(k_msgbox_positive, 0); break;                   // OK
      case NEUI_MB_OKCANCEL:          put(k_msgbox_positive, 0); put(k_msgbox_negative, 1); break;
      case NEUI_MB_ABORTRETRYIGNORE:  // Retry / Abort / Ignore
        put(k_msgbox_positive, 1); put(k_msgbox_negative, 0); put(k_msgbox_neutral, 2); break;
      case NEUI_MB_YESNOCANCEL:       // Yes / No / Cancel
        put(k_msgbox_positive, 0); put(k_msgbox_negative, 1); put(k_msgbox_neutral, 2); break;
      case NEUI_MB_YESNO:             put(k_msgbox_positive, 0); put(k_msgbox_negative, 1); break;
      case NEUI_MB_RETRYCANCEL:       put(k_msgbox_positive, 0); put(k_msgbox_negative, 1); break;
      case NEUI_MB_CANCELTRYCONTINUE: // Continue / Cancel / Try Again
        put(k_msgbox_positive, 2); put(k_msgbox_negative, 0); put(k_msgbox_neutral, 1); break;
    }
    m.back_result       = spec.cancel_index >= 0 ? spec.btn[spec.cancel_index].id : 0;
    m.cancel_on_outside = spec.cancel_index >= 0;
    const int def_id = spec.btn[spec.def_index].id;
    for (int s = 0; s < 3; ++s)
      if (m.id[s] == def_id && def_id != 0) m.default_slot = s;
    return m;
  }

  // ---- Back ----------------------------------------------------------------------

  // What the system Back does, in this order: a message box still waiting for
  // an answer is cancelled (it takes Back itself while its window has the
  // focus; this covers a Back that reached a neui window first - the box's
  // window not focused yet, or a box with no Activity to show it on); an open
  // popup menu (the tree
  // popup that popup_menu / popup_tree_menu use, or the older overlay), an
  // open menubar menu, an open combo list - each is closed and nothing else
  // happens; else the topmost modal DIALOG gets a close request (its APP_QUIT
  // veto applies), else the frame the Back was delivered to does.
  enum class AndroidBackAction
  {
    CancelMessageBox,  // the newest waiting box returns its Back result
    ClosePopupMenu,    // Session::close_tree_popup
    CloseOverlayPopup, // the overlay popup_menu (Session::handle_popup_key(Esc))
    CloseMenubarMenu,  // Session::close_menubar_menu
    CloseCombo,        // Session::close_combo
    CloseTopDialog,    // a close request to the topmost modal DIALOG
    CloseFrame,        // a close request to the frame Back came to
  };

  inline AndroidBackAction android_back_action(bool message_box_up, bool tree_popup_open,
                                               bool overlay_popup_open, bool menubar_menu_open,
                                               bool combo_open, bool modal_dialog_up)
  {
    if (message_box_up)     return AndroidBackAction::CancelMessageBox;
    if (tree_popup_open)    return AndroidBackAction::ClosePopupMenu;
    if (overlay_popup_open) return AndroidBackAction::CloseOverlayPopup;
    if (menubar_menu_open)  return AndroidBackAction::CloseMenubarMenu;
    if (combo_open)         return AndroidBackAction::CloseCombo;
    if (modal_dialog_up)    return AndroidBackAction::CloseTopDialog;
    return AndroidBackAction::CloseFrame;
  }
} // namespace neui_detail
