#pragma once
#include <cstddef>   // size_t - <cstdint> is NOT required to declare ::size_t
                     // (libstdc++ does not; MSVC / libc++ happen to, which is why
                     // platform_load_image_bytes below only broke on the GCC job)
#include <cstdint>
#include <neui/neui.h>

// enum neui_cursor_kind - the cursor shape set, shared with the native win32
// host and with the public NEUI_ATTR_CURSOR string attribute.
#include "cursor_kind.h"

// Forward-declarations for shared data-item types (defined in
// hosts/shared/clipboard_item.h). Decoupled here to keep platform.h light;
// implementation files include the full definition.
namespace neui_detail { class DataItem; }

// Platform abstraction for the crossplatform host. One implementation per
// platform: platform_win32.cpp (Windows), platform_macos.mm (macOS),
// platform_linux.cpp (Linux / X11), platform_ios.mm (iOS / iPadOS),
// platform_web.cpp (Emscripten), platform_android.cpp (Android, with
// android_main.cpp), platform_lvgl.cpp (the experimental LVGL host) and
// platform_null.cpp everywhere else.

// Public NEUI_KEY_* / NEUI_KMOD_* constants come from <neui/neui.h>'s
// d/keys.h header. Mouse-modifier bits (NEUI_MK_*) come from d/events.h
// since they describe the public neui_event_mouse_t::buttonmap field.
//
// The NEUI_MK_* values were CHOSEN to match Win32 MK_*, but a platform must
// still MASK rather than forward a raw wParam: MK_XBUTTON1 is 0x0020, which is
// the bit NEUI_MK_ALT reserves, so forwarding would report a phantom Alt on
// any mouse with side buttons. Each OS has a translation helper for this -
// hosts/shared/{win32/keys_win32.h,macos/keys_macos.h,linux/keys_linux.h}
// (win32_buttonmap / mac_buttonmap / x11_buttonmap; the web has
// web_buttonmap in hosts/shared/web/keys_web.h, Android mk_from_android in
// hosts/shared/mouse_modifiers.h). Use them: they also add
// the bits no OS puts in a mouse event's own state word - NEUI_MK_ALT and
// NEUI_MK_COMMAND on Win32 (read from GetKeyState), Option / Command on macOS.
// The modifier keys as KEYDOWN / KEYUP (NEUI_KEY_SHIFT / _CONTROL / _ALT /
// _COMMAND) are the other half of that contract: a platform layer delivers a
// modifier pressed or released on its own to the focused widget, once (no
// repeat), with NEUI_KMOD_* modifiers as they stand AFTER the change and no
// KEYCHAR. hosts/shared/modifier_keys.h is the portable core.

namespace xpl_host
{
  class Session;
  class WidgetData;

  // Initialize platform resources (window class registration, etc.).
  // Safe to call multiple times; no-op after the first call.
  void platform_init();

  // Returns the rendering backend for this platform.
  neui_render_backend_t* platform_get_backend();

  // Create a native top-level application window (APPWINDOW).
  // Sets wd.native_handle, wd.render_ctx, and wd.dpi on success.
  void platform_create_appwindow(Session* session, uint32_t widget_index,
                                  WidgetData& wd);

  // Create a borderless embeddable plugin window (PLUGWINDOW).
  // Sets wd.native_handle, wd.render_ctx, and wd.dpi on success.
  // If wd.embed_parent != 0 (see platform_set_embed_parent) the frame is
  // created inside that foreign native parent instead of as its own
  // top-level: Win32 = WS_CHILD of the parent HWND, macOS = an NEUIView
  // subview of the parent NSView (no NSWindow of its own), Linux = a child
  // of the foreign X11 Window over a dedicated Display connection with no
  // neui-owned event loop (the DAW drives platform_embed_pump_and_tick).
  void platform_create_plugwindow(Session* session, uint32_t widget_index,
                                   WidgetData& wd);

  // -------------------------------------------------------------------------
  // DAW-embedding seams - the neui side of a plugin adapter: a
  // foreign-parent child frame plus (where the platform needs one) a
  // host-driven pump. Implemented on every platform layer (null host stubs);
  // the actual VST3/CLAP/LV2 SDK glue is a separate, out-of-scope effort
  // that calls these - normally through the public NEUI_API_EMBED interface
  // (include/neui/d/embed.h), which forwards here.

  // Set the embed target for the next PLUGWINDOW created for this widget.
  // native_parent is the DAW-provided parent: HWND on Win32, NSView* on
  // macOS, the X11 Window id (cast through uintptr_t/void*) on Linux.
  // nullptr = standalone top-level. Must be called before widget_show.
  void platform_set_embed_parent(Session* session, uint32_t widget_index,
                                 void* native_parent);

  // A pollable event file descriptor for the embedded frame, or -1 when the
  // platform doesn't need one. Linux: the dedicated Display's X11 connection
  // fd - the DAW registers it with its run loop (VST3 IRunLoop
  // registerEventHandler / CLAP posix-fd) so it knows when to pump. Win32 /
  // macOS: -1 - the DAW's own message pump / main runloop already delivers
  // paint, input, and timers to a child HWND / NSView subview.
  int platform_embed_event_fd(void* native_handle);

