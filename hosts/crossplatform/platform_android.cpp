// Android platform layer for the crossplatform host (plans/android-host.md).
//
// Stage 1: a stub. Every function is a no-op over the null backend, exactly
// as platform_null.cpp, so that the tree configures and builds with the NDK
// and its Tier-1 tests run on a device. Windows, input and the HWUI backend
// arrive in the later stages of the plan.

#include "host.h"
#include "platform.h"
#include <neui/neui.h>

// Full DataItem definition for the item-based clipboard stubs below.
#include "../shared/clipboard_item.h"

// Include the null backend.
#include "../../backends/null/null_backend.h"

namespace xpl_host
{
  void platform_init() {}

  neui_render_backend_t* platform_get_backend()
  {
    return neui_null_backend::get_backend();
  }

  void platform_create_appwindow(Session* /*session*/, uint32_t /*widget_index*/,
                                  WidgetData& /*wd*/) {}

  void platform_create_plugwindow(Session* /*session*/, uint32_t /*widget_index*/,
                                   WidgetData& /*wd*/) {}

  void platform_create_dialog(Session* /*session*/, uint32_t /*widget_index*/,
                               WidgetData& /*wd*/, void* /*owner_native*/) {}

  void platform_destroy_window(WidgetData& /*wd*/) {}

  void platform_show_window(void* /*native_handle*/) {}
  void platform_hide_window(void* /*native_handle*/) {}

  void platform_set_window_enabled(void* /*native_handle*/, bool /*enabled*/) {}
  void platform_activate_window(void* /*native_handle*/) {}

  void platform_set_window_title(void* /*native_handle*/, const char* /*text*/) {}

  void platform_set_window_pos(void* /*native_handle*/,
                                int /*x*/, int /*y*/, int /*w*/, int /*h*/,
                                uint32_t /*dpi*/) {}

  void platform_post_close(void* /*native_handle*/) {}

  float platform_get_scale_factor(void* /*native_handle*/) { return 1.0f; }

  void platform_invalidate(void* /*native_handle*/) {}
  // No windows and no paint path, so there is nothing to force.
  void platform_force_paint(void* /*native_handle*/) {}
  void platform_invalidate_rect(void* /*native_handle*/, int, int, int, int) {}

  bool platform_run() { return true; }
  bool platform_pump_once() { return true; }
  bool platform_run_modal_until(bool* /*keep_running*/) { return true; }
  void platform_wake_event_pump() {}

  // DAW-embedding seams - no native windows, so nothing to embed into.
  void platform_set_embed_parent(Session* session, uint32_t widget_index,
                                 void* native_parent)
  {
    if (!session) return;
    auto* wd = session->get_widget(widget_index);
    if (wd) wd->embed_parent = reinterpret_cast<uintptr_t>(native_parent);
  }
  int  platform_embed_event_fd(void* /*native_handle*/) { return -1; }
  void platform_embed_pump_and_tick(void* /*native_handle*/) {}

  // Menu bar - all no-ops on non-Windows platforms.
  bool  platform_menubar_in_frame()                                                     { return false; }
  int   platform_frame_extra_top_inset(void* /*nh*/, bool /*has_menubar*/)              { return 0; }
  void* platform_menubar_create(uint32_t /*widget_id*/)                                 { return nullptr; }
  void  platform_menubar_destroy(void* /*hmenu*/)                                       {}
  void  platform_menubar_attach(void* /*frame*/, void* /*hmenu*/)                       {}
  void  platform_menubar_refresh(void* /*frame*/)                                       {}
  void* platform_menubar_add_popup(void* /*hmenu*/, const char* /*text*/)               { return nullptr; }
  void  platform_menubar_add_item(void* /*hmenu*/, uint32_t /*cmd*/, const char* /*t*/) {}
  void  platform_menubar_add_separator(void* /*hmenu*/, uint32_t /*cmd*/)               {}
  void  platform_menubar_remove_popup(void* /*hmenu*/, void* /*sub*/)                   {}
  void  platform_menubar_remove_item(void* /*hmenu*/, uint32_t /*cmd*/)                 {}
  void  platform_menubar_enable_item(void* /*hmenu*/, uint32_t /*cmd*/, bool /*en*/)    {}
  void  platform_menubar_enable_popup(void* /*hmenu*/, void* /*sub*/, bool /*en*/)      {}
  void  platform_menubar_check_item(void* /*hmenu*/, uint32_t /*cmd*/, bool /*chk*/)    {}
  void  platform_menubar_set_item_text(void* /*hmenu*/, uint32_t /*cmd*/, const char* /*t*/) {}
  void  platform_menubar_set_item_shortcut(void* /*hmenu*/, uint32_t /*cmd*/,
                                            uint32_t /*mods*/, uint32_t /*key*/)        {}

  void platform_set_window_icon(WidgetData& /*wd*/, const char* /*path*/) {}
  void platform_apply_size_constraints(void* /*nh*/, int /*minw*/, int /*minh*/,
                                        int /*maxw*/, int /*maxh*/) {}

  uint8_t* platform_load_image(const char* /*path*/,
                                uint32_t* /*width_out*/, uint32_t* /*height_out*/)
  {
    return nullptr;
  }

  uint8_t* platform_load_image_bytes(const uint8_t* /*data*/, size_t /*len*/,
                                      uint32_t* /*width_out*/,
                                      uint32_t* /*height_out*/)
  {
    return nullptr;   // no decoder on the null platform
  }

  void platform_free_image(uint8_t* /*pixels*/) {}