  // Service the embedded frame from the DAW's periodic timer (VST3 IRunLoop
  // registerTimer / CLAP timer / LV2 idle) and whenever
  // platform_embed_event_fd signals readable. Linux: drains the dedicated
  // Display, advances at most one animation tick per ~16 ms, repaints - the
  // ONLY heartbeat in embedded mode. Win32 / macOS: a no-op kept for a
  // platform-uniform adapter loop (WM_PAINT / WM_TIMER / NSTimer already
  // arrive through the DAW's pump).
  void platform_embed_pump_and_tick(void* native_handle);

  // Create a dialog frame (DIALOG): titlebar + close button, no resize, no
  // minimize/maximize buttons, optionally owned by `owner_native` (its
  // input is blocked while the dialog is shown - see platform_set_window_enabled).
  // Does NOT count toward the appwindow quit-count. owner_native may be nullptr.
  void platform_create_dialog(Session* session, uint32_t widget_index,
                               WidgetData& wd, void* owner_native);

  // Destroy a native window and release its render context.
  void platform_destroy_window(WidgetData& wd);

  // Show / hide a native window.
  void platform_show_window(void* native_handle);
  void platform_hide_window(void* native_handle);

  // Enable / disable input on a native frame. Disabled frames stay visible
  // but ignore mouse and keyboard. Used for modal-dialog blocking.
  void platform_set_window_enabled(void* native_handle, bool enabled);

  // Bring a native frame to the front and activate it.
  void platform_activate_window(void* native_handle);

  // Set the title text of a native frame window (UTF-8).
  void platform_set_window_title(void* native_handle, const char* text);

  // Resize / reposition a native window. Coordinates are logical pixels (96 DPI base).
  // Sentinel for platform_set_window_pos's x / y: "leave the window where it
  // is, change only the size". Needed because no xpl platform tracks user
  // window moves back into wd.x/y, so passing the stored position would
  // teleport a window the user had dragged - which is what a live zoom change
  // would otherwise do on every adjustment.
  static constexpr int NEUI_WINDOW_POS_KEEP = (-2147483647 - 1);   // INT_MIN

  void platform_set_window_pos(void* native_handle,
                                int x, int y, int w, int h, uint32_t dpi);

  // -------------------------------------------------------------------------
  // Popup surfaces (NEUI_W_POPUPSURFACE / NEUI_API_POPUP).
  //
  // The platform contributes four things and nothing else: the window, the box
  // to clamp into, the two coordinate conversions, and the notification that a
  // press landed somewhere we do not own. Placement arithmetic, the cascade, the
  // input gate and dismissal policy are all portable (Session::open_popup_surface
  // and friends).

  // Non-zero while the platform layer is itself creating or placing a
  // popup-surface window. Bracket every such call with PopupPlacingScope below.
  //
  // A popup surface dismisses when its owner moves or resizes - that is what OS
  // menus do, and re-placing one mid-drag is worse than closing it. The hooks
  // that implement it (WM_MOVE / WM_SIZE, windowDidMove:, ConfigureNotify)
  // cannot tell a user dragging the window apart from OUR OWN geometry calls,
  // and every platform posts those for the very window being placed. Without the
  // bracket, opening a cascade level dismisses the level underneath it - which
  // is not a theoretical race: it is the first thing a two-level menu does.
  //
  // Shared rather than per-platform because all three desktop backings hit it
  // identically, and a second copy would drift the first time one was touched.
  //
  // PROCESS-GLOBAL, guarding state that is per-Session, and deliberately left
  // that way: it is a depth counter around straight-line platform calls, so the
  // only thing that could make it suppress the WRONG session's dismissal is a
  // nested message pump running INSIDE a scope - re-entering another session's
  // WM_MOVE / ConfigureNotify while the counter is up. None of the bracketed
  // calls pumps today (create / SetWindowPos / ShowWindow / XMapWindow / XSync),
  // and two plugin instances in one DAW are separate Sessions on the same thread,
  // which is exactly the arrangement where a per-Session counter would matter. So
  // if a bracketed call ever grows a nested pump - or a modal - this needs to
  // become per-Session state rather than a static, and the symptom will be a
  // popup that fails to dismiss when its owner is dragged.
  inline int& popup_placing_depth() { static int depth = 0; return depth; }
  inline bool popup_placing() { return popup_placing_depth() != 0; }

  struct PopupPlacingScope {
    PopupPlacingScope()  { ++popup_placing_depth(); }
    ~PopupPlacingScope() { --popup_placing_depth(); }
    PopupPlacingScope(const PopupPlacingScope&)            = delete;
    PopupPlacingScope& operator=(const PopupPlacingScope&) = delete;
  };

  // True when this platform can give a popup surface its own OS window, so it
  // may extend past the owner frame. False = the in-frame backing is used and a
  // popup is clamped to the owner's client area (iOS / WASM / LVGL / null).
  // Mirrors platform_supports_tree_popup / _relative_pointer / _ui_scale.
  bool platform_supports_popup_surface();

  // The usable screen area (excluding taskbar / dock / menu bar) of the monitor
  // that `near_native` is on, in LOGICAL px, as SCREEN coordinates.
  //
  // Returns a rect WITH AN ORIGIN, not a size: a frame on a second monitor must
  // clamp to that monitor's work area, and its origin is not (0, 0). The
  // in-frame popup paths get away with an origin-anchored box because they clamp
  // to a client rect; a desktop popup cannot.
  //
  // near_native may be nullptr (falls back to the primary monitor). Out-pointers
  // must all be non-null. A platform with no screen concept reports a plausible
  // fallback rather than zeros, so clamping never collapses to a 0x0 box.
  void platform_get_work_area(void* near_native,
                              int* x, int* y, int* w, int* h);

  // Convert a point in a frame's CLIENT area (logical px, origin at the client
  // top-left - the same space widget abs_x/abs_y live in) to SCREEN coordinates
  // in logical px. Used to turn an anchor rectangle into a popup position.
  // No-op leaving *sx/*sy at the input values when the handle is null.
  void platform_client_to_screen(void* native_handle, int lx, int ly,
                                 int* sx, int* sy);

  // Current pointer position in SCREEN coordinates, logical px. Backs
  // NEUI_POPUP_AT_POINTER - a context menu opens where the cursor is, and the
  // press that opened it may already be over by the time open() runs.
  void platform_get_pointer_pos(int* sx, int* sy);

  // Create the native window for a popup surface: borderless, NON-ACTIVATING
  // (the owner must not lose focus - inside a DAW that would look to the host
  // like the plugin editor being deactivated), and owned by `owner_native` for
  // z-order so it travels with the editor instead of being stranded behind it.
  //
  // wd.x / wd.y are SCREEN coordinates in logical px (already placed and clamped
  // by Session::open_popup_surface), unlike every other frame kind where they
  // are parent-relative. Sets wd.native_handle / wd.render_ctx / wd.dpi like the
  // other create_* seams. Must NOT count toward the appwindow quit threshold.
  //
  // `owner_native` is the ROOT ancestor's handle, which for an embedded plugin
  // is the DAW's window - not ours. A cascade is FLAT: every level is owned by
  // that same root, never by the level above it (deep owner chains buy nothing
  // where they work and are one more thing for a host to break where they do
  // not). May be nullptr, in which case the window is simply unowned.
  //
  // No-op on a platform without the desktop backing; callers must check
  // wd.native_handle afterwards.
  void platform_create_popup_surface(Session* session, uint32_t widget_index,
                                     WidgetData& wd, void* owner_native);

  // Show / hide an already-created popup-surface window at a screen position
  // (logical px). Separate from platform_show_window + platform_set_window_pos
  // because a popup is re-shown against a possibly DIFFERENT owner each time it
  // opens, and the owner relationship, the ordering and the non-activating
  // presentation have to be (re-)established atomically with the placement.
  // `zoom` is the owner's NEUI_ATTR_UI_SCALE, already inherited by the surface.
  void platform_show_popup_surface(void* popup_native, void* owner_native,
                                   int sx, int sy, int w, int h, float zoom);
  void platform_hide_popup_surface(void* popup_native, void* owner_native);

  // Begin / end watching for a press that neui's own windows will never see -
  // one that lands in a foreign window of the same process (the DAW's own UI) or
  // in another application. The platform calls
  // Session::close_all_popup_surfaces(NEUI_POPUP_DISMISS_OUTSIDE_PRESS) or
  // ..._DEACTIVATED when it sees one.
  //
  // Deliberately NOT a pointer capture. Capture's real product is suppression of
  // the UI underneath, and that is handled portably by the session gate; what is
  // left is only this notification. Per platform: macOS an NSEvent local monitor
  // plus NSApplicationDidResignActive (complete coverage, no grab); X11 an
  // XGrabPointer with owner_events=True, which IS the menu mechanism there and
  // still delivers normally over our own windows; win32 our own windows plus
  // WM_ACTIVATEAPP, which leaves one documented gap - a press in the DAW's own UI
  // outside our child HWND is never seen, because we hold no activation to lose.
  //
  // begin is idempotent per session; end must be safe to call when no watch is
  // active. Both must be robust to the owner window dying first.
  void platform_popup_grab_begin(Session* session, void* popup_native);
  void platform_popup_grab_end(Session* session);

  // Post an asynchronous close request to a native window.
  void platform_post_close(void* native_handle);

  // Invalidate the entire client area of a native window so it repaints on the
  // next message-loop iteration. Used after focus changes to update the outline.
  void platform_invalidate(void* native_handle);

  // Repaint a native window NOW, synchronously, before returning - unlike
  // platform_invalidate, which only marks it dirty for the next loop iteration.
  //
  // Exists for out-of-band positional queries (Session::ensure_abs_positions):
  // some layout state is only produced by the paint path, so a caller that must
  // answer a geometry question about a never-painted frame has to make that
  // paint happen rather than duplicate the computation. Do NOT reach for this to
  // "make a repaint happen sooner" - that is what platform_invalidate is for.
  //
  // Best-effort: a platform with no synchronous repaint entry point, or a window
  // that is hidden / off-screen / not yet mapped, may legitimately do nothing, in
  // which case the caller's cached geometry stays stale rather than becoming
  // wrong. Must not be called from inside a paint (it would re-enter).
  void platform_force_paint(void* native_handle);

  // Invalidate one rect of a native window so the next paint can be partial
  // (see Session::paint_frame's `damage`). The rect is in the window's
  // logical px - frame-local logical px times the frame's zoom
  // (NEUI_ATTR_UI_SCALE), which Session::invalidate_widget_rect applies - the
  // backend's space at begin_frame. A pending full-window invalidation absorbs
  // it. Platforms without partial repaint forward to platform_invalidate,
  // which is always correct.
  void platform_invalidate_rect(void* native_handle, int x, int y, int w, int h);