  // System clipboard - no-ops on platforms without one.
  bool platform_clipboard_set_text(const char* /*utf8*/, uint32_t /*length*/) { return false; }
  int  platform_clipboard_get_text(char* /*buf*/, int /*buflen*/)             { return 0;     }
  bool platform_clipboard_has_text()                                          { return false; }
  void platform_clipboard_set_primary(const char* /*u*/, uint32_t /*l*/)      {}
  int  platform_clipboard_get_primary(char* /*b*/, int /*n*/)                 { return 0; }
  bool platform_clipboard_write_item(const neui_detail::DataItem& /*item*/)   { return false; }
  bool platform_clipboard_read_item(neui_detail::DataItem& /*item*/)          { return false; }

  // Drag & drop - no-op on platforms without window-system DnD support.
  bool platform_dnd_register_window(void* /*native_handle*/, void* /*session_ptr*/,
                                     uint32_t /*frame_widget_id*/)            { return false; }
  void platform_dnd_accepted_formats_changed(void*, void*, uint32_t) {}   // the OS needs no per-type registration
  void platform_dnd_unregister_window(void* /*native_handle*/)                {}
  uint32_t platform_dnd_begin_drag(void* /*native_handle*/,
                                     neui_detail::DataItem* /*item*/,
                                     uint32_t /*allowed_actions*/,
                                     void* /*preview_native*/,
                                     int /*hot_x*/, int /*hot_y*/)            { return 0;     }
  void*    platform_make_drag_preview(const uint8_t* /*bgra_premul*/,
                                       uint32_t /*w_px*/, uint32_t /*h_px*/,
                                       float /*scale*/)                       { return nullptr; }
  bool     platform_dnd_update_drag_preview(void* /*preview_native*/,
                                              int /*hot_x*/, int /*hot_y*/)   { return false; }

  void     platform_set_cursor(int /*kind*/)                                  {}

  // No pointer warping: the null platform has no mouse cursor to pin, so relative
  // (unbounded) pointer mode reports unsupported and NEUI_API_POINTER's
  // begin_relative returns false. A client's drag then behaves as an ordinary
  // bounded one rather than silently doing nothing.
  bool platform_supports_relative_pointer()                                   { return false; }
  bool platform_begin_relative_pointer(void*, int*, int*)                     { return false; }
  void platform_end_relative_pointer(void*, int, int)                         {}
  // No event loop on the null platform, so nothing can drive a tick; add_timer
  // still returns an id and the table stays consistent, it just never fires.
  // null: no input at all, so the zoom would only skew paint.
  bool platform_supports_ui_scale() { return false; }
  // No surface, no input: nothing to route.
  bool platform_supports_tree_popup() { return false; }

  // Popup surfaces: no windows at all here, so the in-frame backing is the only
  // possible one and every seam below is inert. The TYPE still exists and
  // NEUI_API_POPUP still answers - see docs/popup-surfaces.md for why a client
  // must never have to ask "does this platform have popups" and fork its UI.
  bool platform_supports_popup_surface() { return false; }

  void platform_get_work_area(void* /*near_native*/,
                              int* x, int* y, int* w, int* h)
  {
    // A plausible box rather than zeros: the contract is that clamping never
    // collapses to 0x0, even where there is no screen to measure.
    if (x) *x = 0;
    if (y) *y = 0;
    if (w) *w = 1024;
    if (h) *h = 768;
  }

  void platform_client_to_screen(void* /*native_handle*/, int lx, int ly,
                                 int* sx, int* sy)
  {
    if (sx) *sx = lx;
    if (sy) *sy = ly;
  }

  void platform_get_pointer_pos(int* sx, int* sy)
  {
    if (sx) *sx = 0;
    if (sy) *sy = 0;
  }

  void platform_create_popup_surface(Session*, uint32_t, WidgetData&, void*) {}
  void platform_show_popup_surface(void*, void*, int, int, int, int, float) {}
  void platform_hide_popup_surface(void*, void*) {}
  void platform_popup_grab_begin(Session*, void*) {}
  void platform_popup_grab_end(Session*) {}

  void     platform_timer_start(Session*, uint32_t)                            {}
  void     platform_timer_stop(Session*)                                       {}

  // Accessibility: no surface, so no provider and nothing to notify. The
  // declarations a client makes are still stored (they live in the widget's
  // attribute bag) and simply go unread.
  void platform_a11y_notify(void*, uint32_t, int)                              {}
  void platform_a11y_announce(void*, const char*, bool)                        {}
  bool platform_a11y_is_listening()                                { return false; }

  // Toast animation - no platform timer on the null host; toasts will
  // still paint a single frame if the client invalidates manually.
  void platform_start_toast_animation(void* /*native_handle*/)                {}
  void platform_stop_toast_animation(void* /*native_handle*/)                 {}
  void platform_set_animation_timer(void* /*native_handle*/, uint32_t /*ms*/) {}
  bool platform_reduced_motion()                                              { return false; }
  uint64_t platform_now_ms()                                                  { return 0; }

  // No surface to show a message box on; 0 = failure per the contract.
  int platform_message_box(void* /*native_handle*/, const char* /*text*/,
                           const char* /*caption*/, uint32_t /*flags*/)       { return 0; }

  // No file-dialog surface either. -1 (not 0) so the client can tell this
  // apart from a cancel and fall back to its own path entry.
  int platform_file_dialog(void* /*native_handle*/, int /*save*/,
                           const neui_file_dialog_t* /*desc*/,
                           neui_file_path_cb /*cb*/, void* /*userdata*/)      { return -1; }

} // namespace xpl_host