  // Start / stop a 16 ms repaint heartbeat on a frame's native window.
  // Used by the toast overlay (and any future animation that does not
  // belong to a single widget). The platform layer is responsible for
  // calling platform_invalidate on each tick so the frame's paint pass
  // can advance the toast animation phase. Idempotent: starting twice
  // on the same handle resets the timer; stopping a non-running timer
  // is a silent no-op.
  void platform_start_toast_animation(void* native_handle);
  void platform_stop_toast_animation(void* native_handle);

  // Run a frame's animation timer every interval_ms, calling
  // Session::animation_tick(frame index) and continuing at the interval it
  // returns; 0 stops it. Setting the interval it already runs at leaves it
  // undisturbed. A platform may run a fixed heartbeat instead (Linux: the
  // shared 16 ms one), as the clock gates frames itself.
  void platform_set_animation_timer(void* native_handle, uint32_t interval_ms);

  // Whether the OS asks for reduced motion (the animation clock stands).
  bool platform_reduced_motion();

  // Returns monotonic milliseconds since some fixed reference. Used by
  // the toast overlay to drive phase math independently of frame-rate.
  uint64_t platform_now_ms();

  // Modal message box owned by the given frame's native window. Mimics
  // Win32 MessageBoxEx: `flags` is a NEUI_MB_* combination (numerically
  // equal to MB_*). Blocks until the user picks a button; returns the
  // NEUI_ID_* of the chosen button, 0 on failure / null platform.
  // win32 = MessageBoxExW pass-through (neutral language id); macOS =
  // NSAlert run modally.
  int platform_message_box(void* native_handle, const char* text,
                           const char* caption, uint32_t flags);

  // Returns the scale factor (physical pixels per logical pixel) for a native
  // window handle: 1.0f at 96 DPI, 2.0f at 192 DPI, etc.
  float platform_get_scale_factor(void* native_handle);

  // Load an image file and decode it to BGRA8 premultiplied pixels.
  // Returns a heap-allocated pixel buffer (caller must call platform_free_image).
  // Returns nullptr on failure. On success, *width_out and *height_out are the
  // physical pixel dimensions of the decoded image.
  uint8_t* platform_load_image(const char* path,
                                uint32_t* width_out, uint32_t* height_out);

  // Same, for encoded image bytes already in memory. Used by the client
  // resource provider path (NEUI_API_RESOURCE_CLIENT), which hands over bytes
  // rather than a path - a client may keep its assets in a container, or on a
  // target with no filesystem at all. Release with platform_free_image.
  uint8_t* platform_load_image_bytes(const uint8_t* data, size_t len,
                                      uint32_t* width_out, uint32_t* height_out);
  void platform_free_image(uint8_t* pixels);

  // Run the platform message loop.
  // Blocks until all application windows are closed. Returns true on normal exit.
  bool platform_run();

  // Drain pending platform events without blocking. Returns false on quit.
  bool platform_pump_once();

  // Run a nested platform message loop until *keep_running is set false
  // (typically by a mouse / key handler invoked via DispatchMessage from
  // inside the loop). Used by widgets->popup_menu to block until the
  // user picks an item or dismisses. Returns false on quit (WM_QUIT seen),
  // true on normal exit via *keep_running.
  bool platform_run_modal_until(bool* keep_running);
  // Wake the thread's event pump if it is blocked waiting for input, so a
  // nested loop above re-reads its flag after something that posts no event
  // cleared it - a timer, a notification (the app losing activation), a
  // client call. A no-op where the pump never blocks for long.
  void platform_wake_event_pump();

  // -------------------------------------------------------------------------
  // System clipboard.
  //
  // Text-only fast-path delegates to hosts/shared/win32/clipboard_win32.h
  // and hosts/shared/macos/clipboard_macos.h. The item-based path handles
  // any MIME on the DataItem - text/plain, text/html, text/uri-list, plus
  // arbitrary custom MIMEs pass through as registered clipboard formats
  // (Win32) or pasteboard UTI types (macOS).
  //
  // The host's xpl widgets (InputBoxWidget, MultilineWidget) call the
  // text helpers directly for Ctrl+C/X/V hot paths, bypassing the public
  // clipboard API (which is also routed through these helpers).

  // Replace clipboard with utf8/length bytes. Returns true on success.
  bool platform_clipboard_set_text(const char* utf8, uint32_t length);

  // Read clipboard text into buf as UTF-8. Returns total bytes needed
  // including null terminator. buf=NULL queries size only. Returns 0 if
  // clipboard has no text. Returns -1 on error.
  int  platform_clipboard_get_text(char* buf, int buflen);

  // True if the clipboard currently advertises Unicode text.
  bool platform_clipboard_has_text();

  // X11 PRIMARY selection (select-to-copy / middle-click-paste). Linux only;
  // no-op / 0 on Win32 + macOS (no PRIMARY concept). set publishes the current
  // text selection so other apps (and our own middle-click) can paste it; get
  // reads whatever owns PRIMARY now (same return contract as get_text - total
  // bytes incl. NUL, buf=NULL queries size, 0 = none).
  void platform_clipboard_set_primary(const char* utf8, uint32_t length);
  int  platform_clipboard_get_primary(char* buf, int buflen);

  // Place every format on the item onto the system clipboard.
  // Returns true if at least one format was published.
  bool platform_clipboard_write_item(const neui_detail::DataItem& item);

  // Snapshot every representation on the system clipboard into the item.
  // Returns true if at least one format was captured.
  bool platform_clipboard_read_item(neui_detail::DataItem& item);

  // -------------------------------------------------------------------------
  // Drag & drop drop-target registration.
  //
  // Called by the host's widget_show on top-level frame windows. The
  // platform layer wraps the native handle as a drop target (Win32:
  // RegisterDragDrop with a synthesised IDropTarget COM object; macOS:
  // [contentView registerForDraggedTypes:...] + NSDraggingDestination
  // protocol methods on the content view). The platform layer holds
  // (session_ptr, frame_widget_id) and calls back into the Session via
  // Session::dispatch_dnd_* (one entry per OS callback) so the framework
  // can hit-test, fire client events, and report the accepted action
  // back to the OS.
  //
  // Returns true if registration succeeded. Returns false on platforms
  // without DnD support (the framework will silently swallow drops).

  bool platform_dnd_register_window(void* native_handle,
                                     void* session_ptr,
                                     uint32_t frame_widget_id);
  void platform_dnd_unregister_window(void* native_handle);

  // A widget in the frame's tree changed the MIMEs it accepts
  // (NEUI_API_DND::set_accepted_formats) after the frame was registered. macOS
  // registers a view for the pasteboard types of the MIMEs widgets accept - a drag
  // that carries only a custom type is otherwise never offered to it - and adds
  // the new ones here. A no-op wherever the OS routes a drag without per-type
  // registration.
  void platform_dnd_accepted_formats_changed(void* native_handle,
                                              void* session_ptr,
                                              uint32_t frame_widget_id);

  // Initiate a synchronous OS-level drag from `native_handle` (frame HWND
  // on Win32; frame content NSView on macOS). Spins the OS drag loop /
  // a nested runloop until the user drops or cancels. `item` is borrowed
  // for the duration (caller still owns it - the platform layer
  // snapshots formats before the loop). Returns the negotiated
  // neui_dnd_action_t value; 0 on cancel.
  //
  // `preview_native` is an OS-specific pre-built drag-preview object
  // (HBITMAP on Win32, retained NSImage* on macOS, nullptr elsewhere or
  // when no preview was supplied). Ownership transfers to the platform
  // layer for the duration of the call (Win32 hands the HBITMAP to
  // IDragSourceHelper which deletes it; macOS releases the NSImage on
  // return from the call). Pass nullptr for "OS default visual".
  // `hot_x`/`hot_y` are the hot-spot on the preview image; -1 = centre.
  uint32_t platform_dnd_begin_drag(void* native_handle,
                                    neui_detail::DataItem* item,
                                    uint32_t allowed_actions,
                                    void* preview_native = nullptr,
                                    int hot_x = -1,
                                    int hot_y = -1);

  // Materialise a per-platform drag-preview bitmap object from raw BGRA8
  // (premultiplied) pixels. Returns nullptr on failure or on the null
  // platform. The returned object is opaque to the xpl layer: Win32
  // returns an HBITMAP (caller owns until handed to platform_dnd_begin_drag,
  // which transfers ownership to IDragSourceHelper on success); macOS
  // returns a retained NSImage* bridged to void*. Ownership is consumed
  // by the matching platform_dnd_begin_drag call.
  void* platform_make_drag_preview(const uint8_t* bgra_premul,
                                     uint32_t w_px, uint32_t h_px,
                                     float scale);

  // Swap the image of the drag a platform_dnd_begin_drag call is running, from
  // inside one of its callbacks (a DnD dispatch, a timer). `preview_native` is
  // a fresh platform_make_drag_preview result and `hot_x` / `hot_y` as for
  // platform_dnd_begin_drag; ownership of `preview_native` transfers into this
  // call on EVERY path, true or false. Returns false (the old image stays) when
  // no drag is running here or the platform cannot change a running drag's
  // image - the null, iOS and LVGL layers always.
  bool platform_dnd_update_drag_preview(void* preview_native,
                                          int hot_x, int hot_y);

  // -------------------------------------------------------------------------
  // Native menu bar support.
  // All hmenu / parent_hmenu / submenu parameters are HMENU on Win32 and
  // opaque void* (always nullptr) on non-Windows platforms.

  // True when the platform has no native menu bar and the host must draw the
  // menubar itself inside the frame's client area (reserving a top band and
  // offsetting child widgets below it). Linux/X11 returns true; Win32 (HMENU)
  // and macOS (global NSMenu) return false, as does the null platform. The
  // shared paint walk consults this (via Session::frame_top_inset) so only the
  // in-frame platforms reserve band space.
  bool platform_menubar_in_frame();

  // Additive per-platform top inset (logical px), ADDED to whatever the
  // in-frame band painter reserves. This is the seam for platforms that must
  // keep content out from under system chrome WITHOUT drawing the Linux-style
  // cascading-dropdown band (so platform_menubar_in_frame() stays false there).
  //
  //   iOS: the status bar / notch safe area (view.safeAreaInsets.top) plus, when
  //        the frame carries a MENUBAR child, a band tall enough for the native
  //        hamburger UIButton that opens the menu as a UIMenu popover. The
  //        hamburger is a real subview (not painted by paint_menubar, which is
  //        gated off on iOS), so only the inset reservation is shared.
  //   Win32 / macOS / Linux / null: 0 (their menu chrome is native or already
  //        handled by the in-frame band). Returning 0 keeps frame_top_inset
  //        byte-for-byte unchanged on those platforms.
  //
  // frame_native_handle is the frame's native window/view handle (may be null
  // before the window is created); has_menubar is true when the frame has a
  // visible MENUBAR child.
  int  platform_frame_extra_top_inset(void* frame_native_handle, bool has_menubar);

  // Create a new top-level menu bar handle.
  // menubar_widget_id is the encoded (session_id<<16 | widget_index) used by
  // the macOS implementation to route NSMenuItem activations back to the
  // owning Session::dispatch_menu_event. Win32 ignores it (the centralised
  // HACCEL + WM_COMMAND already encode the routing).
  void* platform_menubar_create(uint32_t menubar_widget_id);

  // Destroy a menu bar and all its popup submenus.
  void  platform_menubar_destroy(void* hmenu);

  // Attach a menu bar to a native frame window and repaint it.
  void  platform_menubar_attach(void* frame_hwnd, void* hmenu);

  // Force the frame window's menu bar to repaint (call after any structural change).
  void  platform_menubar_refresh(void* frame_hwnd);

  // Append a top-level popup entry to the menu bar.
  // display_text is UTF-8. Returns the new popup HMENU (nullptr on failure).
  void* platform_menubar_add_popup(void* hmenu, const char* display_text);

  // Append a command item to a popup menu.
  // display_text is UTF-8 and already includes the tab+shortcut suffix if any.
  void  platform_menubar_add_item(void* parent_hmenu, uint32_t cmd_id,
                                   const char* display_text);

  // Append a separator to a popup menu.
  // cmd_id is stored so the separator can be removed later.
  void  platform_menubar_add_separator(void* parent_hmenu, uint32_t cmd_id);

  // Remove a popup submenu entry from its parent menu (and destroy the submenu).
  void  platform_menubar_remove_popup(void* parent_hmenu, void* submenu);

  // Remove a command item or separator (identified by cmd_id) from its parent menu.
  void  platform_menubar_remove_item(void* parent_hmenu, uint32_t cmd_id);

  // Enable or disable a command item.
  void  platform_menubar_enable_item(void* parent_hmenu, uint32_t cmd_id, bool enabled);

  // Enable or disable a top-level popup entry (identified by the submenu pointer).
  void  platform_menubar_enable_popup(void* parent_hmenu, void* submenu, bool enabled);

  // Show or hide a checkmark on a leaf command item.
  // Win32: CheckMenuItem(MF_CHECKED / MF_UNCHECKED).
  // macOS: NSMenuItem.state = NSControlStateValueOn / Off.
  // Linux / web / Android: no-op (the in-frame menu reads MenuItemData::checked
  // when painting). iOS / null: no-op.
  void  platform_menubar_check_item(void* parent_hmenu, uint32_t cmd_id, bool checked);

  // Replace the display text of an existing command item (text already includes
  // any tab+shortcut suffix).
  void  platform_menubar_set_item_text(void* parent_hmenu, uint32_t cmd_id,
                                        const char* display_text);

  // -------------------------------------------------------------------------
  // Frame-level "polish" surfaces.
  //
  // These wrap small platform divergences in window-level state so the host
  // doesn't need #ifdef _WIN32 / #else / #endif blocks at every attr-setter.

  // Apply an app/window icon from a UTF-8 file path.
  // Win32: per-window via WM_SETICON (small + big).
  // macOS: process-wide via NSApp.applicationIconImage (which is also what
  //        appears in the Dock - there's no per-window icon concept).
  // Null:  no-op.
  void platform_set_window_icon(WidgetData& wd, const char* path_utf8);

  // Apply min/max content-size constraints (logical pixels at 96 DPI base) to
  // a frame window. min_w/min_h/max_w/max_h <= 0 mean "no constraint" for that
  // dimension.
  // Win32: stored on the widget; WM_GETMINMAXINFO reads attrs at runtime, so
  //        this shim is a no-op (the existing pull path handles it).
  // macOS: setContentMinSize: / setContentMaxSize: on the NSWindow.
  void platform_apply_size_constraints(void* native_handle,
                                        int min_w, int min_h,
                                        int max_w, int max_h);

  // Apply a typed shortcut to a menu item.
  // Win32: no-op (the menubar's HACCEL is rebuilt centrally and the
  //        accelerator-table translation drives WM_COMMAND).
  // macOS: sets NSMenuItem.keyEquivalent + keyEquivalentModifierMask.
  // Pass key=NEUI_KEY_NONE to clear.
  void  platform_menubar_set_item_shortcut(void* parent_hmenu, uint32_t cmd_id,
                                            uint32_t modifiers, uint32_t key);

  // -------------------------------------------------------------------------
  // Mouse cursor.
  //
  // The shape set is `enum neui_cursor_kind` in hosts/shared/cursor_kind.h,
  // shared with the native win32 host (which used to keep its own copy of the
  // list) and with the public NEUI_ATTR_CURSOR string attribute.
  //
  // Called on every hover change and on the internal transient overrides
  // (the GRID header column-resize divider), so it must be cheap and
  // idempotent - Session::refresh_cursor already suppresses no-op changes,
  // but a platform that round-trips to a server should dedupe as well.
  //
  // STICKINESS IS THE PLATFORM'S JOB, and it is not automatic: on win32 the
  // window class registers an arrow in wc.hCursor and DefWindowProc reapplies
  // it on every WM_SETCURSOR, and on macOS AppKit resets the cursor from the
  // view's cursor rects on every mouse-moved. A platform must therefore track
  // the active kind and reapply it from its cursor-update message
  // (WM_SETCURSOR / -cursorUpdate:), not merely set it once here.
  //
  // NEUI_CURSOR_DEFAULT reaches the platform already resolved to "no widget
  // asked for anything", so it means the OS arrow. Inheritance up the widget
  // tree is resolved in Session::resolve_cursor_for before this is called.
  void platform_set_cursor(int kind /* neui_cursor_kind */);

  // -------------------------------------------------------------------------
  // Relative (unbounded) pointer mode (NEUI_API_POINTER, <neui/d/pointer.h>).
  //
  // Pins the visible cursor while a drag keeps consuming device motion, so a
  // knob drag doesn't die at the screen edge. Session owns the virtual-position
  // bookkeeping (hosts/shared/relative_pointer.h); these three calls are only
  // the platform mechanics.
  //
  // platform_begin_relative_pointer records the anchor in whatever coordinates
  // that platform needs for the warp-back (SCREEN px on every current
  // platform - deliberately opaque to the caller, which only passes them back)
  // and returns false when the platform has no seam at all (iOS / null / the
  // web / Android), so
  // begin_relative can honestly report failure instead of pinning nothing.
  //
  // The three implementations are NOT the same shape, and the difference is
  // load-bearing:
  //   - macOS uses CGAssociateMouseAndMouseCursorPosition(false), which
  //     decouples the cursor from the device WITHOUT moving it. No per-move
  //     warp, and therefore no synthetic motion event to filter.
  //   - win32 (SetCursorPos) and X11 (XWarpPointer) must warp back on every
  //     move, and each warp generates a fresh motion event that has to be
  //     recognised and dropped - see relative_is_warp_echo. A handler that
  //     misses this reads the echo as an equal-and-opposite delta and the
  //     pointer appears frozen.
  bool platform_supports_relative_pointer();
  bool platform_begin_relative_pointer(void* native_handle,
                                        int* out_anchor_x, int* out_anchor_y);
  void platform_end_relative_pointer(void* native_handle,
                                      int anchor_x, int anchor_y);

  // -------------------------------------------------------------------------
  // Client timers (NEUI_API_TIMER, <neui/d/timer.h>).
  //
  // ONE native periodic tick per session, not one per client timer: the
  // portable TimerTable (hosts/shared/timer_table.h) owns deadlines and
  // multiplexes, so the platform only has to fire session->tick_client_timers()
  // every `interval_ms`. Start is idempotent and re-arms at a new interval when
  // the shortest live timer changes; stop is called as soon as the last timer
  // goes away so an idle session burns no wakeups.
  //
  // Must work under run(), under a hand-rolled pump_once() loop, and under
  // NEUI_API_EMBED - i.e. it has to hang off whatever already services the
  // session, not off a thread of its own.
  // True when this platform layer implements the INPUT half of
  // NEUI_ATTR_UI_SCALE: dividing mouse / touch coordinates by the zoom and
  // scaling the native window. The paint-side CTM in Session::paint_frame is
  // platform-independent, so a platform that scales paint without dividing
  // input would hit-test in a different space than it draws - which is worse
  // than not zooming. WidgetData::ui_scale() returns 1.0 when this is false,
  // making the attr inert rather than broken.
  bool platform_supports_ui_scale();

  // True when this platform layer routes input to the standalone tree popup
  // (widgets->popup_tree_menu): press / move / release plus Esc-to-dismiss, and
  // draining Session::tree_popup_take_release.
  //
  // Session::paint_frame paints the cascade platform-independently, so a
  // platform that paints it without wiring input would put up a menu that the
  // user can neither pick from nor dismiss, and whose taps fall THROUGH to the
  // widgets underneath - strictly worse than not offering the feature.
  // show_tree_popup therefore refuses when this is false, so the API fails
  // honestly instead of painting something inert. (Same shape as
  // platform_supports_ui_scale, and as begin_relative on iOS / null / the web /
  // Android.) True on win32, macOS, Linux and Android; false on iOS and the web.
  bool platform_supports_tree_popup();

  // Modal file dialog owned by the given frame's native window, behind
  // NEUI_API_NOTIFY::open_file / save_file. `save` selects the save flavour
  // (one destination, extension completion, overwrite prompt) over the open
  // one (existing file(s) or a folder). Blocks until the user confirms or
  // cancels - the same contract as platform_message_box - and invokes `cb`
  // once per chosen path before returning.
  //
  // Returns the number of paths delivered: 0 = cancelled, N>0 = that many
  // callbacks fired, -1 = this platform has no file-dialog surface (null,
  // iOS). Unlike platform_message_box, -1 and 0 are distinct: the public API
  // promises a client can tell "no dialog" from "user said no".
  //
  // A NULL `cb` is legal and still runs the dialog (the count is the useful
  // part); implementations must not dereference it.
  int platform_file_dialog(void* native_handle, int save,
                           const neui_file_dialog_t* desc,
                           neui_file_path_cb cb, void* userdata);

  void platform_timer_start(Session* session, uint32_t interval_ms);
  void platform_timer_stop(Session* session);

  // -------------------------------------------------------------------------
  // Accessibility (NEUI_API_A11Y, <neui/d/a11y.h>).
  //
  // The TREE itself is not a seam: a11y_adapter.cpp + hosts/shared/a11y_tree.h
  // build it once, portably, for every platform (the xpl host paints one native
  // surface per frame, so the tree has to be synthesised whatever the platform
  // provider API looks like). What a platform layer adds is the PROVIDER - the
  // object the OS asks - plus the two things a provider cannot pull:
  // notifications, and a spoken announcement with no node behind it.
  //
  // Both take the FRAME's native handle, because a provider is rooted at one
  // frame's native surface (per-frame focus, per-frame subtree - see G3 in
  // plans/accessibility.md). A platform with no provider implements these as
  // no-ops and the accessibility API stays honest: declarations are stored and
  // cost nothing, and nothing reads them. That is Linux, iOS and null today.

  // What changed, for platform_a11y_notify. The first five mirror
  // neui_a11y_change_t exactly, so a client's notify() forwards its argument
  // unchanged. Focus has no public counterpart - a client never drives focus by
  // hand - so it sits above the public range rather than renumbering it.
  enum A11yNotifyKind
  {
    a11y_notify_value     = 0,   // == NEUI_A11Y_CHANGE_VALUE
    a11y_notify_name      = 1,
    a11y_notify_state     = 2,
    a11y_notify_structure = 3,
    a11y_notify_selection = 4,
    a11y_notify_focus     = 100
  };

  // `widget_id` is the PUBLIC widget id (session << 16 | slot), not a tree
  // slot, so this seam needs no Session. A provider that has not been asked for
  // anything yet should do nothing: posting a notification for a tree it has
  // never built would make the OS query at an arbitrary moment for no reason.
  void platform_a11y_notify(void* frame_native_handle, uint32_t widget_id,
                            int change /* A11yNotifyKind */);

  // Speak `utf8` now, with no node behind it - the accessibility counterpart of
  // a toast. `assertive` interrupts whatever is being spoken.
  void platform_a11y_announce(void* frame_native_handle, const char* utf8,
                              bool assertive);

  // "Is an AT actually listening right now", when the platform can say. Backs
  // half of NEUI_API_A11Y::is_active, which is documented as ADVISORY - a client
  // must never gate correctness on it.
  //
  // Only win32 can answer honestly (UiaClientsAreListening). macOS has no such
  // signal by design - accessibility there is lazy, so "has anything queried us"
  // is the only truthful answer and that is what the Session flag tracks. A
  // platform with no provider returns false, which is not conservative but exact.
  bool platform_a11y_is_listening();

#ifdef NEUI_PLATFORM_LVGL
  // -------------------------------------------------------------------------
  // Retained-mode seams (LVGL Option C prototype - plans/lvgl-host-approach-c.md).
  // Only compiled on the LVGL platform; the shared host calls them from
  // #ifdef NEUI_PLATFORM_LVGL blocks so every other platform stays
  // byte-for-byte unchanged.

  // A single widget's pixels changed (text, attr, value, hover/press/focus
  // state). The platform invalidates that widget's mirror lv_obj only -
  // falling back to a whole-frame invalidate when no mirror exists yet or
  // retained mode is disabled at runtime (NEUI_LVGL_RETAINED=0).
  void platform_retained_widget_invalidate(Session* session, uint32_t widget_index);

  // Structure or geometry changed under this widget's frame (create /
  // destroy / show / hide / set_pos / set_size / tab-page reflow / section
  // scroll). The platform re-syncs the mirror tree (positions, sizes,
  // visibility, abs coords) before the next LVGL refresh.
  void platform_retained_tree_changed(Session* session, uint32_t widget_index);
#endif

#if defined(NEUI_PLATFORM_WEB)
  // The NEUI_API_WEB vtable (include/neui/d/web.h), as an opaque pointer for
  // get_interface to return. Implemented in platform_web.cpp.
  void* platform_web_api();

  // The page runs on an Apple device (Cmd is the primary modifier), so the
  // in-frame menubar shows Apple shortcut labels.
  bool platform_web_apple();
#endif

#if defined(NEUI_PLATFORM_ANDROID)
  // -------------------------------------------------------------------------
  // NEUI_API_ANDROID (include/neui/d/android.h). Implemented in
  // platform_android.cpp over hosts/shared/android/android_api.h.

  // The vtable, as an opaque pointer for get_interface to return.
  void* platform_android_api();

  // Drop a session's keep-screen-on holds and lift the orientation / system
  // bar requests it made. Called from ~Session.
  void platform_android_session_shutdown(uint32_t session_id);
#endif

#if defined(NEUI_PLATFORM_IOS)
  // -------------------------------------------------------------------------
  // NEUI_API_IOS seams (include/neui/d/ios.h). Implemented in platform_ios.mm.
  //
  // host.cpp is compiled for every platform and is plain C++, so it can neither
  // include the ObjC++ implementation header nor name its types. These three
  // entry points are the whole surface it needs, and they exist only on iOS.

  // The NEUI_API_IOS vtable, as an opaque pointer for get_interface to return.
  // Installs the environment observers on the first call.
  void* platform_ios_api();

  // Drop a session's idle-timer hold and restore any brightness it changed.
  // Called from ~Session.
  void platform_ios_session_shutdown(uint32_t session_id);
#endif

} // namespace xpl_host
