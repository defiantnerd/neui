// Android platform layer for the crossplatform host (plans/android-host.md).
//
// Threads. The client's main() runs on a native "neui" thread that
// android_main.cpp starts from the Activity's first onCreate; every Session
// call, client callback and paint happens there. The UI thread never waits on
// it: the Java glue (hosts/shared/android/java/org/neui) only queues records
// (NeuiBridge.post / postInput -> android_post / android_post_input) keyed by
// frame id - the frame may be gone by the time a record is read - and wakes
// the neui thread's ALooper through a pipe. The loop is the Linux select()
// loop shape with the web host's queue-only rule: ALooper_pollOnce sleeps
// until a record, the next timer, a touch deadline or a vsync;
// platform_run, platform_run_modal_until and pump_once are that loop with
// different exit conditions, so a nested loop runs on the same stack.
//
// Painting is paced by AChoreographer: an invalidation asks for the next vsync,
// and the frame callback (run inside pollOnce) lets the loop paint every dirty
// frame once, through the HWUI backend, which records and syncs it on
// RenderThread (Stage 0 results, items 2 and 6).
//
// Frames. An APPWINDOW (or a standalone PLUGWINDOW) binds to the Activity's
// NeuiSurfaceView. Its create size and position are ignored: the surface's
// size arrives as a record and becomes a RESIZE in logical px, with
// 1 logical px = 1 dp; the exact (fractional) density reaches the backend
// through neui_hwui_backend::set_scale, as on the web. The window is edge to
// edge: the surface lies under the status bar, the navigation bar and the
// display cutout. Their sizes arrive as EV_INSETS; the top one is the frame's
// extra top inset (platform_frame_extra_top_inset, as on iOS), so content and
// the in-frame menubar band start below the status bar, and all four are
// reported - not subtracted - through NEUI_API_METRICS::safe_area_insets.
// Losing the surface (Home, a screen lock, an Activity instance the system
// recreates) leaves the frame surfaceless - it keeps its widgets and is simply
// not painted - and the next surface, from whichever instance provides it,
// repaints it in full. The last Activity instance finishing closes every
// frame through the no-veto path (APP_QUIT is delivered but cannot keep it),
// so run() returns; main() returning finishes the Activity and the process
// exits. Back is a close request with the APP_QUIT veto (handle_back).
//
// Input (Stage 3). A finger or a stylus goes through the touch classifier
// (hosts/shared/touch_gesture.h, one per frame): this file hit-tests at the
// DOWN, performs the classifier's actions through the dispatch entry points
// every platform layer uses, and runs a pan through the shared scroll
// kinetics with iOS's momentum and spring-back. A mouse takes the desktop
// path (hover, buttons, a synthesised double click, the wheel), mirroring
// platform_linux.cpp / platform_web.cpp. Hardware keys arrive already
// filtered (NeuiActivity.dispatchKeyEvent asks android_key_wanted) and are
// routed in the Linux order: the tree popup's keys, the popup-surface gate,
// the overlay popup's keys, Tab, an open menubar, accelerators, KEYDOWN,
// KEYCHAR. The decisions that need no Session live in
// hosts/shared/android/input_android.h and are Tier-1 tested.
//
// Blocking UI (Stage 4). A DIALOG frame is an android.app.Dialog window with a
// NeuiSurfaceView and a NeuiSurfaceTarget (so a HardwareRenderer) of its own
// (org.neui.NeuiDialogs); its records carry its own frame id, and the Java
// window is made again on whichever Activity instance is current, so the
// frame outlives it as the APPWINDOW outlives its Activity. Modal show,
// popup_menu and message_box block in platform_run_modal_until - this loop,
// nested on the same stack, with another exit condition; the owner of a modal
// dialog or message box drops its input records (frame_blocked) on top of
// the window manager's own modality. popup_menu and popup_tree_menu are the
// shared tree popup, painted into the frame, with its input routed here
// (touch, mouse, keys). A message box is an AlertDialog; its result comes back
// as a record. Back closes an open popup / menu / combo list, else the topmost
// modal DIALOG, else the frame (handle_back).
//
// Text input (Stage 5). The focused text widget of each frame (INPUTBOX,
// MULTILINE, a GRID's open cell editor) is published to the Java side after
// every loop turn that changed it (ime_sync): its text with the composition
// inside, the selection and composing region in UTF-16 units, an epoch, and
// the EditorInfo it needs. org.neui.NeuiInputConnection keeps a mirror of it
// that the IME edits on the UI thread; each edit comes back as the mirror's
// new state (EV_IME_EDIT), which ime_plan (hosts/shared/android/
// ime_android.h) turns into KEYCHARs, editing keys and on_composition calls.
// An edit from an older epoch or for another widget is dropped (one that
// only types or deletes at the caret is applied where the caret is now); a
// widget that ends up elsewhere than the IME thinks, and any change from the
// neui side, start a new epoch the mirror adopts. The soft keyboard comes up when
// a touch or click lands on the text widget, and goes when the focus leaves
// text. Its height is reported, not subtracted (safe_area_insets' bottom,
// METRICS_CHANGED); the Activity's view pans so the caret stays above it.
// The clipboard is ClipboardManager, called from this thread.
//
// Partial repaint (Stage 6): platform_invalidate_rect collects the frame's
// damage, paint_window hands it to paint_frame, and the HWUI backend records
// a partial frame into a patch node of the frame's tree (backends/hwui/,
// org.neui.NeuiSurfaceTarget). A frame that is not presented is repainted in
// full.
//
// Stage 7: NEUI_API_ANDROID (hosts/shared/android/android_api.h over the seams
// at the end of the anonymous namespace below), the file dialogs as the
// system's document picker - blocking in the nested loop like a message box,
// the documents copied to and from the app's cache (platform_file_dialog,
// org.neui.NeuiFiles) - and drag and drop: drops from other apps through
// Android's drag events (org.neui.NeuiDnd, EV_DND), and begin_drag as an
// in-app drag that takes over the pointer stream it was started from
// (platform_dnd_begin_drag, g_drag).

#include "host.h"
#include "platform.h"
#include <neui/neui.h>

#include <jni.h>
#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#include <android/choreographer.h>
#include <android/input.h>
#include <android/log.h>
#include <android/looper.h>
#include <fcntl.h>
#include <ftw.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

// Full DataItem definition for the item-based clipboard stubs below.
#include "../shared/clipboard_item.h"
#include "../shared/cursor_kind.h"
#include "../shared/damage.h"
#include "../shared/metrics.h"
#include "../shared/resource_provider.h"
#include "../shared/touch_gesture.h"
#include "../shared/dnd_dispatch.h"
#include "../shared/android/android_api.h"
#include "../shared/android/clipboard_android.h"
#include "../shared/android/dialog_android.h"
#include "../shared/android/ime_android.h"
#include "../shared/android/input_android.h"
#include "../shared/android/keys_android.h"
#include "../shared/android/theme_provider_android.h"
#include "../../backends/hwui/hwui_backend.h"

// This TU emits the single stb_image implementation for the Android host.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO_DEPRECATED
#include "../shared/image_loader_stb.h"

namespace xpl_host
{
  // The host's session registry (host.cpp).
  Session* session_by_id(uint32_t session_id);

namespace
{
  const char* k_tag = "neui";

  // ---- JNI (org.neui.NeuiBridge), from android_jni_init ----------------------
  JavaVM*   g_vm = nullptr;
  jclass    g_bridge = nullptr;
  jmethodID m_attach = nullptr;         // attachFrame(I)Lorg/neui/NeuiSurfaceTarget;
  jmethodID m_detach = nullptr;         // detachFrame(Lorg/neui/NeuiSurfaceTarget;)V
  jmethodID m_density = nullptr;        // density()F
  jmethodID m_set_title = nullptr;      // setTitle(Ljava/lang/String;)V
  jmethodID m_main_returned = nullptr;  // onMainReturned(I)V
  jmethodID m_night = nullptr;          // nightMode()Z
  jmethodID m_font_scale = nullptr;     // fontScale()F
  jmethodID m_anim_scale = nullptr;     // animatorScaleNow()F
  jmethodID m_pointer_icon = nullptr;   // setPointerIcon(I)V

  // org.neui.NeuiDialogs (Stage 4): DIALOG windows and message boxes.
  jclass    g_dialogs = nullptr;
  jmethodID m_open_dialog   = nullptr;  // openDialog(IIIZLjava/lang/String;)Lorg/neui/NeuiSurfaceTarget;
  jmethodID m_close_dialog  = nullptr;  // closeDialog(Lorg/neui/NeuiSurfaceTarget;)V
  jmethodID m_show_dialog   = nullptr;  // showDialog(Lorg/neui/NeuiSurfaceTarget;Z)V
  jmethodID m_dialog_title  = nullptr;  // setDialogTitle(Lorg/neui/NeuiSurfaceTarget;Ljava/lang/String;)V
  jmethodID m_message_box   = nullptr;  // messageBox(ILjava/lang/String;Ljava/lang/String;[I[Ljava/lang/String;IZII)Z
  jmethodID m_dismiss_box   = nullptr;  // dismissMessageBox(I)V
  jmethodID m_cancel_box    = nullptr;  // cancelMessageBox(I)V

  // org.neui.NeuiIme and org.neui.NeuiClipboard (Stage 5).
  jclass    g_ime = nullptr;
  jmethodID m_ime_publish  = nullptr;   // publish(IIIILjava/lang/String;IIIIII)V
  jmethodID m_ime_caret    = nullptr;   // caret(IIII)V
  jmethodID m_ime_keyboard = nullptr;   // keyboard(IZ)V
  jclass    g_clip = nullptr;
  jmethodID m_clip_set = nullptr;       // setClip(Ljava/lang/String;Ljava/lang/String;JJZ)Z
  jmethodID m_clip_get = nullptr;       // getClip()[Ljava/lang/String;
  jmethodID m_clip_has = nullptr;       // hasText()Z

  // Stage 7: org.neui.NeuiFiles (document picker, document copies),
  // org.neui.NeuiDnd (drops, the in-app drag's preview) and the window state
  // NEUI_API_ANDROID sets (NeuiBridge).
  jclass    g_files = nullptr;
  jmethodID m_files_request = nullptr;  // request(IZ[Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;ZLjava/lang/String;)Z
  jmethodID m_files_cancel  = nullptr;  // cancel(I)V
  jmethodID m_files_cache   = nullptr;  // cacheDir()Ljava/lang/String;
  jmethodID m_files_name    = nullptr;  // displayName(Ljava/lang/String;)Ljava/lang/String;
  jmethodID m_files_type    = nullptr;  // typeOf(Ljava/lang/String;)Ljava/lang/String;
  jmethodID m_files_from    = nullptr;  // copyFromDocument(Ljava/lang/String;Ljava/lang/String;)J
  jmethodID m_files_to      = nullptr;  // copyToDocument(Ljava/lang/String;Ljava/lang/String;)Z
  jclass    g_dnd = nullptr;
  jmethodID m_dnd_target    = nullptr;  // setTarget(IZ)V
  jmethodID m_dnd_verdict   = nullptr;  // verdict(II)V
  jmethodID m_dnd_release   = nullptr;  // release(I)V
  jmethodID m_dnd_show      = nullptr;  // showPreview(I[BIIIIFF)V
  jmethodID m_dnd_hide      = nullptr;  // hidePreview()V
  jmethodID m_keep_on       = nullptr;  // NeuiBridge.setKeepScreenOn(Z)V
  jmethodID m_orientation   = nullptr;  // NeuiBridge.setRequestedOrientation(I)V
  jmethodID m_bars          = nullptr;  // NeuiBridge.setBarsHidden(Z)V
  jmethodID m_sdk           = nullptr;  // NeuiBridge.sdkInt()I

  // The APK's assets (NeuiActivity hands its AssetManager to nativeStart; the
  // global ref keeps the Java object - and so the native one - alive).
  jobject        g_asset_ref = nullptr;
  AAssetManager* g_assets    = nullptr;

  JNIEnv* env()
  {
    if (!g_vm) return nullptr;
    JNIEnv* e = nullptr;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) == JNI_OK) return e;
    JavaVMAttachArgs args = { JNI_VERSION_1_6, "neui", nullptr };
    if (g_vm->AttachCurrentThread(&e, &args) != JNI_OK) return nullptr;
    return e;
  }

  bool jni_failed(JNIEnv* e)
  {
    if (!e->ExceptionCheck()) return false;
    e->ExceptionDescribe();
    e->ExceptionClear();
    return true;
  }

  // ---- Records from the UI thread --------------------------------------------
  // Types: NeuiBridge.EV_*.
  enum : int {
    EV_SURFACE = 1, EV_SURFACE_LOST = 2, EV_PAUSE = 3, EV_RESUME = 4, EV_DESTROY = 5,
    EV_FOCUS = 6, EV_CONFIG = 7, EV_INSETS = 8, EV_BACK = 9, EV_STOP = 10, EV_START = 11,
    EV_MSGBOX = 12, EV_IME_INSET = 13, EV_DOC = 14, EV_ROTATION = 15,
    EV_TOUCH = 20, EV_MOUSE = 21, EV_HOVER = 22, EV_SCROLL = 23, EV_KEY = 24, EV_DND = 25,
    EV_IME_EDIT = 30,
  };
  // EV_IME_EDIT kinds (NeuiInputConnection.EDIT_*).
  enum : int { IME_EDIT_STATE = 1, IME_EDIT_ACTION = 2, IME_EDIT_COMMAND = 3 };
  // a..d: the float payload (px, scale factors); i: the int payload of an
  // input record (see NeuiBridge.EV_*); t: the input event's own time,
  // SystemClock.uptimeMillis - the CLOCK_MONOTONIC base now_ms() reads.
  // EV_IME_EDIT: i0 widget id, i1 epoch, i2 kind, i3..i6 selection anchor /
  // cursor and composing start / end in bytes of `text` (UTF-8; -1 = none);
  // a command's NEUI_CMD_* in i3; i7 what the edit meant relative to the
  // caret (ImeRelKind), i8 / i9 the code points it deleted before / after
  // it, `text2` the text it typed.
  // EV_DOC: frame = the picker's token, a = its outcome, `text` the URIs.
  // EV_DND (NeuiDnd): i0 kind, i1 the drop's permission id, a / b view px;
  // `text` the drag's MIME types, `text2` / `text3` / `text4` a drop's text,
  // HTML and URIs (one per line).
  struct Record
  {
    int     type  = 0;
    int     frame = 0;
    float   a = 0, b = 0, c = 0, d = 0;
    int32_t i[10] = {};
    int64_t t     = 0;
    std::string text, text2, text3, text4;
  };

  // Immortal (leaked), as platform_linux.cpp's g_windows: System.exit runs
  // static destructors while the UI thread may still post.
  std::mutex&         queue_mutex() { static auto* m = new std::mutex(); return *m; }
  std::deque<Record>& queue()       { static auto* q = new std::deque<Record>(); return *q; }
  int                 g_pipe[2] = { -1, -1 };   // [0] read (the looper), [1] write

  constexpr int IDENT_WAKE = 1;

  // Under queue_mutex(). Non-blocking both ways: a full pipe only means the
  // loop is already woken, and the UI thread must never block on it.
  void ensure_pipe_locked()
  {
    if (g_pipe[0] >= 0) return;
    if (pipe2(g_pipe, O_NONBLOCK | O_CLOEXEC) != 0) {
      g_pipe[0] = g_pipe[1] = -1;
      __android_log_print(ANDROID_LOG_ERROR, k_tag, "cannot create the wake pipe");
    }
  }

  void wake()
  {
    if (g_pipe[1] < 0) return;
    const char c = 1;
    (void)!write(g_pipe[1], &c, 1);
  }

  void push_record(const Record& r)
  {
    {
      std::lock_guard<std::mutex> lock(queue_mutex());
      ensure_pipe_locked();
      queue().push_back(r);
    }
    wake();
  }

  // The time of the oldest touch sample still queued for `frame`, or
  // k_touch_no_pending_input: a touch deadline never fires later than a
  // sample that happened before it (touch_gesture.h, tick).
  uint64_t oldest_pending_touch_ms(int frame)
  {
    std::lock_guard<std::mutex> lock(queue_mutex());
    for (const Record& r : queue())
      if (r.type == EV_TOUCH && r.frame == frame)
        return r.t > 0 ? static_cast<uint64_t>(r.t) : 0u;
    return neui_detail::k_touch_no_pending_input;
  }

  // ---- Frames ------------------------------------------------------------------

  // What a touch pan scrolls (iOS's _pan_kind, platform_ios.mm).
  enum PanKind { PAN_NONE = 0, PAN_GRID = 1, PAN_SECTION = 2, PAN_LINE = 3, PAN_COMBO = 4 };

  struct AndroidFrame
  {
    int       id           = 0;
    Session*  session      = nullptr;
    uint32_t  widget_index = 0;
    bool      counted      = false;    // contributes to g_appwindow_count
    bool      is_dialog    = false;    // a DIALOG: a window of its own (NeuiDialogs), no insets
    // Message boxes owned by this frame that are waiting for an answer
    // (platform_message_box); with a modal DIALOG owned by it, what blocks
    // the frame's input (frame_blocked).
    int       boxes_open   = 0;
    bool      os_focused   = false;    // this frame's window has the focus
    jobject   target       = nullptr;  // NeuiSurfaceTarget (global ref), null = surfaceless
    bool      has_surface  = false;
    float     density      = 1.0f;     // physical px per logical px (dp)
    uint32_t  px_w = 0, px_h = 0;      // surface size, physical px
    // needs_paint = a FULL repaint is pending (every invalidation path but
    // platform_invalidate_rect sets it); `damage` collects the partial-repaint
    // rects that one queues, and only matters while needs_paint is false - a
    // pending full repaint absorbs it (as on Linux and the web).
    bool      needs_paint  = false;
    neui_detail::DamageRegion damage;
    bool      toast_anim   = false;
    bool      clock_anim   = false;
    bool      warned_drop  = false;
    int       dropped_in_a_row = 0;   // present_dropped results since the last frame shown

    // System bars + cutout, logical px (from g_insets_px at this density).
    int       ins_l = 0, ins_t = 0, ins_r = 0, ins_b = 0;

    // ---- Touch
    neui_detail::TouchGesture gesture;
    // The current touch stream went to an overlay at its DOWN (a toast, the
    // menubar, a popup menu): the rest of it is swallowed, the classifier
    // never sees it.
    bool      touch_overlay = false;
    // An open combo list owns the current touch stream: a tap commits or
    // closes through handle_combo_click, a pan scrolls the list.
    bool      touch_combo   = false;
    uint32_t  touch_meta    = 0;       // meta state of the newest touch sample
    // The release this batch performs (MouseUp), for its CLICK.
    uint32_t  up_hit = 0, up_pressed = 0;
    // The latched pan (iOS pickScrollTargetAt:), and what it accumulated.
    int       pan_kind      = PAN_NONE;
    uint32_t  scroll_widget = 0;       // GRID / SECTION driven by the kinetics
    uint32_t  scroll_inner  = 0;       // the widget under the pan's start
    double    line_accum_x  = 0.0, line_accum_y = 0.0;
    float     pan_ox = 0.0f, pan_oy = 0.0f;   // the pan's DOWN point (combo wheel)
    neui_detail::TouchFling fling;
    uint64_t  fling_last_ms = 0;
    bool      pan_anim      = false;   // momentum / spring-back of the pan in flight
    bool      panning       = false;   // between SCROLL_BEGIN and SCROLL_END (the finger is on)

    // ---- Mouse (the desktop path)
    uint32_t  mouse_buttons = 0;       // MotionEvent button state last seen
    bool      swallow_release = false; // a left press an overlay consumed
    double    last_click_ms = -1.0e9;  // double-click synthesis (as the web host)
    float     last_click_x  = 0.0f, last_click_y = 0.0f;
    double    scroll_v_accum = 0.0, scroll_h_accum = 0.0;   // fractional wheel lines
    // GRID / SECTION spring-back after a wheel, stepped by the heartbeat.
    uint32_t  bouncing_grid_index    = 0;
    uint32_t  bouncing_section_index = 0;

    // ---- Text input (ime_sync)
    uint32_t  ime_widget   = 0;        // widget id of the published text target, 0 = none
    uint32_t  ime_epoch    = 0;
    neui_detail::ImeView ime_view;     // what the IME was told (or was found to agree with)
    bool      ime_overlay  = false;    // the target draws a composition
    uint32_t  ime_type = 0, ime_options = 0;
    int       ime_caret[3] = { -1, -1, -1 };   // x, y, h in px, as published
    uint32_t  ime_press    = 0;        // widget id a touch / click pressed since the last sync
    bool      ime_kb_up    = false;    // the soft keyboard was asked for
    bool      ime_restart  = false;    // the neui side ended a composition / the window came back: republish
    neui_detail::ImeWidgetState ime_seen;   // the target's state at the last sync (change detection)
    // neui keycodes whose KEYDOWN this frame took and whose KEYUP is still
    // owed: each gets exactly one (handle_key, or release_held_keys before the
    // frame is blocked by a modal dialog / message box, or paused).
    std::vector<uint32_t> keys_held;
    bool      ime_seen_valid  = false;
    bool      ime_caret_dirty = true;  // measure the caret again (a change, a paint)
    int       ime_b        = 0;        // the soft keyboard's height, dp (APPWINDOW only)

    // ---- Drag and drop (Stage 7)
    bool      drop_target  = false;    // platform_dnd_register_window: NeuiDnd answers drags for it
  };

  // Immortal, as the queue above.
  std::unordered_map<int, AndroidFrame*>& frames()
  {
    static auto* m = new std::unordered_map<int, AndroidFrame*>();
    return *m;
  }
  int      g_next_frame_id   = 1;
  int      g_appwindow_count = 0;
  bool     g_quit            = false;
  bool     g_in_paint        = false;   // a frame is being painted (painting() not empty)
  // The frames whose paint is in progress, innermost last: a paint handler
  // that enters a blocking call (a modal show, popup_menu, message_box) runs
  // the nested loop, which must not paint those frames again mid-recording.
  std::vector<int>& painting()
  {
    static auto* v = new std::vector<int>();
    return *v;
  }
  // EV_DESTROY was handled: the last Activity instance finished, nothing can
  // be shown or answered any more; every nested loop ends (main() is about
  // to return).
  bool     g_ending          = false;
  int      g_loop_depth      = 0;
  // The Activity is stopped (not visible): client timers wait, as they do
  // for a suspended iOS app and a hidden browser tab, and fire once (late) on
  // the way back - the TimerTable never catches up.
  bool     g_stopped         = false;
  bool     g_reduced_motion  = false;   // ANIMATOR_DURATION_SCALE == 0
  float    g_font_scale      = 1.0f;
  int      g_insets_px[4]    = { 0, 0, 0, 0 };   // l, t, r, b (EV_INSETS)
  int      g_ime_px          = 0;                // the soft keyboard's height (EV_IME_INSET)
  uint32_t g_ime_epochs      = 0;                // the last epoch handed out (all frames)
  bool     g_ime_log         = false;            // NEUI_ANDROID_IME_LOG=1: log every publish

  // DIALOG frames in the order their windows were made (Back closes the
  // topmost modal one). Immortal, as frames().
  std::vector<int>& dialog_order()
  {
    static auto* v = new std::vector<int>();
    return *v;
  }

  // Message boxes waiting for their EV_MSGBOX record, by token. Each entry
  // lives on the stack of the platform_message_box call that waits for it.
  struct PendingBox { bool waiting = true; int result = 0; Session* session = nullptr; };
  std::unordered_map<int, PendingBox*>& pending_boxes()
  {
    static auto* m = new std::unordered_map<int, PendingBox*>();
    return *m;
  }
  int      g_next_box_token  = 1;

  // ---- Stage 7 state ------------------------------------------------------------

  // The display (EV_ROTATION): Display.getRotation(), its size in px at that
  // rotation; -1 = not known yet.
  int      g_rotation = -1, g_disp_w = 0, g_disp_h = 0;

  // Document pickers waiting for their EV_DOC record, by token. Each entry
  // lives on the stack of the platform_file_dialog call that waits for it.
  struct PendingDoc { bool waiting = true; int outcome = 0; std::string uris; };
  std::unordered_map<int, PendingDoc*>& pending_docs()
  {
    static auto* m = new std::unordered_map<int, PendingDoc*>();
    return *m;
  }
  int      g_next_doc_token = 1;
  uint32_t g_doc_seq  = 0;          // <cache>/neui-docs/<n>
  uint32_t g_drop_seq = 0;          // <cache>/neui-drop/<n>
  std::string& cache_dir_cached() { static auto* s = new std::string(); return *s; }
  std::string& last_drop_dir()    { static auto* s = new std::string(); return *s; }

  // inotify over the directories of file-dialog paths: a file closed after a
  // write, or renamed onto a linked path, is copied to its document
  // (android_api.h). Watch descriptor -> directory.
  int g_inotify = -1;
  constexpr int IDENT_INOTIFY = 2;
  std::unordered_map<int, std::string>& watched_dirs()
  {
    static auto* m = new std::unordered_map<int, std::string>();
    return *m;
  }

  // Drag and drop. g_dnd_over = the frame a drag (from another app or in-app)
  // is over, the one that hears LEAVE; 0 = none.
  int g_dnd_over = 0;
  // A drag from another app, from its ENTER: the formats it offers (neui's).
  struct ExtDrag
  {
    int frame = 0;
    std::vector<std::string> mimes;
  };
  ExtDrag& ext_drag() { static auto* d = new ExtDrag(); return *d; }

  // The in-app drag (platform_dnd_begin_drag) in progress: it owns the
  // pointer stream of `frame` it was started from.
  struct AppDrag
  {
    int       frame    = 0;
    neui_detail::DataItem* item = nullptr;
    uint32_t  allowed  = 0;
    std::vector<std::string> mimes;
    std::vector<const char*> fmts;
    uint32_t  accepted = 0;     // the current target's answer
    uint32_t  result   = 0;
    bool      running  = true;
    bool      mouse    = false; // held by a mouse button, not a contact
    uint32_t  buttons  = 0;     // the mouse buttons as last seen
    uint32_t  meta     = 0;     // the newest sample's meta state
    bool      in_dispatch = false;            // an ENTER / MOVE of it is being dispatched
    bool      cancelled_in_dispatch = false;  // a nested loop began inside that dispatch
    bool      released = false;               // drag_release_stream ran
  };
  AppDrag* g_drag = nullptr;
  // Escape cancelled an in-app drag: its release is the drag's too, so no
  // widget hears a KEYUP whose KEYDOWN it never got.
  bool g_swallow_esc_up = false;

  ALooper* g_looper       = nullptr;
  bool     g_vsync_posted = false;   // a frame callback is pending
  bool     g_vsync_due    = false;   // it ran: paint at the next chance
  int64_t  g_vsync_ns     = 0;

  // The animation heartbeat: one 16 ms tick shared by every frame while any
  // of them animates (as on Linux and the web), 0 = idle.
  uint64_t g_next_tick_ms = 0;

  // One wheel notch scrolls this many lines (the Win32 default, as on Linux
  // and the web).
  constexpr int    ANDROID_WHEEL_LINES = 3;
  // A finger moving this far scrolls a LISTBOX / TREEVIEW one notch (iOS's
  // kScrollLinePointsPerNotch).
  constexpr double PAN_PX_PER_NOTCH = 24.0;

  uint64_t now_ms()
  {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000u + static_cast<uint64_t>(ts.tv_nsec) / 1000000u;
  }

  AndroidFrame* find_frame(int id)
  {
    auto it = frames().find(id);
    return it == frames().end() ? nullptr : it->second;
  }

  uint32_t dpi_for(float density)
  {
    const long dpi = std::lround(static_cast<double>(density) * 96.0);
    return dpi > 0 ? static_cast<uint32_t>(dpi) : 96u;
  }

  float bridge_density()
  {
    JNIEnv* e = env();
    if (!e || !g_bridge) return 1.0f;
    const float d = e->CallStaticFloatMethod(g_bridge, m_density);
    if (jni_failed(e) || !(d > 0.0f)) return 1.0f;
    return d;
  }

  void dispatch_metrics_changed(AndroidFrame* f)
  {
    Session* s = f->session;
    auto* wd = s ? s->get_widget(f->widget_index) : nullptr;
    if (!wd) return;
    neui_event_t ev = {};
    ev.type                  = NEUI_EVENT_METRICS_CHANGED;
    ev.data.metrics.widget   = { wd->widget_id };
    ev.data.metrics.ui_scale = neui_detail::painted_ui_scale();
    s->dispatch_event(&ev);
  }

  // ---- Vsync ---------------------------------------------------------------------

  void on_vsync(int64_t frame_time_ns, void*)
  {
    g_vsync_posted = false;
    g_vsync_due = true;
    g_vsync_ns = frame_time_ns;
  }

  void request_vsync()
  {
    if (g_vsync_posted || g_vsync_due || !g_looper) return;
    AChoreographer* ch = AChoreographer_getInstance();
    if (!ch) { g_vsync_due = true; return; }   // no display: paint unpaced
    AChoreographer_postFrameCallback64(ch, on_vsync, nullptr);
    g_vsync_posted = true;
  }

  // ---- Painting ---------------------------------------------------------------------

  bool paint_pending(const AndroidFrame* f)
  {
    if ((!f->needs_paint && f->damage.empty()) || !f->has_surface) return false;
    for (int id : painting()) if (id == f->id) return false;   // being painted, further out
    return true;
  }

  bool any_paint_pending()
  {
    for (auto& kv : frames())
      if (paint_pending(kv.second)) return true;
    return false;
  }

  constexpr int k_max_dropped = 30;

  void paint_window(AndroidFrame* f)
  {
    // Taken before painting, so an invalidation raised DURING the paint is
    // kept for the next frame. Partial only when nothing asked for a full
    // repaint since the last frame; paint_frame falls back to full when the
    // backend refuses or the damage covers most of the frame.
    const bool full = f->needs_paint;
    neui_detail::DamageRegion damage = std::move(f->damage);
    f->needs_paint = false;
    f->damage.clear();
    if (!f->session) return;
    auto* wd = f->session->get_widget(f->widget_index);
    if (!wd || !wd->render_ctx) return;
    neui_hwui_backend::set_vsync_time(g_vsync_ns);
    const int id = f->id;
    neui_render_ctx_t ctx = wd->render_ctx;
    painting().push_back(id);
    g_in_paint = true;
    f->session->paint_frame(ctx, f->widget_index, full ? nullptr : &damage);
    painting().pop_back();
    g_in_paint = !painting().empty();
    if (AndroidFrame* g = find_frame(id)) g->ime_caret_dirty = true;   // the paint placed the widgets
    // A paint callback reaches client code, which may have closed the frame
    // (its render context is then gone too).
    if (!(f = find_frame(id))) return;
    switch (neui_hwui_backend::last_present_status(ctx)) {
      case neui_hwui_backend::present_ok:
        f->dropped_in_a_row = 0;
        break;
      case neui_hwui_backend::present_no_surface:
        // Java has no surface for it (being destroyed, not yet replaced).
        // The frame stays dirty but is not painted again until an EV_SURFACE
        // record says a surface is there - otherwise this would retry at
        // every vsync for as long as the surface is gone.
        f->needs_paint = true;
        f->has_surface = false;
        break;
      case neui_hwui_backend::present_dropped:
        // Not shown (HWUI skipped it, a surface change was in progress, a
        // lost surface being retried, a partial frame whose retained content
        // went away): paint again at the next vsync, in full - the backend
        // refuses partial frames until a full one is presented - but not
        // forever. After k_max_dropped in a row (half a second at 60 Hz)
        // the frame counts as presented, so a renderer that drops every frame
        // cannot keep the loop repainting at the display rate; the next
        // invalidation or surface record tries again.
        if (++f->dropped_in_a_row < k_max_dropped) {
          f->needs_paint = true;
        } else {
          if (f->dropped_in_a_row == k_max_dropped)
            __android_log_print(ANDROID_LOG_WARN, k_tag,
                                "frame %d: %d frames in a row were not shown; waiting for a change",
                                f->id, k_max_dropped);
        }
        break;
      case neui_hwui_backend::present_failed:
        // The frame (and with it the damage moved out above) was not shown,
        // and what the surface holds is unknown: paint it again in full - at
        // the next vsync while a surface is there (none: present_no_surface
        // and EV_SURFACE handle that), within the same budget as a dropped
        // frame, so a frame that fails every time cannot spin the loop.
        if (!f->warned_drop) {
          __android_log_print(ANDROID_LOG_WARN, k_tag, "frame %d: a frame was dropped", f->id);
          f->warned_drop = true;
        }
        if (++f->dropped_in_a_row < k_max_dropped) {
          f->needs_paint = true;
        } else if (f->dropped_in_a_row == k_max_dropped) {
          __android_log_print(ANDROID_LOG_WARN, k_tag,
                              "frame %d: %d frames in a row failed; waiting for a change",
                              f->id, k_max_dropped);
        }
        break;
    }
  }

  void flush_pending_paints()
  {
    // Snapshot ids: a paint callback can create / destroy frames.
    std::vector<int> todo;
    for (auto& kv : frames())
      if (paint_pending(kv.second)) todo.push_back(kv.first);
    for (int id : todo)
      if (AndroidFrame* f = find_frame(id)) paint_window(f);
  }

  // ---- Timers (mirrors platform_web.cpp) ------------------------------------------

  bool any_window_animating()
  {
    for (auto& kv : frames()) {
      const AndroidFrame* f = kv.second;
      // The toast and the session clock only while the frame can show them:
      // a stopped app (no surface) does not wake every 16 ms for frames
      // nobody sees. EV_SURFACE / EV_START re-arm the heartbeat.
      if (((f->toast_anim || f->clock_anim) && f->has_surface) || f->pan_anim ||
          f->bouncing_grid_index || f->bouncing_section_index)
        return true;
    }
    return false;
  }

  void arm_heartbeat()
  {
    if (g_next_tick_ms == 0) g_next_tick_ms = now_ms() + 16;
  }

  bool pan_bounce_step(AndroidFrame* f);
  void stop_fling(AndroidFrame* f);
  void ime_before_input(AndroidFrame* f);
  void ime_forget(AndroidFrame* f);
  void feed_pan(AndroidFrame* f, double dx, double dy, bool began, bool changed, bool ended,
                bool momentum, bool momentum_ended);

  // Advance a wheel's GRID / SECTION spring-back by one 16 ms step (mirrors
  // platform_web.cpp step_scroll_bounce).
  void step_wheel_bounce(AndroidFrame* f)
  {
    using namespace neui_detail;
    Session* s = f->session;
    if (f->bouncing_grid_index) {
      auto* hw = s->get_widget(f->bouncing_grid_index);
      GridModel* model = hw ? hw->grid_model_ptr() : nullptr;
      if (!model) {
        f->bouncing_grid_index = 0;
      } else {
        auto cfg = grid_read_config(hw->attrs.get());
        GridViewport vp = grid_compute_viewport(*model, hw->width, hw->height,
                                                 cfg.row_h, cfg.header_h);
        bool more = grid_scroll_bounce_step(*model, vp, cfg.row_h);
        s->invalidate_widget_rect(f->bouncing_grid_index);
        if (!more) f->bouncing_grid_index = 0;
      }
    }
    if (f->bouncing_section_index) {
      auto* sw = s->get_widget(f->bouncing_section_index);
      SectionScrollState* st = sw ? sw->scroll_state_ptr() : nullptr;
      const SectionLayout* L = sw ? sw->section_layout_ptr() : nullptr;
      if (!st || !L) {
        f->bouncing_section_index = 0;
      } else {
        bool more_v = section_scroll_bounce_step(*st, *L, false);
        bool more_h = section_scroll_bounce_step(*st, *L, true);
        s->invalidate_widget_rect(f->bouncing_section_index);
        if (!more_v && !more_h) f->bouncing_section_index = 0;
        // SCROLL_CHANGED reaches client code, which may close the frame:
        // last, and the caller re-resolves the frame by id.
        sw->notify_scroll_changed();
      }
    }
  }

  // One frame of a touch pan's momentum + spring-back (iOS scrollTick:).
  void step_pan(AndroidFrame* f, uint64_t now)
  {
    if (f->pan_kind == PAN_NONE) { f->pan_anim = false; f->fling.stop(); return; }
    const int id = f->id;
    if (f->fling.active) {
      const double dt = static_cast<double>(now - f->fling_last_ms) / 1000.0;
      f->fling_last_ms = now;
      double dx = 0.0, dy = 0.0;
      const bool spent = f->fling.step(dt, dx, dy);
      feed_pan(f, dx, dy, false, false, false, true, spent);
      if (!(f = find_frame(id))) return;   // a SCROLL_CHANGED handler closed it
    }
    const bool settling = pan_bounce_step(f);
    if (!(f = find_frame(id))) return;
    f->pan_anim = f->fling.active || settling;
    if (!f->pan_anim) f->pan_kind = PAN_NONE;   // the pan is over: nothing latched any more
  }

  void tick_animations()
  {
    const uint64_t now = now_ms();
    std::vector<int> ids;
    for (auto& kv : frames()) ids.push_back(kv.first);
    for (int id : ids) {
      AndroidFrame* f = find_frame(id);
      if (!f || !f->session) continue;
      if (f->toast_anim) f->needs_paint = true;
      step_wheel_bounce(f);
      if (!(f = find_frame(id))) continue;
      if (f->pan_anim) step_pan(f, now);
      if (!(f = find_frame(id))) continue;
      if (f->clock_anim && f->has_surface)
        f->clock_anim = f->session->animation_tick(f->widget_index) != 0;
    }
  }

  // Client timers (NEUI_API_TIMER): one tick per session at the shortest live
  // interval; the session's TimerTable owns each timer's deadline. Immortal,
  // as on Linux and the web: ~Session calls platform_timer_stop, and static
  // destruction order across TUs is unspecified.
  struct ClientTick { uint32_t interval_ms; uint64_t next_ms; };
  std::unordered_map<Session*, ClientTick>& client_timer_sessions()
  {
    static auto* m = new std::unordered_map<Session*, ClientTick>();
    return *m;
  }

  void service_client_timers()
  {
    auto& m = client_timer_sessions();
    if (m.empty() || g_stopped) return;
    const uint64_t now = now_ms();
    std::vector<Session*> due;   // a handler may add or remove timers / sessions
    for (auto& kv : m)
      if (now >= kv.second.next_ms) due.push_back(kv.first);
    for (Session* s : due) {
      auto it = m.find(s);
      if (it == m.end()) continue;
      it->second.next_ms = now + it->second.interval_ms;
      s->tick_client_timers();
    }
  }

  // Touch deadlines (a long press needs no movement to fire). Every queued
  // sample has been fed by the drain before this runs; `oldest_pending`
  // guards against one that arrived since.
  void perform_touch(AndroidFrame* f, const neui_detail::TouchActions& acts);

  void service_touch()
  {
    const uint64_t now = now_ms();
    std::vector<int> ids;
    for (auto& kv : frames())
      if (kv.second->gesture.next_deadline_ms() <= now) ids.push_back(kv.first);
    for (int id : ids) {
      AndroidFrame* f = find_frame(id);
      if (!f) continue;
      const auto acts = f->gesture.tick(now, oldest_pending_touch_ms(id));
      if (acts.count) perform_touch(f, acts);
    }
  }

  void service_timers()
  {
    service_client_timers();
    service_touch();
    if (g_next_tick_ms == 0) return;
    const uint64_t now = now_ms();
    if (now < g_next_tick_ms) return;
    tick_animations();
    g_next_tick_ms = any_window_animating() ? now + 16 : 0;
  }

  // pollOnce timeout: until the heartbeat, a client timer or a touch deadline
  // is due, or none.
  int wait_timeout_ms(int cap_ms)
  {
    uint64_t due = g_next_tick_ms;
    if (!g_stopped)
      for (auto& kv : client_timer_sessions())
        if (due == 0 || kv.second.next_ms < due) due = kv.second.next_ms;
    for (auto& kv : frames()) {
      const uint64_t d = kv.second->gesture.next_deadline_ms();
      if (d != neui_detail::k_touch_no_deadline && (due == 0 || d < due)) due = d;
    }
    int t = -1;
    if (due != 0) {
      const uint64_t now = now_ms();
      t = due <= now ? 0 : static_cast<int>(due - now);
    }
    if (cap_ms >= 0 && (t < 0 || t > cap_ms)) t = cap_ms;
    return t;
  }

  // ---- Frame geometry ------------------------------------------------------------

  // The system bars + cutout at this frame's density. On a change the content
  // area moves: a RESIZE when the height below the top inset changed, and
  // METRICS_CHANGED either way (rotation moves the cutout from the top to a
  // side, the navigation bar from the bottom to a side).
  // The Activity's frame lies under the bars; a DIALOG's window is a floating
  // window inside them (NeuiDialogs.availablePx), so it has none.
  void insets_at(const AndroidFrame* f, float density, int& l, int& t, int& r, int& b)
  {
    if (f->is_dialog) { l = t = r = b = 0; return; }
    l = neui_detail::android_px_to_dp_cover(g_insets_px[0], density);
    t = neui_detail::android_px_to_dp_cover(g_insets_px[1], density);
    r = neui_detail::android_px_to_dp_cover(g_insets_px[2], density);
    b = neui_detail::android_px_to_dp_cover(g_insets_px[3], density);
  }

  void apply_insets(AndroidFrame* f)
  {
    Session* s = f->session;
    auto* wd = s ? s->get_widget(f->widget_index) : nullptr;
    if (!wd || !f->target || f->is_dialog) return;
    int l = 0, t = 0, r = 0, b = 0;
    insets_at(f, f->density, l, t, r, b);
    if (l == f->ins_l && t == f->ins_t && r == f->ins_r && b == f->ins_b) return;
    const int old_top = s->frame_top_inset(f->widget_index);
    f->ins_l = l; f->ins_t = t; f->ins_r = r; f->ins_b = b;
    const int id = f->id;
    const int new_top = s->frame_top_inset(f->widget_index);
    // No RESIZE before the surface's size is known: the first insets arrive
    // ahead of the first surface, and wd's size is still the create size.
    if (new_top != old_top && f->px_w > 0 && f->px_h > 0 && wd->width > 0 && wd->height > 0) {
      neui_event_t re = {};
      re.type               = NEUI_EVENT_RESIZE;
      re.data.resize.widget = { wd->widget_id };
      re.data.resize.width  = wd->width;
      re.data.resize.height = wd->height - new_top;
      s->dispatch_event(&re);
      if (!(f = find_frame(id))) return;
    }
    dispatch_metrics_changed(f);
    if ((f = find_frame(id))) f->needs_paint = true;
  }

  // The surface is pw x ph physical px at `density`: the frame's logical size
  // follows (RESIZE when it changed), the backend gets the exact density and
  // the next frame is full.
  void apply_geometry(AndroidFrame* f, uint32_t pw, uint32_t ph, float density)
  {
    Session* s = f->session;
    auto* wd = s ? s->get_widget(f->widget_index) : nullptr;
    if (!wd || pw == 0 || ph == 0) return;
    if (!(density > 0.0f)) density = f->density;
    const int id = f->id;
    if (density != f->density) {
      f->density = density;
      s->on_dpi_changed(f->widget_index, dpi_for(density));
      if (!(f = find_frame(id)) || !(wd = s->get_widget(f->widget_index))) return;
      if (wd->render_ctx) neui_hwui_backend::set_scale(wd->render_ctx, density);
    }
    f->px_w = pw;
    f->px_h = ph;
    s->resize_render_ctx(f->widget_index, pw, ph);
    // The insets in dp depend on the density; their own RESIZE is folded into
    // the one below when the size changes too.
    insets_at(f, density, f->ins_l, f->ins_t, f->ins_r, f->ins_b);
    const int wlog = static_cast<int>(std::lround(static_cast<double>(pw) / density));
    const int hlog = static_cast<int>(std::lround(static_cast<double>(ph) / density));
    if (wd->width != wlog || wd->height != hlog) {
      wd->width  = wlog;
      wd->height = hlog;
      neui_event_t re = {};
      re.type               = NEUI_EVENT_RESIZE;
      re.data.resize.widget = { wd->widget_id };
      re.data.resize.width  = wlog;
      re.data.resize.height = hlog - s->frame_top_inset(f->widget_index);
      s->dispatch_event(&re);
    }
    if (AndroidFrame* g = find_frame(id)) g->needs_paint = true;   // the handler may close it
  }

  // ---- Teardown --------------------------------------------------------------------

  // The frame's renderer is destroyed already (teardown_window releases the
  // render context first); a DIALOG's window is asked to go after that, so
  // its Surface never outlives the renderer bound to it unannounced.
  void release_target(AndroidFrame* f)
  {
    if (!f->target) return;
    if (JNIEnv* e = env()) {
      e->CallStaticVoidMethod(g_bridge, m_detach, f->target);
      jni_failed(e);
      if (f->is_dialog && g_dialogs) {
        e->CallStaticVoidMethod(g_dialogs, m_close_dialog, f->target);
        jni_failed(e);
      }
      e->DeleteGlobalRef(f->target);
    }
    f->target = nullptr;
    f->has_surface = false;
  }

  // The topmost DIALOG of `s` whose modal show is still blocking, or null.
  AndroidFrame* top_modal_dialog(Session* s)
  {
    auto& order = dialog_order();
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
      AndroidFrame* f = find_frame(*it);
      if (!f || f->session != s) continue;
      auto* fw = dynamic_cast<FrameWidget*>(s->get_widget(f->widget_index));
      if (fw && fw->modal_pump_active()) return f;
    }
    return nullptr;
  }

  // Whether `f`'s input is blocked: a message box it owns is waiting, or a
  // DIALOG it owns is in its modal show. Worked out from that state each time
  // rather than kept as a flag the enable / disable calls set, so the
  // overlapping cases come out right (a modal dialog and a message box on the
  // same owner, closed in either order; a dialog whose owner went first).
  bool frame_blocked(const AndroidFrame* f)
  {
    if (f->boxes_open > 0) return true;
    Session* s = f->session;
    if (!s) return false;
    for (int id : dialog_order()) {
      const AndroidFrame* g = find_frame(id);
      if (!g || g->session != s) continue;
      auto* fw = dynamic_cast<FrameWidget*>(s->get_widget(g->widget_index));
      if (fw && fw->modal_pump_active() && fw->owner_index == f->widget_index) return true;
    }
    return false;
  }

  // The teardown every close path shares (a close request, widget destroy, the
  // Activity finishing). A DIALOG first ends its modal show through
  // Session::end_modal - the pump unwinds and the focus the dialog took goes
  // back - and gives a modal owner its input back, as on Linux and the web.
  // end_modal dispatches focus events into client code, which may tear this
  // very frame down: it is looked up again by id after that.
  void teardown_window(AndroidFrame* f, WidgetData* wd)
  {
    Session* s = f->session;
    ime_forget(f);   // no client code
    // Every DIALOG ends its modal show here - also one whose owner is gone
    // already (a close request on it would otherwise leave its show blocked);
    // only giving the owner its input back needs the owner.
    if (f->is_dialog && s && wd && wd->is_dialog()) {
      const uint32_t idx       = wd->index;
      const uint32_t owner_idx = wd->owner_index;
      const bool modal = !wd->attrs || wd->attrs->get_int(NEUI_ATTR_MODAL, 1) != 0;
      if (dynamic_cast<FrameWidget*>(wd)) {
        const int id = f->id;
        s->end_modal(idx);
        if (!(f = find_frame(id))) return;
        wd = s->get_widget(idx);
      }
      void* owner_native = owner_idx != 0 && s->_widgets.exists(owner_idx)
                             ? s->_widgets[owner_idx].native_handle : nullptr;
      if (modal && owner_native) platform_set_window_enabled(owner_native, true);
    }
    auto* backend = platform_get_backend();
    if (wd && wd->render_ctx && backend) {
      if (s) s->_asset_manager.release_context(wd->render_ctx, backend);
      backend->destroy_context(wd->render_ctx);
      wd->render_ctx = nullptr;
    }
    if (wd) wd->native_handle = nullptr;
    release_target(f);
    // Drag and drop: no LEAVE for a frame that goes (as on the web), an
    // in-app drag started in it ends.
    if (f->drop_target && g_dnd) {
      if (JNIEnv* e = env()) {
        e->CallStaticVoidMethod(g_dnd, m_dnd_target, static_cast<jint>(f->id), JNI_FALSE);
        jni_failed(e);
      }
    }
    if (g_dnd_over == f->id) g_dnd_over = 0;
    // Only the id: a DnD dispatch further out may still be reading the
    // formats this drag holds (the frame can close from its own handler).
    if (ext_drag().frame == f->id) ext_drag().frame = 0;
    if (g_drag && g_drag->frame == f->id) g_drag->running = false;
    const bool was_app = f->counted;
    if (f->is_dialog) {
      auto& order = dialog_order();
      for (auto it = order.begin(); it != order.end(); ++it)
        if (*it == f->id) { order.erase(it); break; }
    }
    frames().erase(f->id);
    delete f;
    if (was_app && g_appwindow_count > 0 && --g_appwindow_count <= 0)
      g_quit = true;
  }

  // Client gets APP_QUIT (and may veto), then the frame is torn down. `gone`
  // (the Activity was destroyed): the client still hears APP_QUIT but cannot
  // keep a frame whose surface will never come back.
  void handle_close(AndroidFrame* f, bool gone = false)
  {
    Session* s = f->session;
    const int id = f->id;
    neui_event_t ev = {};
    ev.type = NEUI_EVENT_APP_QUIT;
    if (auto* fw = s ? s->get_widget(f->widget_index) : nullptr)
      ev.data.mouse.widget.id = fw->widget_id;   // the frame closing
    const bool allow = !s || s->dispatch_event(&ev);
    f = find_frame(id);   // the handler may have destroyed the frame itself
    if (!f || (!allow && !gone)) return;
    teardown_window(f, s ? s->get_widget(f->widget_index) : nullptr);
  }

  // Dialogs first, newest first (as their owners would take them along), then
  // the rest.
  void close_all_frames()
  {
    std::vector<int> ids;
    const auto& order = dialog_order();
    for (auto it = order.rbegin(); it != order.rend(); ++it) ids.push_back(*it);
    for (auto& kv : frames())
      if (!kv.second->is_dialog) ids.push_back(kv.first);
    for (int id : ids)
      if (AndroidFrame* f = find_frame(id)) handle_close(f, /*gone*/true);
  }

  // ---- Pointer: shared helpers -----------------------------------------------------

  // Takes the Session, not the frame: the dispatch runs client code, which
  // may close the frame (teardown deletes the AndroidFrame). Callers that use
  // their frame afterwards re-resolve it by id.
  void send_mouse(Session* s, neui_event_type_t type, uint32_t target,
                  float lx, float ly, uint32_t buttonmap)
  {
    if (target == 0 || !s) return;
    auto* hw = s->get_widget(target);
    if (!hw) return;
    neui_event_t ev = {};
    ev.type                 = type;
    ev.data.mouse.widget    = { hw->widget_id };
    ev.data.mouse.x         = static_cast<int>(lx);
    ev.data.mouse.y         = static_cast<int>(ly);
    ev.data.mouse.buttonmap = buttonmap;
    s->dispatch_mouse_event(target, &ev);
  }

  uint32_t widget_id_of(Session* s, uint32_t idx)
  {
    auto* w = idx ? s->get_widget(idx) : nullptr;
    return w ? w->widget_id : 0u;
  }

  uint32_t find_scrolling_section(Session* s, uint32_t hit)
  {
    auto* hw = s->get_widget(hit);
    if (hw && hw->scroll_state_ptr()) return hit;
    for (uint32_t p : s->_widgets.get_all_parents(hit)) {
      auto* pw = s->get_widget(p);
      if (pw && pw->scroll_state_ptr()) return p;
    }
    return 0;
  }

  // ---- Touch: the pan (ports platform_ios.mm pickScrollTargetAt: / feedScroll) --

  // Whether a pan starting on `hit` could scroll something (the classifier's
  // can_pan): a GRID, a scrolling SECTION around it, or a line-scrolled list.
  // The cheap test at the DOWN; the real latch (with the wheel probe) is at
  // the pan's start, pick_pan_target.
  bool could_pan(Session* s, uint32_t hit)
  {
    if (hit == 0) return false;
    auto* hw = s->get_widget(hit);
    if (!hw) return false;
    if (hw->grid_model_ptr()) return true;
    if (find_scrolling_section(s, hit) != 0) return true;
    const char* t = hw->type;
    return t && (!std::strcmp(t, NEUI_W_LISTBOX) || !std::strcmp(t, NEUI_W_TREEVIEW));
  }

  void pick_pan_target(AndroidFrame* f, float x, float y)
  {
    Session* s = f->session;
    f->pan_kind      = PAN_NONE;
    f->scroll_widget = 0;
    f->scroll_inner  = 0;
    if (f->touch_combo) { f->pan_kind = PAN_COMBO; return; }
    const uint32_t hit = s->widget_at(x, y, f->widget_index);
    auto* hw = hit ? s->get_widget(hit) : nullptr;
    if (!hw) return;
    f->scroll_inner = hit;
    if (hw->grid_model_ptr()) {
      f->pan_kind      = PAN_GRID;
      f->scroll_widget = hit;
      return;
    }
    if (uint32_t sec = find_scrolling_section(s, hit)) {
      f->pan_kind      = PAN_SECTION;
      f->scroll_widget = sec;
      return;
    }
    // A line widget (LISTBOX / TREEVIEW): only when it really takes a wheel
    // notch, probed and undone (iOS), so a pan over a list that cannot scroll
    // stays inert.
    if (hw->emit_events && hw->enabled) {
      neui_event_t probe = {};
      probe.type                     = NEUI_EVENT_MOUSE_WHEEL;
      probe.data.wheel.widget        = { hw->widget_id };
      probe.data.wheel.x             = static_cast<int>(x);
      probe.data.wheel.y             = static_cast<int>(y);
      probe.data.wheel.delta         = 1;
      // The probe runs client code, which may close the frame: the frame's
      // state is written first and taken back on a miss (by id).
      const int id = f->id;
      f->pan_kind = PAN_LINE;
      if (s->dispatch_wheel_event(hit, &probe)) {
        neui_event_t undo = probe;
        undo.data.wheel.delta = -1;
        s->dispatch_wheel_event(hit, &undo);
      } else if (AndroidFrame* g = find_frame(id)) {
        g->pan_kind = PAN_NONE;
      }
    }
  }

  neui_detail::ScrollWheelInput pan_input(double delta_px, bool began, bool changed, bool ended,
                                          bool momentum, bool momentum_ended)
  {
    neui_detail::ScrollWheelInput in;
    in.precise        = true;   // a finger is pixel-precise: rubber band on
    in.delta_px       = delta_px;
    in.phase_began    = began;
    in.phase_changed  = changed;
    in.phase_ended    = ended;
    in.momentum       = momentum;
    in.momentum_ended = momentum_ended;
    return in;
  }

  // One (dx, dy) of finger motion (touch_gesture.h: content follows the
  // finger) into the latched target. Mirrors iOS feedScrollDX: - the GRID
  // and SECTION kinetics, the inner widget's first refusal inside a scrolling
  // SECTION, and whole notches for the line widgets.
  void feed_pan(AndroidFrame* f, double dx, double dy, bool began, bool changed, bool ended,
                bool momentum, bool momentum_ended)
  {
    using namespace neui_detail;
    Session* s = f->session;

    if (f->pan_kind == PAN_COMBO) {
      if (!changed) return;
      bool horiz = false;
      const int notch = pan_delta_to_notch(dx, dy, PAN_PX_PER_NOTCH,
                                           f->line_accum_x, f->line_accum_y, horiz);
      if (notch != 0 && !horiz) s->handle_combo_wheel(f->pan_ox, f->pan_oy, notch);
      return;
    }

    if (f->pan_kind == PAN_GRID) {
      auto* hw = s->get_widget(f->scroll_widget);
      GridModel* model = hw ? hw->grid_model_ptr() : nullptr;
      if (!model) return;
      auto cfg = grid_read_config(hw->attrs.get());
      GridViewport vp = grid_compute_viewport(*model, hw->width, hw->height,
                                               cfg.row_h, cfg.header_h);
      // GRID kinetics are vertical-only, as on iOS and macOS.
      GridWheelInput in = pan_input(dy, began, changed, ended, momentum, momentum_ended);
      GridWheelAction act = grid_scroll_wheel(*model, vp, cfg.row_h, in);
      if (act.changed) s->invalidate_widget_rect(f->scroll_widget);
      if (act.start_bounce) { f->pan_anim = true; arm_heartbeat(); }
      return;
    }

    if (f->pan_kind == PAN_SECTION) {
      const int id = f->id;
      // A widget below the section gets first refusal on the live drag (a
      // LISTBOX inside a scrolling SECTION keeps scrolling itself).
      if (changed && !momentum && (dx != 0.0 || dy != 0.0) &&
          f->scroll_inner != 0 && f->scroll_inner != f->scroll_widget) {
        bool horiz = false;
        const int notch = pan_delta_to_notch(dx, dy, PAN_PX_PER_NOTCH,
                                             f->line_accum_x, f->line_accum_y, horiz);
        if (notch != 0) {
          neui_event_t ev = {};
          ev.type                     = NEUI_EVENT_MOUSE_WHEEL;
          ev.data.wheel.delta         = notch;
          ev.data.wheel.is_horizontal = horiz ? 1 : 0;
          ev.data.wheel.buttonmap     = android_buttonmap(0, f->touch_meta, false);
          if (s->dispatch_wheel_event(f->scroll_inner, &ev, f->scroll_widget)) return;
          // Refused - but the dispatch ran client code: look the frame and
          // the section up again.
          if (!(f = find_frame(id))) return;
        }
      }
      auto* sw = s->get_widget(f->scroll_widget);
      SectionScrollState* st = sw ? sw->scroll_state_ptr() : nullptr;
      const SectionLayout* L = sw ? sw->section_layout_ptr() : nullptr;
      if (!st || !L) return;
      const bool has_v = section_axis_has_v(st->axis);
      const bool has_h = section_axis_has_h(st->axis);
      ScrollWheelAction av{}, ah{};
      const bool phase_signal = began || ended || momentum || momentum_ended;
      if (has_v && (dy != 0.0 || phase_signal))
        av = section_scroll_wheel_kinetic(*st, *L, pan_input(dy, began, changed, ended, momentum,
                                                             momentum_ended), false);
      if (has_h && (dx != 0.0 || phase_signal))
        ah = section_scroll_wheel_kinetic(*st, *L, pan_input(dx, began, changed, ended, momentum,
                                                             momentum_ended), true);
      if (av.start_bounce || ah.start_bounce) { f->pan_anim = true; arm_heartbeat(); }
      if (av.changed || ah.changed) {
        s->invalidate_widget_rect(f->scroll_widget);
        sw->notify_scroll_changed();   // client code: nothing of `f` after it
      }
      return;
    }

    if (f->pan_kind == PAN_LINE) {
      // Whole notches of the live drag only; no momentum for line widgets
      // (desktop wheel parity, as iOS).
      if (!changed) return;
      bool horiz = false;
      const int notch = pan_delta_to_notch(dx, dy, PAN_PX_PER_NOTCH,
                                           f->line_accum_x, f->line_accum_y, horiz);
      if (notch == 0) return;
      neui_event_t ev = {};
      ev.type                     = NEUI_EVENT_MOUSE_WHEEL;
      ev.data.wheel.delta         = notch;
      ev.data.wheel.is_horizontal = horiz ? 1 : 0;
      ev.data.wheel.buttonmap     = android_buttonmap(0, f->touch_meta, false);
      s->dispatch_wheel_event(f->scroll_inner, &ev);
    }
  }

  // One spring-back step of the latched target; true while it still moves.
  bool pan_bounce_step(AndroidFrame* f)
  {
    using namespace neui_detail;
    Session* s = f->session;
    if (f->pan_kind == PAN_GRID) {
      auto* hw = s->get_widget(f->scroll_widget);
      GridModel* model = hw ? hw->grid_model_ptr() : nullptr;
      if (!model) return false;
      auto cfg = grid_read_config(hw->attrs.get());
      GridViewport vp = grid_compute_viewport(*model, hw->width, hw->height,
                                               cfg.row_h, cfg.header_h);
      const bool more = grid_scroll_bounce_step(*model, vp, cfg.row_h);
      s->invalidate_widget_rect(f->scroll_widget);
      return more;
    }
    if (f->pan_kind == PAN_SECTION) {
      auto* sw = s->get_widget(f->scroll_widget);
      SectionScrollState* st = sw ? sw->scroll_state_ptr() : nullptr;
      const SectionLayout* L = sw ? sw->section_layout_ptr() : nullptr;
      if (!st || !L) return false;
      const bool more_v = section_scroll_bounce_step(*st, *L, false);
      const bool more_h = section_scroll_bounce_step(*st, *L, true);
      s->invalidate_widget_rect(f->scroll_widget);
      sw->notify_scroll_changed();
      return more_v || more_h;
    }
    return false;   // line widgets have no spring-back
  }

  // A pan begins: a glide still running on the previous target ends (as a
  // new touch stops a native scroll view), and a spring-back still running
  // on a DIFFERENT target is handed to the wheel's bounce stepper so it
  // settles instead of freezing over the edge.
  void begin_pan(AndroidFrame* f, float x, float y)
  {
    const int id = f->id;
    stop_fling(f);
    if (!(f = find_frame(id))) return;
    if (f->pan_anim && f->pan_kind == PAN_GRID) f->bouncing_grid_index = f->scroll_widget;
    if (f->pan_anim && f->pan_kind == PAN_SECTION) f->bouncing_section_index = f->scroll_widget;
    f->pan_anim     = false;
    f->line_accum_x = 0.0;
    f->line_accum_y = 0.0;
    f->pan_ox = x;
    f->pan_oy = y;
    pick_pan_target(f, x, y);   // its wheel probe reaches client code
    if (!(f = find_frame(id))) return;
    if (f->pan_kind == PAN_GRID && f->bouncing_grid_index == f->scroll_widget)
      f->bouncing_grid_index = 0;   // the new pan's phase_began takes it over
    if (f->pan_kind == PAN_SECTION && f->bouncing_section_index == f->scroll_widget)
      f->bouncing_section_index = 0;
    if (f->pan_kind == PAN_NONE) return;
    f->panning = true;
    // The press under the finger never became one (a deferred target), but
    // hover may have lit something: the content is about to move under it.
    f->session->set_pressed(0);
    f->session->set_hovered(0);   // MOUSE_LEAVE: client code
    if (!(f = find_frame(id))) return;
    feed_pan(f, 0.0, 0.0, true, false, false, false, false);
  }

  void end_pan(AndroidFrame* f, double vx, double vy, bool cancelled)
  {
    const int id = f->id;
    if (f->pan_kind == PAN_NONE) return;
    feed_pan(f, 0.0, 0.0, false, false, true, false, false);
    if (!(f = find_frame(id))) return;
    // Only a real release flings; an interrupted pan stops dead (iOS).
    f->panning = false;
    if (!cancelled && (f->pan_kind == PAN_GRID || f->pan_kind == PAN_SECTION) &&
        f->fling.start(vx, vy)) {
      f->fling_last_ms = now_ms();
      f->pan_anim = true;
      arm_heartbeat();
      return;
    }
    const bool settling = pan_bounce_step(f);   // SCROLL_CHANGED: client code
    if (!(f = find_frame(id))) return;
    if (settling) { f->pan_anim = true; arm_heartbeat(); }
    else          f->pan_kind = PAN_NONE;        // nothing in flight: unlatch
  }

  // A glide ends early (a new touch, pause): the kinetics hear its end as
  // they would at the glide's natural end (momentum_ended), so they arm
  // the spring-back if the content is over an edge; the latched target
  // stays until that settles (step_pan unlatches it).
  void stop_fling(AndroidFrame* f)
  {
    if (!f->fling.active) return;
    const int id = f->id;
    f->fling.stop();
    feed_pan(f, 0.0, 0.0, false, false, false, true, true);
    if (!(f = find_frame(id))) return;
    f->pan_anim = true;    // one heartbeat step decides whether it still settles
    arm_heartbeat();
  }

  // ---- Touch: performing the classifier's actions ---------------------------------

  uint32_t touch_buttonmap(const AndroidFrame* f, bool held)
  {
    // The touch path's own button: the classifier decides left / right, the
    // meta state adds the modifiers (a stylus barrel button does not turn a
    // classified left press into a right one).
    return neui_detail::android_buttonmap(0, f->touch_meta, false) | (held ? NEUI_MK_LBUTTON : 0u);
  }

  // Ends a left press with no CLICK: the pressed widget gets its UP, so a
  // KNOB / SLIDER grab ends its GESTURE_BEGIN with a GESTURE_END - an
  // automation host needs them paired, whatever ended the touch (ACTION_CANCEL,
  // pause, the frame going). The web host's long press does the same.
  // `bm`: the release's buttonmap; the touch path's own when omitted.
  void end_press(AndroidFrame* f, float x, float y, int64_t bm_or_touch = -1)
  {
    Session* s = f->session;
    const uint32_t pressed = s->_pressed_widget;
    const uint32_t bm = bm_or_touch >= 0 ? static_cast<uint32_t>(bm_or_touch) : touch_buttonmap(f, false);
    s->set_pressed(0);
    if (pressed) send_mouse(s, NEUI_EVENT_MOUSE_BUTTON_UP, pressed, x, y, bm);   // `f` may be gone after
  }

  void perform_touch(AndroidFrame* f, const neui_detail::TouchActions& acts)
  {
    using neui_detail::TouchActionKind;
    // Every dispatch below runs client code, which may close the frame
    // (teardown deletes the AndroidFrame): the frame's own state is written
    // BEFORE a dispatch, and the frame is looked up again by id after it.
    const int id = f->id;
    for (uint32_t k = 0; k < acts.count; ++k) {
      if (!(f = find_frame(id)) || !f->session) return;   // a handler closed the frame
      Session* s = f->session;
      const auto& a = acts[k];
      switch (a.kind) {
        case TouchActionKind::MouseDown:
        case TouchActionKind::DblClick: {
          // A deferred tap comes whole: DOWN (or DBLCLICK), UP, CLICK at the
          // release point.
          const bool tap = k + 1 < acts.count && acts[k + 1].kind == TouchActionKind::MouseUp;
          if (f->touch_combo) {
            // The open combo list: a tap commits or closes it, nothing else.
            if (tap) { k += 2; s->handle_combo_click(a.x, a.y); }
            break;
          }
          const uint32_t hit = s->widget_at(a.x, a.y, f->widget_index);
          if (tap && widget_id_of(s, hit) != a.target) {
            // Lifted on another widget than it went down on: no tap (iOS).
            f->gesture.tap_rejected();
            k += 2;
            break;
          }
          const uint32_t bm = touch_buttonmap(f, true);
          f->ime_press = widget_id_of(s, hit);   // a text widget brings up the keyboard
          s->set_focus(hit);     // FOCUS events: client code
          s->set_pressed(hit);
          send_mouse(s, a.kind == TouchActionKind::DblClick ? NEUI_EVENT_MOUSE_BUTTON_DBLCLICK
                                                           : NEUI_EVENT_MOUSE_BUTTON_DOWN,
                     hit, a.x, a.y, bm);
          break;
        }
        case TouchActionKind::MouseMove: {
          uint32_t target = s->_pressed_widget;
          if (target == 0) target = s->widget_at(a.x, a.y, f->widget_index);
          send_mouse(s, NEUI_EVENT_MOUSE_MOVE, target, a.x, a.y, touch_buttonmap(f, true));
          break;
        }
        case TouchActionKind::MouseUp: {
          if (f->touch_combo) break;
          const uint32_t hit     = s->widget_at(a.x, a.y, f->widget_index);
          const uint32_t pressed = s->_pressed_widget;
          const uint32_t bm      = touch_buttonmap(f, false);
          f->up_hit     = hit;
          f->up_pressed = pressed;
          s->set_pressed(0);
          // A finger's release belongs to its press (an implicit capture):
          // the UP goes to the pressed widget even when the finger strayed off
          // it, or a KNOB dragged past its edge would never hear the release -
          // a touch has no later hover move to end the grab, as a mouse does.
          send_mouse(s, NEUI_EVENT_MOUSE_BUTTON_UP, pressed ? pressed : hit, a.x, a.y, bm);
          break;
        }
        case TouchActionKind::Click: {
          if (f->touch_combo) break;
          const uint32_t hit = f->up_hit, pressed = f->up_pressed;
          const uint32_t bm  = touch_buttonmap(f, false);
          f->up_hit = f->up_pressed = 0;
          // CLICK only when the release lands on the pressed widget, as on
          // every desktop host.
          if (hit != 0 && hit == pressed && s->get_widget(hit))
            send_mouse(s, NEUI_EVENT_MOUSE_BUTTON_CLICK, hit, a.x, a.y, bm);
          break;
        }
        case TouchActionKind::RButtonDown: {
          if (f->touch_combo) break;
          const uint32_t hit = s->widget_at(a.x, a.y, f->widget_index);
          f->up_hit = hit;
          send_mouse(s, NEUI_EVENT_MOUSE_RBUTTON_DOWN, hit, a.x, a.y,
                     neui_detail::android_buttonmap(0, f->touch_meta, false) | NEUI_MK_RBUTTON);
          break;
        }
        case TouchActionKind::RButtonUp: {
          if (f->touch_combo) break;
          const uint32_t hit = f->up_hit;
          const uint32_t bm  = neui_detail::android_buttonmap(0, f->touch_meta, false);
          f->up_hit = 0;
          // The DOWN may have opened a menu that took the widget away.
          if (hit && s->get_widget(hit)) send_mouse(s, NEUI_EVENT_MOUSE_RBUTTON_UP, hit, a.x, a.y, bm);
          break;
        }
        case TouchActionKind::CancelPress:
          end_press(f, a.x, a.y);
          break;
        case TouchActionKind::ScrollBegin:
          begin_pan(f, a.x, a.y);
          break;
        case TouchActionKind::ScrollDelta:
          if (f->pan_kind != PAN_NONE) feed_pan(f, a.dx, a.dy, false, true, false, false, false);
          break;
        case TouchActionKind::ScrollEnd:
          end_pan(f, a.vx, a.vy, a.cancelled);
          break;
      }
    }
  }

  // Ends whatever input is in flight without a click (pause, Home, a
  // rotation's cancelled touch is ACTION_CANCEL already): the classifier
  // forgets the gesture, a press ends with its UP (end_press), a pan stops
  // dead, the hover goes, the mouse buttons count as released. Modifier
  // state is not kept anywhere: every event carries its own meta state.
  // The KEYUPs this frame still owes (the frame is about to be blocked by a
  // modal dialog or a message box, or the Activity pauses): delivered now, to
  // the focused widget, so a KEYDOWN that opened a message box from its
  // handler still gets its KEYUP before the box blocks. The real release that
  // follows finds the key no longer held and is dropped. Client code.
  void release_held_keys(AndroidFrame* f)
  {
    const int id = f->id;
    while ((f = find_frame(id)) && f->session && !f->keys_held.empty()) {
      const uint32_t key = f->keys_held.back();
      f->keys_held.pop_back();
      Session* s = f->session;
      const uint32_t fw = s->_focused_widget;
      if (fw == 0 || !s->_widgets.exists(fw) || !s->_widgets[fw].emit_events) continue;
      neui_event_t ev = {};
      ev.type     = NEUI_EVENT_KEYUP;
      ev.data.key = { { s->_widgets[fw].widget_id }, key, 0 };
      s->dispatch_event(&ev);
    }
  }

  void reset_input(AndroidFrame* f)
  {
    ime_before_input(f);   // a composition is committed (no client code)
    const int id = f->id;
    const bool pressed = f->session && f->session->_pressed_widget != 0;
    f->gesture.reset();
    f->touch_overlay = false;
    f->touch_combo   = false;
    f->mouse_buttons = 0;
    f->swallow_release = false;
    if (f->panning) end_pan(f, 0.0, 0.0, /*cancelled*/true);   // the finger's pan, dead
    else            stop_fling(f);                               // or its glide
    if (!(f = find_frame(id))) return;
    if (!f->session) return;
    if (pressed) {
      end_press(f, -1.0f, -1.0f);
      if (!(f = find_frame(id))) return;
    }
    f->session->set_hovered(0);
    if ((f = find_frame(id))) release_held_keys(f);
  }

  void handle_touch(AndroidFrame* f, const Record& r)
  {
    using namespace neui_detail;
    Session* s = f->session;
    TouchSample smp;
    switch (r.i[0]) {
      case AMOTION_EVENT_ACTION_DOWN:
      case AMOTION_EVENT_ACTION_POINTER_DOWN: smp.phase = TouchPhase::Down;   break;
      case AMOTION_EVENT_ACTION_UP:
      case AMOTION_EVENT_ACTION_POINTER_UP:   smp.phase = TouchPhase::Up;     break;
      case AMOTION_EVENT_ACTION_MOVE:         smp.phase = TouchPhase::Move;   break;
      case AMOTION_EVENT_ACTION_CANCEL:       smp.phase = TouchPhase::Cancel; break;
      default: return;
    }
    const float d = f->density > 0.0f ? f->density : 1.0f;
    smp.pointer_id = r.i[1];
    smp.x          = r.a / d;
    smp.y          = r.b / d;
    smp.time_ms    = r.t > 0 ? static_cast<uint64_t>(r.t) : 0u;
    smp.tool       = (r.i[2] == AMOTION_EVENT_TOOL_TYPE_STYLUS ||
                      r.i[2] == AMOTION_EVENT_TOOL_TYPE_ERASER) ? TouchTool::Stylus : TouchTool::Finger;
    smp.new_stream = r.i[5] != 0;
    f->touch_meta  = static_cast<uint32_t>(r.i[4]);

    if (smp.new_stream && smp.phase == TouchPhase::Down) {
      // A new touch stops a glide (as a native scroll view does) and decides
      // whether this stream belongs to an overlay. Pre-checks in the desktop
      // order: popup menu, toast, menubar; an open combo list takes the
      // stream for itself.
      const int id = f->id;
      ime_before_input(f);   // a running composition is committed first
      stop_fling(f);
      if (!(f = find_frame(id))) return;
      f->touch_overlay = false;
      f->touch_combo   = false;
      // A stream whose UP was lost is still tracked by the classifier: an
      // overlay taking this DOWN must not leave it pressed (the classifier
      // ends it itself when it gets the DOWN, rule 1).
      auto end_stale = [&]() {
        if (!f->gesture.active()) return true;
        const auto stale = f->gesture.feed(TouchSample{ TouchPhase::Cancel, smp.pointer_id, smp.x,
                                                        smp.y, smp.time_ms, smp.tool, false });
        perform_touch(f, stale);
        return (f = find_frame(id)) != nullptr;
      };
      // The tree popup (popup_menu, popup_tree_menu): a touch picks the row
      // it goes down on, opens a submenu, or - outside every column -
      // dismisses the menu; the rest of the stream is the popup's. A popup
      // on another frame is dismissed and the touch goes on here (tp_claim).
      // A touch has no release path that would drain the popup's swallowed-
      // release flag, so it is taken at once.
      if (s->_tree_popup_active) {
        if (!end_stale()) return;
        s->tree_popup_discard_pending_release();
        const bool took = s->handle_tree_popup_click(f->widget_index, smp.x, smp.y);
        s->tree_popup_take_release();
        if (!(f = find_frame(id))) return;
        if (took) { f->touch_overlay = true; return; }
      }
      if (s->_popup_active) {
        if (!end_stale()) return;
        s->handle_popup_click(smp.x, smp.y);
        if ((f = find_frame(id))) f->touch_overlay = true;
        return;
      }
      if (s->handle_toast_click(f->widget_index, smp.x, smp.y) ||
          s->handle_menubar_click(f->widget_index, smp.x, smp.y)) {
        if ((f = find_frame(id)) && end_stale()) f->touch_overlay = true;
        return;
      }
      if (!(f = find_frame(id))) return;
      if (s->_open_combo != 0) f->touch_combo = true;
    } else if (f->touch_overlay) {
      return;   // the rest of a stream an overlay took
    }

    TouchTargetTraits traits;
    if (f->gesture.wants_traits(smp)) {
      if (f->touch_combo) {
        traits.immediate_down = false;
        traits.can_pan        = true;
        traits.target         = 0xFFFFFFFEu;   // the list: one target for the whole overlay
      } else {
        const uint32_t hit = s->widget_at(smp.x, smp.y, f->widget_index);
        auto* hw = hit ? s->get_widget(hit) : nullptr;
        traits.immediate_down = hw && touch_immediate_down_type(hw->type);
        traits.can_pan        = !traits.immediate_down && could_pan(s, hit);
        traits.target         = hw ? hw->widget_id : 0u;
      }
    }
    const auto acts = f->gesture.feed(smp, traits);
    if (acts.count) perform_touch(f, acts);
  }

  // ---- Mouse (mirrors platform_web.cpp pointer_*, which mirrors Linux) ------------

  void mouse_move(AndroidFrame* f, float lx, float ly, uint32_t bm)
  {
    Session* s = f->session;
    if (s->_pressed_widget != 0 && (f->mouse_buttons & neui_detail::android_input::kButtonPrimary))
      bm |= NEUI_MK_LBUTTON;
    if (s->_tree_popup_active && s->handle_tree_popup_hover(f->widget_index, lx, ly)) return;
    if (s->_popup_active) { s->handle_popup_hover(lx, ly); return; }
    if (s->_menu_open) {
      if (s->handle_menubar_hover(f->widget_index, lx, ly)) return;
    } else if (s->handle_menubar_band_hover(f->widget_index, lx, ly)) {
      return;   // hovering the closed band: highlight only
    }
    if (s->handle_combo_scroll_drag(ly)) return;
    if (s->handle_combo_hover(lx, ly)) return;
    const uint32_t hit = s->widget_at(lx, ly, f->widget_index);
    s->set_hovered(hit);
    uint32_t target = hit;
    if (s->_pressed_widget != 0 && (bm & NEUI_MK_LBUTTON))
      target = s->_pressed_widget;   // drags go to the pressed widget
    send_mouse(s, NEUI_EVENT_MOUSE_MOVE, target, lx, ly, bm);
  }

  void mouse_leave(AndroidFrame* f)
  {
    Session* s = f->session;
    if (s->_pressed_widget != 0) return;   // a drag continues outside
    if (s->_menu_band_hover != 0) { s->_menu_band_hover = 0; f->needs_paint = true; }
    s->set_hovered(0);   // MOUSE_LEAVE: client code, last
  }

  // button: 0 primary, 1 secondary, 2 tertiary.
  void mouse_down(AndroidFrame* f, int button, float lx, float ly, uint32_t bm, uint64_t t_ms)
  {
    Session* s = f->session;
    ime_before_input(f);   // a running composition is committed first
    if (button == 0) {
      f->swallow_release = false;
      s->tree_popup_discard_pending_release();
      // An open tree popup first (as on Linux): a pick, a submenu, or a
      // dismissal; its release is swallowed (tree_popup_take_release).
      if (s->_tree_popup_active && s->handle_tree_popup_click(f->widget_index, lx, ly)) return;
      if (s->_popup_active) { s->handle_popup_click(lx, ly); return; }
      if (s->handle_toast_click(f->widget_index, lx, ly)) return;
      if (s->handle_combo_click(lx, ly)) return;
      const int id = f->id;
      // A menu pick dispatches its command synchronously (File > Exit may
      // close this very frame): look the frame up again.
      if (s->handle_menubar_click(f->widget_index, lx, ly)) {
        if ((f = find_frame(id))) f->swallow_release = true;
        return;
      }
      const double t = static_cast<double>(t_ms);
      const bool dbl = (t - f->last_click_ms <= 400.0) &&
                       std::fabs(lx - f->last_click_x) <= 4.0f &&
                       std::fabs(ly - f->last_click_y) <= 4.0f;
      f->last_click_ms = t;
      f->last_click_x  = lx;
      f->last_click_y  = ly;
      const uint32_t hit = s->widget_at(lx, ly, f->widget_index);
      f->ime_press = widget_id_of(s, hit);   // a text widget brings up the keyboard
      if (dbl) {
        f->last_click_ms = -1.0e9;   // a 3rd press starts a fresh single click
        send_mouse(s, NEUI_EVENT_MOUSE_BUTTON_DBLCLICK, hit, lx, ly, bm | NEUI_MK_LBUTTON);
        return;
      }
      s->set_focus(hit);
      s->set_pressed(hit);
      send_mouse(s, NEUI_EVENT_MOUSE_BUTTON_DOWN, hit, lx, ly, bm | NEUI_MK_LBUTTON);
      return;
    }
    if (button == 1) {
      // A right press on an open tree popup goes to the menu rather than
      // stacking a second one (Linux).
      s->tree_popup_discard_pending_release();
      if (s->_tree_popup_active && s->handle_tree_popup_click(f->widget_index, lx, ly)) return;
      if (s->_popup_active) { s->handle_popup_click(lx, ly); return; }
      if (s->_menu_open) { s->close_menubar_menu(); return; }
      const uint32_t hit = s->widget_at(lx, ly, f->widget_index);
      send_mouse(s, NEUI_EVENT_MOUSE_RBUTTON_DOWN, hit, lx, ly, bm | NEUI_MK_RBUTTON);
    }
    // Tertiary: no PRIMARY selection to paste on Android.
  }

  // `bm` is the state AFTER the release, as on every platform.
  void mouse_up(AndroidFrame* f, int button, float lx, float ly, uint32_t bm)
  {
    Session* s = f->session;
    if (button == 0) {
      if (s->tree_popup_take_release()) return;
      if (s->popup_take_release()) return;
      if (f->swallow_release) { f->swallow_release = false; return; }
      if (s->_combo_sb_dragging) { s->_combo_sb_dragging = false; return; }
      const uint32_t hit     = s->widget_at(lx, ly, f->widget_index);
      const uint32_t pressed = s->_pressed_widget;
      s->set_pressed(0);
      if (hit == 0) return;
      auto* hw = s->get_widget(hit);
      if (!hw) return;
      neui_event_t ev = {};
      ev.data.mouse.widget    = { hw->widget_id };
      ev.data.mouse.x         = static_cast<int>(lx);
      ev.data.mouse.y         = static_cast<int>(ly);
      ev.data.mouse.buttonmap = bm;
      ev.type = NEUI_EVENT_MOUSE_BUTTON_UP;
      s->dispatch_mouse_event(hit, &ev);
      if (hit == pressed) {   // CLICK only when up lands on the pressed widget
        ev.type = NEUI_EVENT_MOUSE_BUTTON_CLICK;
        s->dispatch_mouse_event(hit, &ev);
      }
      return;
    }
    if (button == 1) {
      if (s->tree_popup_take_release()) return;
      if (s->popup_take_release()) return;
      const uint32_t hit = s->widget_at(lx, ly, f->widget_index);
      send_mouse(s, NEUI_EVENT_MOUSE_RBUTTON_UP, hit, lx, ly, bm);
    }
  }

  // A mouse record: the button state's transitions become presses /
  // releases, everything else a move. A press of the first button arrives
  // as ACTION_DOWN, further ones as ACTION_BUTTON_PRESS; comparing states
  // reads both the same way (and a DOWN injected with no button state is the
  // primary button, as `adb shell input mouse tap` sends it on some releases).
  void handle_mouse(AndroidFrame* f, const Record& r)
  {
    using namespace neui_detail;
    const int id = f->id;
    const float d = f->density > 0.0f ? f->density : 1.0f;
    const float lx = r.a / d, ly = r.b / d;
    const uint32_t meta = static_cast<uint32_t>(r.i[4]);
    const auto mb = android_mouse_buttons(r.i[0], static_cast<uint32_t>(r.i[3]));
    const uint32_t now_b = mb.buttons;
    const uint32_t was = f->mouse_buttons;
    if (mb.cancel) {
      // Cancelled: the press ends with its UP and no CLICK (end_press), a
      // right press simply ends, a swallowed release is forgotten.
      f->mouse_buttons   = 0;
      f->swallow_release = false;
      if ((was & android_input::kButtonPrimary) && f->session->_pressed_widget != 0)
        end_press(f, lx, ly, android_buttonmap(0, meta, false));
      return;
    }
    // Moves first, so a press lands where the pointer now is.
    if (r.i[0] == AMOTION_EVENT_ACTION_MOVE) {
      f->mouse_buttons = now_b;
      mouse_move(f, lx, ly, android_buttonmap(now_b, meta, false));
      return;
    }
    static const uint32_t order[3] = { android_input::kButtonPrimary, android_input::kButtonSecondary,
                                       android_input::kButtonTertiary };
    for (int b = 0; b < 3; ++b) {
      if (!(f = find_frame(id))) return;
      const uint32_t bit = order[b];
      if ((now_b & bit) && !(was & bit)) {
        f->mouse_buttons |= bit;
        mouse_down(f, b, lx, ly, android_buttonmap(f->mouse_buttons, meta, false),
                   r.t > 0 ? static_cast<uint64_t>(r.t) : now_ms());
      } else if (!(now_b & bit) && (was & bit)) {
        f->mouse_buttons &= ~bit;
        mouse_up(f, b, lx, ly, android_buttonmap(f->mouse_buttons, meta, false));
      }
    }
  }

  void handle_hover(AndroidFrame* f, const Record& r)
  {
    const float d = f->density > 0.0f ? f->density : 1.0f;
    if (r.i[0] == AMOTION_EVENT_ACTION_HOVER_EXIT) {
      // Also what Android sends when a button goes down (the hover ends, a
      // press begins): the press re-hovers through its own moves.
      mouse_leave(f);
      return;
    }
    f->mouse_buttons = 0;   // hovering: nothing is held
    mouse_move(f, r.a / d, r.b / d,
               neui_detail::android_buttonmap(0, static_cast<uint32_t>(r.i[4]), false));
  }

  // ---- Wheel (mirrors platform_linux.cpp feed_scroll) ---------------------------

  int take_lines(double& accum, double notches)
  {
    accum += notches;
    const int lines = static_cast<int>(accum);   // toward zero
    accum -= lines;
    return lines;
  }

  void section_kinetic_wheel(AndroidFrame* f, uint32_t sec_idx, double dv, double dh)
  {
    using namespace neui_detail;
    auto* sw = f->session->get_widget(sec_idx);
    SectionScrollState* st = sw ? sw->scroll_state_ptr() : nullptr;
    const SectionLayout* L = sw ? sw->section_layout_ptr() : nullptr;
    if (!st || !L) return;
    const bool has_v = section_axis_has_v(st->axis);
    const bool has_h = section_axis_has_h(st->axis);
    // A horizontal-only section takes a pure vertical wheel.
    if (!has_v && has_h && dh == 0.0 && dv != 0.0) { dh = dv; dv = 0.0; }
    const int mode = section_read_kinetics_mode(sw->attrs.get());
    const bool smooth = scroll_kinetics_smooth_enabled(mode, /*platform_default_smooth=*/true);
    bool changed = false, start_bounce = false;
    if (smooth) {
      ScrollWheelAction av{}, ah{};
      if (has_v && dv != 0.0) {
        ScrollWheelInput in; in.precise = true; in.delta_px = dv;
        av = section_scroll_wheel_kinetic(*st, *L, in, false);
      }
      if (has_h && dh != 0.0) {
        ScrollWheelInput in; in.precise = true; in.delta_px = dh;
        ah = section_scroll_wheel_kinetic(*st, *L, in, true);
      }
      changed      = av.changed      || ah.changed;
      start_bounce = av.start_bounce || ah.start_bounce;
    } else {
      if (has_v && dv != 0.0 && section_scroll_step_px(*st, *L, dv, false)) changed = true;
      if (has_h && dh != 0.0 && section_scroll_step_px(*st, *L, dh, true))  changed = true;
    }
    if (start_bounce) { f->bouncing_section_index = sec_idx; arm_heartbeat(); }
    // SCROLL_CHANGED reaches client code: nothing of `f` after it.
    if (changed) { f->session->invalidate_widget_rect(sec_idx); sw->notify_scroll_changed(); }
  }

  // dv / dh: notches (+dv = up, +dh = left), from android_wheel_notches.
  // is_flipped stays 0: Android applies a reverse-scrolling preference (where
  // a device offers one) before the event reaches the app and does not say
  // so, like win32 and libinput (see events.h).
  void feed_wheel(AndroidFrame* f, float lx, float ly, double dv, double dh, uint32_t mk)
  {
    using namespace neui_detail;
    Session* s = f->session;
    const int id = f->id;
    if (s->_tree_popup_active) return;
    if (s->popup_gate_wheel(f->widget_index)) return;
    const int vline = take_lines(f->scroll_v_accum, dv);
    const int hline = take_lines(f->scroll_h_accum, dh);
    if (s->_open_combo && vline != 0 && s->handle_combo_wheel(lx, ly, vline)) return;

    const uint32_t hit = s->widget_at(lx, ly, f->widget_index);
    if (hit == 0) return;
    auto* hw = s->get_widget(hit);
    if (!hw) return;

    if (GridModel* model = hw->grid_model_ptr()) {
      auto cfg = grid_read_config(hw->attrs.get());
      if (grid_smooth_enabled(cfg, /*platform_default_smooth=*/true)) {
        GridViewport vp = grid_compute_viewport(*model, hw->width, hw->height,
                                                 cfg.row_h, cfg.header_h);
        GridWheelInput in;
        in.precise  = true;
        in.delta_px = dv * static_cast<double>(ANDROID_WHEEL_LINES) * cfg.row_h;
        GridWheelAction act = grid_scroll_wheel(*model, vp, cfg.row_h, in);
        if (act.changed) s->invalidate_widget_rect(hit);
        if (act.start_bounce) { f->bouncing_grid_index = hit; arm_heartbeat(); }
        return;
      }
    }

    neui_event_t ev = {};
    ev.type                 = NEUI_EVENT_MOUSE_WHEEL;
    ev.data.wheel.x         = static_cast<int>(lx);
    ev.data.wheel.y         = static_cast<int>(ly);
    ev.data.wheel.buttonmap = mk;
    const uint32_t sec_idx = find_scrolling_section(s, hit);
    if (sec_idx != 0) {
      if (hit != sec_idx) {
        if (vline != 0) {
          ev.data.wheel.delta = vline; ev.data.wheel.is_horizontal = 0;
          if (s->dispatch_wheel_event(hit, &ev, sec_idx)) return;
        }
        if (hline != 0) {
          ev.data.wheel.delta = hline; ev.data.wheel.is_horizontal = 1;
          if (s->dispatch_wheel_event(hit, &ev, sec_idx)) return;
        }
      }
      const double line_px = static_cast<double>(ANDROID_WHEEL_LINES) * SECTION_WHEEL_LINE_PX;
      // The bubble above ran client code: the frame may be gone.
      if (!(f = find_frame(id))) return;
      section_kinetic_wheel(f, sec_idx, dv * line_px, dh * line_px);
      return;
    }
    if (vline != 0) {
      ev.data.wheel.delta = vline; ev.data.wheel.is_horizontal = 0;
      s->dispatch_wheel_event(hit, &ev);
    }
    if (hline != 0 && s->get_widget(hit)) {
      ev.data.wheel.delta = hline; ev.data.wheel.is_horizontal = 1;
      s->dispatch_wheel_event(hit, &ev);
    }
  }

  void handle_scroll(AndroidFrame* f, const Record& r)
  {
    const uint32_t meta = static_cast<uint32_t>(r.i[4]);
    const auto w = neui_detail::android_wheel_notches(r.c, r.d, meta);
    if (w.dv == 0.0 && w.dh == 0.0) return;
    const float d = f->density > 0.0f ? f->density : 1.0f;
    feed_wheel(f, r.a / d, r.b / d, w.dv, w.dh,
               neui_detail::android_buttonmap(static_cast<uint32_t>(r.i[3]), meta, false));
  }

  // ---- Keyboard (mirrors platform_linux.cpp dispatch_key_press / _release) --------

  void send_char(Session* s, uint32_t cp, uint32_t mods)
  {
    const uint32_t fw = s->_focused_widget;
    if (fw == 0 || !s->_widgets.exists(fw)) return;
    auto& wd = s->_widgets[fw];
    bool consumed = false;
    if (wd.emit_events) {
      neui_event_t ev = {};
      ev.type     = NEUI_EVENT_KEYCHAR;
      ev.data.key = { { wd.widget_id }, cp, mods };
      consumed = s->dispatch_event(&ev);
    }
    if (!consumed) s->handle_input_key(NEUI_EVENT_KEYCHAR, cp, mods);
  }

  void handle_key(AndroidFrame* f, const Record& r)
  {
    // Only the Session and the frame's index from here: the gates below run
    // client code, which may close the frame.
    Session* s = f->session;
    const uint32_t frame_index = f->widget_index;
    const bool down = r.i[0] == AKEY_EVENT_ACTION_DOWN;
    const auto plan = neui_detail::android_key_plan(down, static_cast<uint32_t>(r.i[4]), r.i[1],
                                                    r.i[2], static_cast<uint32_t>(r.i[3]));
    if (plan.drop) return;
    // A hardware key reached neui (the IME let it through): a running
    // composition is committed first. Not for a modifier on its own.
    if (down && !plan.modifier) ime_before_input(f);
    const uint32_t key = plan.key, mods = plan.mods;
    // One KEYUP per KEYDOWN: a press is remembered; a release of a key not
    // held (released already, synthesised before a modal blocked the frame)
    // is dropped.
    auto& held = f->keys_held;
    if (down && key != 0 && std::find(held.begin(), held.end(), key) == held.end()) held.push_back(key);
    if (!down) {
      if (key == 0) return;
      auto it = std::find(held.begin(), held.end(), key);
      if (it == held.end()) return;
      held.erase(it);
      // The release peer of the KEYDOWN gate.
      if (s->popup_gate_key(NEUI_EVENT_KEYUP, key, mods)) return;
      const uint32_t fw = s->_focused_widget;
      if (fw == 0 || !s->_widgets.exists(fw)) return;
      auto& wd = s->_widgets[fw];
      if (!wd.emit_events) return;
      neui_event_t ev = {};
      ev.type     = NEUI_EVENT_KEYUP;
      ev.data.key = { { wd.widget_id }, key, mods };
      s->dispatch_event(&ev);
      return;
    }
    if (key != 0) {
      if (s->handle_tree_popup_key(key)) return;
      if (s->popup_gate_key(NEUI_EVENT_KEYDOWN, key, mods)) return;
      if (s->_popup_active && s->handle_popup_key(key)) return;
      // Tab cycles logical focus.
      if (key == NEUI_KEY_TAB) {
        s->focus_next(!(mods & NEUI_KMOD_SHIFT), frame_index);
        return;
      }
      // An open in-frame menubar captures the keyboard.
      if (s->_menu_open) { s->handle_menubar_key(key, mods); return; }
      // Menubar accelerators.
      if (s->try_menubar_accel(key, mods, frame_index)) return;
      // KEYDOWN: client first (focused widget), then the widget's on_keydown.
      const uint32_t fw = s->_focused_widget;
      if (fw != 0 && s->_widgets.exists(fw)) {
        auto& wd = s->_widgets[fw];
        bool consumed = false;
        if (wd.emit_events) {
          neui_event_t ev = {};
          ev.type     = NEUI_EVENT_KEYDOWN;
          ev.data.key = { { wd.widget_id }, key, mods };
          consumed = s->dispatch_event(&ev);
        }
        if (!consumed) s->handle_input_key(NEUI_EVENT_KEYDOWN, key, mods);
      }
    }
    if (plan.ch == 0) return;
    // A client handler that opened a popup on this very keystroke: its
    // character must not land in the owner behind it (as on Linux).
    if (s->popup_diverts_keys()) return;
    send_char(s, plan.ch, mods);
  }


  // ---- Text input (Stage 5; see the top of the file) -------------------------------

  using neui_detail::ImeChange;
  using neui_detail::ImeFieldKind;
  using neui_detail::ImeStepKind;
  using neui_detail::ImeView;
  using neui_detail::ImeWidgetState;

  // KEYDOWN + KEYUP of an editing key to the focused widget, as a hardware
  // key reaches it (client first, then the widget), without the gates a real
  // key passes (popup menus, Tab, accelerators): the IME's Enter, Backspace
  // and Delete. Client code: callers re-resolve what they hold.
  void send_key(Session* s, uint32_t key, uint32_t mods)
  {
    uint32_t fw = s->_focused_widget;
    if (fw == 0 || !s->_widgets.exists(fw)) return;
    bool consumed = false;
    if (s->_widgets[fw].emit_events) {
      neui_event_t ev = {};
      ev.type     = NEUI_EVENT_KEYDOWN;
      ev.data.key = { { s->_widgets[fw].widget_id }, key, mods };
      consumed = s->dispatch_event(&ev);
    }
    if (!consumed) s->handle_input_key(NEUI_EVENT_KEYDOWN, key, mods);
    fw = s->_focused_widget;
    if (fw == 0 || !s->_widgets.exists(fw) || !s->_widgets[fw].emit_events) return;
    neui_event_t up = {};
    up.type     = NEUI_EVENT_KEYUP;
    up.data.key = { { s->_widgets[fw].widget_id }, key, mods };
    s->dispatch_event(&up);
  }

  // A frame's focused text widget, as the IME sees it.
  struct TextTarget
  {
    uint32_t     idx = 0, id = 0;
    ImeFieldKind kind = ImeFieldKind::None;
    bool overlay = false, readonly = false, password = false;
  };

  // Pointers into a text widget's editing state: INPUTBOX, MULTILINE, or a
  // GRID's open cell editor (which has no composition: those stay null).
  struct TextRefs
  {
    std::string*              text       = nullptr;
    int*                      cursor     = nullptr;
    int*                      anchor     = nullptr;
    neui_detail::EditHistory* history    = nullptr;
    bool*                     composing  = nullptr;
    std::string*              comp_text  = nullptr;
    int*                      comp_caret = nullptr;
    neui_detail::EditState*   pre        = nullptr;
    MultilineWidget*          ml         = nullptr;
  };

  bool text_refs(WidgetData& wd, TextRefs& r)
  {
    r = TextRefs{};
    if (auto* ib = dynamic_cast<InputBoxWidget*>(&wd)) {
      r.text = &ib->text; r.cursor = &ib->cursor_pos; r.anchor = &ib->sel_anchor;
      r.history = &ib->history; r.composing = &ib->composing; r.comp_text = &ib->composition_text;
      r.comp_caret = &ib->composition_caret; r.pre = &ib->composition_pre_state;
      return true;
    }
    if (auto* ml = dynamic_cast<MultilineWidget*>(&wd)) {
      r.text = &ml->text; r.cursor = &ml->cursor_pos; r.anchor = &ml->sel_anchor;
      r.history = &ml->history; r.composing = &ml->composing; r.comp_text = &ml->composition_text;
      r.comp_caret = &ml->composition_caret; r.pre = &ml->composition_pre_state; r.ml = ml;
      return true;
    }
    if (auto* g = dynamic_cast<GridWidget*>(&wd)) {
      if (!g->model.edit.active) return false;
      auto& te = g->model.edit.te;
      r.text = &te.text; r.cursor = &te.cursor; r.anchor = &te.sel_anchor;
      r.history = &g->model.edit.history;
      return true;
    }
    return false;
  }

  ImeWidgetState read_state(const TextRefs& r)
  {
    ImeWidgetState w;
    w.text   = *r.text;
    w.cursor = *r.cursor;
    w.anchor = *r.anchor;
    if (r.composing && *r.composing) {
      w.composing  = true;
      w.comp_text  = *r.comp_text;
      w.comp_caret = *r.comp_caret;
    }
    return w;
  }

  bool find_text_target(AndroidFrame* f, TextTarget& t)
  {
    t = TextTarget{};
    Session* s = f->session;
    if (!s) return false;
    const uint32_t fw = s->_focused_widget;
    if (fw == 0 || !s->_widgets.exists(fw)) return false;
    if (s->find_parent_native_handle(fw) != static_cast<void*>(f)) return false;
    auto& wd = s->_widgets[fw];
    TextRefs r;
    if (!text_refs(wd, r)) return false;
    t.idx      = fw;
    t.id       = wd.widget_id;
    t.kind     = r.ml ? ImeFieldKind::MultiLine : r.composing ? ImeFieldKind::SingleLine
                                                              : ImeFieldKind::GridCell;
    t.readonly = wd.attrs && wd.attrs->get_int(NEUI_ATTR_READONLY, 0) != 0;
    t.password = wd.attrs && wd.attrs->get_int(NEUI_ATTR_PASSWORD, 0) != 0;
    t.overlay  = r.composing != nullptr && !t.readonly;
    return true;
  }


  // The widget `widget_id` commits its running composition (the overlay
  // becomes text, one undo entry). No client code runs (on_composition only
  // repaints). True when there was one.
  bool ime_commit_on(Session* s, uint32_t widget_id)
  {
    const uint32_t idx = widget_id & 0xffffu;
    if (!s || !s->_widgets.exists(idx) || s->_widgets[idx].widget_id != widget_id) return false;
    auto& wd = s->_widgets[idx];
    TextRefs r;
    if (!text_refs(wd, r) || !r.composing || !*r.composing) return false;
    const std::string comp = *r.comp_text;
    if (g_ime_log)
      __android_log_print(ANDROID_LOG_INFO, k_tag, "ime: widget %08x commits its composition (%zu bytes)",
                          widget_id, comp.size());
    if (!comp.empty())
      wd.on_composition(WidgetData::COMP_RESULT, comp.c_str(), static_cast<int>(comp.size()), 0, nullptr);
    wd.on_composition(WidgetData::COMP_END, nullptr, 0, 0, nullptr);
    return true;
  }

  // Before neui input reaches a frame whose text widget is composing (a new
  // touch, a click, a hardware key, the window losing the focus, the frame
  // being disabled under a modal dialog): the composition is committed, as a
  // native text field finishes it when the user taps elsewhere, and the IME
  // is restarted so it forgets it too.
  void ime_before_input(AndroidFrame* f)
  {
    if (f->ime_widget != 0 && ime_commit_on(f->session, f->ime_widget)) f->ime_restart = true;
  }

  void ime_publish(AndroidFrame* f, ImeChange change)
  {
    JNIEnv* e = env();
    if (!e || !g_ime) return;
    std::vector<uint16_t> u16;
    int offs[4] = { f->ime_view.sel_anchor, f->ime_view.sel_cursor, f->ime_view.comp_start,
                    f->ime_view.comp_end };
    neui_detail::ime_utf8_to_utf16(f->ime_view.text, u16, offs, 4);
    if (g_ime_log)
      __android_log_print(ANDROID_LOG_INFO, k_tag,
                          "ime: publish frame %d widget %08x epoch %u change %d sel %d,%d comp %d,%d",
                          f->id, f->ime_widget, f->ime_epoch, static_cast<int>(change), offs[0], offs[1],
                          offs[2], offs[3]);
    static const jchar k_empty = 0;
    jstring js = e->NewString(u16.empty() ? &k_empty : reinterpret_cast<const jchar*>(u16.data()),
                              static_cast<jsize>(u16.size()));
    if (jni_failed(e) || !js) return;
    e->CallStaticVoidMethod(g_ime, m_ime_publish, static_cast<jint>(f->id),
                            static_cast<jint>(f->ime_widget), static_cast<jint>(f->ime_epoch),
                            static_cast<jint>(change), js, offs[0], offs[1], offs[2], offs[3],
                            static_cast<jint>(f->ime_type), static_cast<jint>(f->ime_options));
    jni_failed(e);
    e->DeleteLocalRef(js);
  }

  void ime_keyboard(AndroidFrame* f, bool show)
  {
    f->ime_kb_up = show;
    JNIEnv* e = env();
    if (!e || !g_ime) return;
    e->CallStaticVoidMethod(g_ime, m_ime_keyboard, static_cast<jint>(f->id), show ? JNI_TRUE : JNI_FALSE);
    jni_failed(e);
  }

  // Whether a text widget's editing state is still `seen` (no copy made).
  bool state_matches(const TextRefs& r, const ImeWidgetState& seen)
  {
    const bool composing = r.composing && *r.composing;
    if (*r.cursor != seen.cursor || *r.anchor != seen.anchor || composing != seen.composing) return false;
    if (composing && (*r.comp_caret != seen.comp_caret || *r.comp_text != seen.comp_text)) return false;
    return *r.text == seen.text;
  }

  // A frame's text target against what the IME was told: a new epoch and a
  // publish on any change; the soft keyboard up after a press on the target,
  // down when the focus leaves text; the caret for the view's pan. No client
  // code runs here (a composition is ended through on_composition only).
  // Cheap when nothing changed (after every record, timer turn and paint):
  // the widget's state is compared in place with the one last seen, the view
  // is built and the caret measured only on a change (the caret also after a
  // paint, which may have moved the widget).
  void ime_sync_frame(AndroidFrame* f)
  {
    Session* s = f->session;
    if (!s) return;
    TextTarget t;
    const bool has = find_text_target(f, t);
    const uint32_t new_id = has ? t.id : 0u;
    TextRefs r;
    const bool refs = has && text_refs(s->_widgets[t.idx], r);
    neui_detail::ImeEditorInfo info;
    if (has) info = neui_detail::ime_editor_info(t.kind, t.readonly, t.password);
    const bool unchanged = new_id == f->ime_widget && !f->ime_restart &&
                           (!has || (refs && f->ime_seen_valid && state_matches(r, f->ime_seen) &&
                                     info.input_type == f->ime_type && info.ime_options == f->ime_options));
    if (!unchanged) {
      // A composition left on the widget the focus left is committed there.
      if (f->ime_widget != 0 && f->ime_widget != new_id) ime_commit_on(s, f->ime_widget);
      ImeView cur;
      if (refs) cur = neui_detail::ime_view_of(read_state(r));
      ImeChange change = neui_detail::ime_classify(f->ime_widget, f->ime_view, new_id, cur);
      if (refs && change != ImeChange::Target && r.composing && *r.composing &&
          (change == ImeChange::Text || change == ImeChange::Selection)) {
        // Changed from the neui side under a running composition (set_text,
        // a programmatic caret move): the text it was composed against is
        // gone (cancelled) or it is simply finished (committed).
        if (change == ImeChange::Text) s->_widgets[t.idx].on_composition(WidgetData::COMP_END, nullptr, 0, 0, nullptr);
        else                           ime_commit_on(s, t.id);
        text_refs(s->_widgets[t.idx], r);
        cur = neui_detail::ime_view_of(read_state(r));
        change = ImeChange::Text;
      }
      if (change == ImeChange::None && has &&
          (info.input_type != f->ime_type || info.ime_options != f->ime_options))
        change = ImeChange::Target;   // read-only / password toggled: a new EditorInfo
      if (f->ime_restart) {
        f->ime_restart = false;
        if (change == ImeChange::None || change == ImeChange::Selection) change = ImeChange::Text;
      }
      if (change != ImeChange::None) {
        f->ime_widget  = new_id;
        f->ime_view    = cur;
        f->ime_overlay = has && t.overlay;
        f->ime_type    = info.input_type;
        f->ime_options = info.ime_options;
        f->ime_epoch   = ++g_ime_epochs;
        ime_publish(f, change);
      }
      f->ime_seen_valid = refs;
      if (refs) f->ime_seen = read_state(r);
      f->ime_caret_dirty = true;
    }
    // The soft keyboard: up when a touch or click landed on the target, down
    // when the focus left text (or a field that takes no typing).
    if (has && info.show_soft && f->ime_press == new_id && new_id != 0) ime_keyboard(f, true);
    else if (f->ime_kb_up && (!has || !info.show_soft)) ime_keyboard(f, false);
    f->ime_press = 0;
    if (!f->ime_caret_dirty) return;
    f->ime_caret_dirty = false;
    // The caret, in px of the frame's view. A widget with no caret to report
    // (the GRID's cell editor, a MULTILINE whose caret line is scrolled out)
    // gives its top line, so the pan brings that up, not its whole height.
    int caret[3] = { -1, -1, -1 };
    if (has) {
      auto& tw = s->_widgets[t.idx];
      auto* backend = platform_get_backend();
      auto* frame_wd = s->get_widget(f->widget_index);
      const float top_line = static_cast<float>(tw.height < 24 ? tw.height : 24);
      float lx = 0.0f, ly = 0.0f, lh = top_line;
      if (!(backend && frame_wd && frame_wd->render_ctx &&
            tw.caret_rect_local(backend, frame_wd->render_ctx, &lx, &ly, &lh))) {
        lx = 0.0f; ly = 0.0f; lh = top_line;
      }
      const double d = f->density > 0.0f ? f->density : 1.0;
      caret[0] = static_cast<int>(std::lround((tw.abs_x + lx) * d));
      caret[1] = static_cast<int>(std::lround((tw.abs_y + ly) * d));
      caret[2] = static_cast<int>(std::lround(lh * d));
    }
    if (caret[0] != f->ime_caret[0] || caret[1] != f->ime_caret[1] || caret[2] != f->ime_caret[2]) {
      for (int k = 0; k < 3; ++k) f->ime_caret[k] = caret[k];
      if (JNIEnv* e = env()) {
        if (g_ime) {
          e->CallStaticVoidMethod(g_ime, m_ime_caret, static_cast<jint>(f->id), caret[0], caret[1], caret[2]);
          jni_failed(e);
        }
      }
    }
  }

  void ime_sync_all()
  {
    for (auto& kv : frames()) ime_sync_frame(kv.second);
  }

  // A frame going: the IME forgets it, the keyboard it asked for goes.
  void ime_forget(AndroidFrame* f)
  {
    if (f->ime_kb_up) ime_keyboard(f, false);
    if (f->ime_widget == 0) return;
    f->ime_widget = 0;
    f->ime_view   = ImeView{};
    f->ime_epoch  = ++g_ime_epochs;
    ime_publish(f, ImeChange::Target);
  }

  // Runs `plan` on the target (index `idx`, id `widget_id`); false when it
  // stopped early - the widget went, the focus moved (client code runs inside
  // every KEYCHAR and key), or the widget refused a composition.
  bool run_ime_plan(Session* s, uint32_t idx, uint32_t widget_id,
                    const std::vector<neui_detail::ImeStep>& plan)
  {
    auto alive = [&]() {
      return s->_widgets.exists(idx) && s->_widgets[idx].widget_id == widget_id &&
             s->_focused_widget == idx;
    };
    for (const auto& st : plan) {
      if (!alive()) return false;
      WidgetData& wd = s->_widgets[idx];
      TextRefs r;
      if (!text_refs(wd, r)) return false;
      switch (st.kind) {
        case ImeStepKind::SetSel: {
          const int a = neui_detail::ime_cp_floor(*r.text, st.a);
          const int c = neui_detail::ime_cp_floor(*r.text, st.b);
          if (a != *r.anchor || c != *r.cursor) {
            *r.anchor = a;
            *r.cursor = c;
            if (r.history) r.history->reset_action();   // a caret move ends an undo run
            s->invalidate_widget_rect(idx);
          }
          break;
        }
        case ImeStepKind::Chars: {
          const auto* p = reinterpret_cast<const unsigned char*>(st.text.data());
          size_t left = st.text.size();
          while (left > 0) {
            const uint32_t b = p[0];
            size_t len = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3
                       : (b & 0xF8) == 0xF0 ? 4 : 1;
            if (len > left) len = left;
            uint32_t cp = len == 1 ? b : (b & (0x7Fu >> len));
            for (size_t k = 1; k < len; ++k) cp = (cp << 6) | (p[k] & 0x3Fu);
            p += len;
            left -= len;
            if (!alive()) return false;
            send_char(s, cp, 0);   // KEYCHAR: client code
          }
          break;
        }
        case ImeStepKind::Newline:   send_key(s, NEUI_KEY_RETURN, 0); break;
        case ImeStepKind::Backspace: send_key(s, NEUI_KEY_BACK, 0);   break;
        case ImeStepKind::Delete:    send_key(s, NEUI_KEY_DELETE, 0); break;
        case ImeStepKind::SetCommitted:
          *r.text = st.text;
          *r.cursor = *r.anchor = neui_detail::ime_clamp(st.a, 0, static_cast<int>(r.text->size()));
          if (r.ml) r.ml->mark_lines_dirty();
          s->invalidate_widget_rect(idx);
          break;
        case ImeStepKind::CompStart:
          if (!wd.on_composition(WidgetData::COMP_START, nullptr, 0, 0, nullptr)) return false;
          break;
        case ImeStepKind::SetPreState:
          if (r.pre) *r.pre = neui_detail::EditState{ st.text, st.b, st.a };
          break;
        case ImeStepKind::CompUpdate:
          wd.on_composition(WidgetData::COMP_UPDATE, st.text.c_str(), static_cast<int>(st.text.size()),
                            st.a, nullptr);
          break;
        case ImeStepKind::CompResult:
          wd.on_composition(WidgetData::COMP_RESULT, st.text.c_str(), static_cast<int>(st.text.size()),
                            0, nullptr);
          break;
        case ImeStepKind::CompEnd:
          wd.on_composition(WidgetData::COMP_END, nullptr, 0, 0, nullptr);
          break;
      }
    }
    return true;
  }

  // An EV_IME_EDIT record: the IME's edit of the mirror, as its new state
  // (or the action key / a context-menu command). Applied only to the target
  // and epoch it was made for; a widget that ends up elsewhere than the IME
  // thinks resyncs it (a new epoch the mirror adopts).
  void handle_ime_edit(AndroidFrame* f, const Record& r)
  {
    const int id = f->id;
    Session* s = f->session;
    const uint32_t wid = static_cast<uint32_t>(r.i[0]), ep = static_cast<uint32_t>(r.i[1]);
    TextTarget t;
    if (!find_text_target(f, t) || t.id != f->ime_widget ||
        !neui_detail::ime_edit_current(f->ime_widget, f->ime_epoch, wid, ep)) {
      // Made against text that changed under it. An edit that only means
      // "at the caret" (a letter typed, Backspace) still applies there, on
      // the same widget; the mirror is resynced by the next ime_sync, which
      // sees text the IME was not told about. Anything else is dropped.
      if (t.id != 0 && t.id == wid && t.id == f->ime_widget && r.i[2] == IME_EDIT_STATE) {
        TextRefs refs;
        if (text_refs(s->_widgets[t.idx], refs)) {
          const ImeWidgetState w = read_state(refs);
          const auto plan = neui_detail::ime_relative_plan(
              static_cast<neui_detail::ImeRelKind>(r.i[7]), r.text2, r.i[8], r.i[9], w.cursor == w.anchor,
              w.composing, t.kind == ImeFieldKind::MultiLine);
          if (!plan.empty()) {
            __android_log_print(ANDROID_LOG_INFO, k_tag,
                                "ime: stale edit (epoch %u; now %u) applied at the caret", ep, f->ime_epoch);
            run_ime_plan(s, t.idx, t.id, plan);   // client code; ime_sync resyncs the IME
            return;
          }
        }
      }
      __android_log_print(ANDROID_LOG_INFO, k_tag,
                          "ime: stale edit dropped (widget %08x epoch %u; target %08x epoch %u)",
                          wid, ep, f->ime_widget, f->ime_epoch);
      return;
    }
    const uint32_t idx = t.idx;
    switch (r.i[2]) {
      case IME_EDIT_ACTION:
        // The action key of a single-line field: the widget's own Enter.
        send_key(s, NEUI_KEY_RETURN, 0);
        return;
      case IME_EDIT_COMMAND: {
        // Select all / cut / copy / paste from the IME's menu: the editing
        // keys every text widget (the GRID editor too) knows.
        uint32_t key = 0;
        switch (static_cast<uint32_t>(r.i[3])) {
          case NEUI_CMD_SELECT_ALL: key = NEUI_KEY_A; break;
          case NEUI_CMD_CUT:        key = NEUI_KEY_X; break;
          case NEUI_CMD_COPY:       key = NEUI_KEY_C; break;
          case NEUI_CMD_PASTE:      key = NEUI_KEY_V; break;
          default: return;
        }
        s->handle_input_key(NEUI_EVENT_KEYDOWN, key, NEUI_KMOD_CTRL);
        if (s->_widgets.exists(idx)) s->invalidate_widget_rect(idx);
        return;
      }
      case IME_EDIT_STATE:
        break;
      default:
        return;
    }
    ImeView want;
    want.text       = r.text;
    want.sel_anchor = r.i[3];
    want.sel_cursor = r.i[4];
    want.comp_start = r.i[5];
    want.comp_end   = r.i[6];
    TextRefs refs;
    if (!text_refs(s->_widgets[idx], refs)) return;
    const auto plan = neui_detail::ime_plan(read_state(refs), want, t.overlay,
                                            t.kind == ImeFieldKind::MultiLine);
    // Client code runs inside (KEYCHARs, keys) and may run a nested loop (a
    // modal dialog from a KEYCHAR handler) whose ime_sync publishes new
    // epochs: then the IME's mirror is neui's from then on, not `want`.
    const uint32_t epoch_before = f->ime_epoch;
    const bool ran = run_ime_plan(s, idx, t.id, plan);
    if (g_ime_log)
      __android_log_print(ANDROID_LOG_INFO, k_tag, "ime: edit epoch %u: %zu steps%s (comp %d,%d)", ep,
                          plan.size(), ran ? "" : ", stopped early", want.comp_start, want.comp_end);
    if (!(f = find_frame(id))) return;
    TextTarget now;
    if (!find_text_target(f, now) || now.id != t.id) return;   // ime_sync sees the new target
    if (f->ime_epoch != epoch_before) return;   // published meanwhile: ime_sync carries on from there
    if (!text_refs(s->_widgets[now.idx], refs)) return;
    const ImeView got = neui_detail::ime_view_of(read_state(refs));
    if (neui_detail::ime_view_lands(got, want, t.overlay)) {
      // As the IME has it, as far as the widget can show it (a composition's
      // caret outside it is kept by the IME only): nothing to publish.
      f->ime_view = got;
      f->ime_seen = read_state(refs);
      f->ime_seen_valid = true;
      f->ime_caret_dirty = true;
      return;
    }
    // The widget refused part of it (read-only, a newline in a single-line
    // field, a client that filtered a character): the IME adopts neui's
    // text in a new epoch; its edits in flight are dropped.
    __android_log_print(ANDROID_LOG_INFO, k_tag, "ime: widget %08x differs from the IME's view: resync",
                        t.id);
    f->ime_view  = got;
    f->ime_epoch = ++g_ime_epochs;
    ime_publish(f, ImeChange::Text);
  }

  // EV_IME_INSET: the soft keyboard's height over the Activity's window,
  // reported - not subtracted - as the bottom of safe_area_insets (the
  // larger of it and the navigation bar), with METRICS_CHANGED. A DIALOG
  // reports none: its window is the window manager's to place.
  void broadcast_android_env(uint32_t changed);

  void apply_ime_inset()
  {
    std::vector<int> ids;
    for (auto& kv : frames()) ids.push_back(kv.first);
    bool changed = false;
    for (int id : ids) {
      AndroidFrame* f = find_frame(id);
      if (!f || f->is_dialog || !f->target) continue;
      const int b = neui_detail::android_px_to_dp_cover(g_ime_px, f->density);
      if (b == f->ime_b) continue;
      f->ime_b = b;
      changed = true;
      dispatch_metrics_changed(f);   // client code
    }
    // NEUI_API_ANDROID::keyboard_inset moved (client code).
    if (changed) broadcast_android_env(NEUI_ANDROID_ENV_KEYBOARD);
  }

  // ---- Back ---------------------------------------------------------------------------

  // The system Back, delivered to a frame's window (the Activity's, or a
  // DIALOG's). Session-wide, in the order android_back_action decides
  // (hosts/shared/android/dialog_android.h): an open popup menu, menubar menu
  // or combo list closes; else the topmost modal DIALOG gets a close request
  // (its APP_QUIT veto applies; allowed, its window goes and its modal show
  // returns); else the frame Back came to does - an allowed close of the last
  // APPWINDOW ends run(), main() returns and the Activity finishes. A message
  // box is an AlertDialog that takes Back itself once its window has the
  // focus; a Back that reaches a neui window while one waits cancels it.
  void handle_back(AndroidFrame* f)
  {
    using neui_detail::AndroidBackAction;
    Session* s = f->session;
    AndroidFrame* top = top_modal_dialog(s);
    // The newest message box of this session still waiting for its answer.
    int box = 0;
    for (auto& kv : pending_boxes())
      if (kv.second->session == s && kv.second->waiting && kv.first > box) box = kv.first;
    switch (neui_detail::android_back_action(box != 0, s->_tree_popup_active, s->_popup_active,
                                             s->_menu_open, s->_open_combo != 0, top != nullptr)) {
      case AndroidBackAction::CancelMessageBox:
        // Back reached a neui window while a box waits (its window not focused
        // yet, or no Activity to show it on): the box is cancelled as if Back
        // had reached it - its answer arrives as its EV_MSGBOX record.
        if (JNIEnv* e = env()) {
          e->CallStaticVoidMethod(g_dialogs, m_cancel_box, static_cast<jint>(box));
          jni_failed(e);
        }
        return;
      case AndroidBackAction::ClosePopupMenu:    s->close_tree_popup();                   return;
      case AndroidBackAction::CloseOverlayPopup: s->handle_popup_key(NEUI_KEY_ESCAPE);
                                                 s->invalidate_popup_frame();             return;
      case AndroidBackAction::CloseMenubarMenu:  s->close_menubar_menu();                 return;
      case AndroidBackAction::CloseCombo:        f->needs_paint = true; s->close_combo(); return;
      case AndroidBackAction::CloseTopDialog:    handle_close(top);                       return;
      case AndroidBackAction::CloseFrame:        handle_close(f);                         return;
    }
  }

  // ---- Configuration ---------------------------------------------------------------

  void apply_font_scale(float scale)
  {
    if (!(scale > 0.0f) || !std::isfinite(scale)) scale = 1.0f;
    if (scale == g_font_scale) return;
    g_font_scale = scale;
    // The painted widgets' default text and row metrics follow the system
    // font scale - the role Dynamic Type plays on iOS (painted_ui_scale). At
    // the default scale (1.0) this is the desktop's 12 px body, not
    // Android's 14 sp: the examples are laid out for it (see the Stage 3
    // results in plans/android-host.md).
    neui_detail::painted_ui_scale() = scale;
    std::vector<int> ids;
    for (auto& kv : frames()) ids.push_back(kv.first);
    for (int id : ids) {
      AndroidFrame* f = find_frame(id);
      if (!f) continue;
      f->needs_paint = true;
      dispatch_metrics_changed(f);
    }
  }

  void handle_config(const Record& r)
  {
    // Night mode: the default dark / light palette, broadcast from here (the
    // neui thread) so every following-the-system frame repaints.
    if (neui_detail::theme_apply_android_night(r.a != 0.0f))
      neui_detail::broadcast_theme_change();
    apply_font_scale(r.b);
    const bool reduced = r.c == 0.0f;
    if (reduced != g_reduced_motion) {
      g_reduced_motion = reduced;
      // The clock reads it at its next tick; a repaint gets it there.
      for (auto& kv : frames()) kv.second->needs_paint = true;
    }
    if (r.d > 0.0f) {
      std::vector<int> ids;
      for (auto& kv : frames()) ids.push_back(kv.first);
      for (int id : ids) {
        AndroidFrame* f = find_frame(id);
        if (f && f->target && f->px_w && f->px_h) apply_geometry(f, f->px_w, f->px_h, r.d);
      }
    }
  }

  // ---- Stage 7: JNI strings ---------------------------------------------------------

  // A Java string as UTF-8 (through UTF-16, so a character outside the BMP is
  // right - GetStringUTFChars would give modified UTF-8).
  std::string utf8_from(JNIEnv* e, jstring js)
  {
    std::string out;
    if (!js) return out;
    const jsize n = e->GetStringLength(js);
    std::vector<uint16_t> u(static_cast<size_t>(n));
    if (n > 0) e->GetStringRegion(js, 0, n, reinterpret_cast<jchar*>(u.data()));
    neui_detail::ime_utf16_to_utf8(u.data(), static_cast<int>(n), out, nullptr, 0);
    return out;
  }

  // A static String method of `cls` with one String argument, as UTF-8.
  std::string call_string(jclass cls, jmethodID m, const std::string& arg)
  {
    JNIEnv* e = env();
    if (!e || !cls || !m) return std::string();
    jstring ja = neui_hwui_backend::new_jstring(e, arg.c_str());
    if (jni_failed(e)) return std::string();
    auto js = static_cast<jstring>(e->CallStaticObjectMethod(cls, m, ja));
    std::string out;
    if (!jni_failed(e) && js) out = utf8_from(e, js);
    if (js) e->DeleteLocalRef(js);
    if (ja) e->DeleteLocalRef(ja);
    return out;
  }

  // ---- Stage 7: NEUI_API_ANDROID environment events --------------------------------

  // NEUI_EVENT_ANDROID_ENVIRONMENT_CHANGED to every frame of every session.
  // Client code: frames are taken by id, one at a time.
  void broadcast_android_env(uint32_t changed)
  {
    if (!changed) return;
    std::vector<int> ids;
    for (auto& kv : frames()) ids.push_back(kv.first);
    for (int id : ids) {
      AndroidFrame* f = find_frame(id);
      Session* s = f ? f->session : nullptr;
      auto* wd = s ? s->get_widget(f->widget_index) : nullptr;
      if (!wd) continue;
      neui_event_t ev = {};
      ev.type                     = NEUI_EVENT_ANDROID_ENVIRONMENT_CHANGED;
      ev.data.android_env.widget  = { wd->widget_id };
      ev.data.android_env.changed = changed;
      s->dispatch_event(&ev);
    }
  }

  neui_android_orientation_t current_orientation()
  {
    return neui_detail::android_orientation_of(g_rotation, g_disp_w, g_disp_h);
  }

  // EV_ROTATION: the display turned (also by 180 degrees: no size change).
  void handle_rotation(const Record& r)
  {
    const neui_android_orientation_t before = current_orientation();
    g_rotation = static_cast<int>(r.a);
    g_disp_w   = static_cast<int>(r.b);
    g_disp_h   = static_cast<int>(r.c);
    const neui_android_orientation_t now = current_orientation();
    if (before != NEUI_ANDROID_ORIENTATION_UNKNOWN && now != before)
      broadcast_android_env(NEUI_ANDROID_ENV_ORIENTATION);
  }

  // ---- Stage 7: documents (the file dialog's cache) ----------------------------------

  const std::string& cache_dir()
  {
    std::string& c = cache_dir_cached();
    if (c.empty() && g_files) {
      JNIEnv* e = env();
      if (e) {
        auto js = static_cast<jstring>(e->CallStaticObjectMethod(g_files, m_files_cache));
        if (!jni_failed(e) && js) c = utf8_from(e, js);
        if (js) e->DeleteLocalRef(js);
      }
    }
    return c;
  }

  bool make_dirs(const std::string& path)
  {
    std::string cur;
    for (size_t i = 0; i <= path.size(); ++i) {
      if (i < path.size() && path[i] != '/') { cur += path[i]; continue; }
      if (!cur.empty() && mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) return false;
      if (i < path.size()) cur += '/';
    }
    return true;
  }

  int remove_entry(const char* p, const struct stat*, int, struct FTW*)
  {
    return std::remove(p);
  }

  void remove_tree(const std::string& dir)
  {
    if (dir.empty()) return;
    nftw(dir.c_str(), remove_entry, 16, FTW_DEPTH | FTW_PHYS);
  }

  // The directory of a linked path is watched for the client closing a file it
  // wrote, or renaming one onto the path.
  void watch_document(const std::string& path)
  {
    if (g_inotify < 0) return;
    const std::string dir = neui_detail::path_parent(path);
    const int wd = inotify_add_watch(g_inotify, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO);
    if (wd < 0) {
      __android_log_print(ANDROID_LOG_WARN, k_tag, "cannot watch %s: errno %d", dir.c_str(), errno);
      return;
    }
    watched_dirs()[wd] = dir;
  }

  // What inotify has: linked paths written since (android_note_written).
  void drain_inotify()
  {
    if (g_inotify < 0) return;
    alignas(inotify_event) char buf[4096];
    for (;;) {
      const ssize_t n = read(g_inotify, buf, sizeof buf);
      if (n <= 0) break;
      for (char* p = buf; p < buf + n;) {
        const auto* ev = reinterpret_cast<const inotify_event*>(p);
        if (ev->len > 0 && (ev->mask & (IN_CLOSE_WRITE | IN_MOVED_TO))) {
          auto it = watched_dirs().find(ev->wd);
          if (it != watched_dirs().end())
            neui_detail::android_note_written(neui_detail::path_join(it->second, ev->name));
        }
        if (ev->mask & IN_IGNORED) watched_dirs().erase(ev->wd);
        // The kernel dropped events: any linked path may have been written.
        // Each is compared at the flush (only a real change is copied).
        if (ev->mask & IN_Q_OVERFLOW) neui_detail::android_note_all_written();
        p += sizeof(inotify_event) + ev->len;
      }
    }
  }

  // Every written linked path to its document, at a loop turn (client code:
  // the environment event). Called when inotify wakes the loop AND on every
  // turn that finds a write-back pending however it was noticed (a
  // commit_document drains inotify and may mark other paths), so none waits
  // for an unrelated event.
  void service_documents()
  {
    drain_inotify();
    if (!neui_detail::android_documents_pending()) return;
    if (neui_detail::android_flush_documents() > 0)
      broadcast_android_env(NEUI_ANDROID_ENV_DOCUMENT);
  }

  // A path's link went (release_document): its directory's watch and the
  // directory (the cache copy) go.
  void seam_release_document(const std::string& path)
  {
    const std::string dir = neui_detail::path_parent(path);
    for (auto it = watched_dirs().begin(); it != watched_dirs().end(); ++it) {
      if (it->second != dir) continue;
      if (g_inotify >= 0) inotify_rm_watch(g_inotify, it->first);
      watched_dirs().erase(it);
      break;
    }
    remove_tree(dir);
  }

  // A document's bytes into `path`; their count, or -1.
  int64_t copy_from_document(const std::string& uri, const std::string& path)
  {
    JNIEnv* e = env();
    if (!e || !g_files) return -1;
    jstring ju = neui_hwui_backend::new_jstring(e, uri.c_str());
    jstring jp = neui_hwui_backend::new_jstring(e, path.c_str());
    jlong n = -1;
    if (!jni_failed(e) && ju && jp) {
      n = e->CallStaticLongMethod(g_files, m_files_from, ju, jp);
      if (jni_failed(e)) n = -1;
    }
    if (ju) e->DeleteLocalRef(ju);
    if (jp) e->DeleteLocalRef(jp);
    return static_cast<int64_t>(n);
  }

  // ---- Stage 7: drag and drop -----------------------------------------------------------

  // The drag left the frame it was over (or ended there without a drop).
  void dnd_out()
  {
    const int over = g_dnd_over;
    g_dnd_over = 0;
    if (AndroidFrame* o = find_frame(over))
      if (o->session) o->session->dispatch_dnd_leave();   // client code
  }

  // The drag is over frame `f` at frame-local (x, y): ENTER when it comes from
  // elsewhere, else MOVE. The accepted action. A frame whose input is blocked
  // (a modal dialog, a message box over it) takes nothing.
  uint32_t dnd_over(AndroidFrame* f, float x, float y, const std::vector<const char*>& fmts,
                    uint32_t suggested, uint32_t buttonmap)
  {
    if (!f || !f->session || frame_blocked(f)) { dnd_out(); return 0; }
    Session* s = f->session;
    const int lx = static_cast<int>(x), ly = static_cast<int>(y);
    const char* const* p = fmts.empty() ? nullptr : fmts.data();
    const auto n = static_cast<uint32_t>(fmts.size());
    if (g_dnd_over != f->id) {
      const uint32_t idx = f->widget_index;
      const int id = f->id;
      dnd_out();
      if (!find_frame(id)) return 0;   // the LEAVE handler closed it
      g_dnd_over = id;
      return s->dispatch_dnd_enter(idx, lx, ly, p, n, suggested, buttonmap);
    }
    return s->dispatch_dnd_move(f->widget_index, lx, ly, p, n, suggested, buttonmap);
  }

  // Drop on `f`: a last move at the drop point (as XDND's position before the
  // drop), then the drop if the target still accepts it. The action taken.
  uint32_t dnd_drop(AndroidFrame* f, float x, float y, const std::vector<const char*>& fmts,
                    uint32_t suggested, uint32_t buttonmap, neui_detail::DataItem* item)
  {
    const int id = f ? f->id : 0;
    if (dnd_over(f, x, y, fmts, suggested, buttonmap) == 0) { dnd_out(); return 0; }
    if (!(f = find_frame(id)) || !f->session) { g_dnd_over = 0; return 0; }
    g_dnd_over = 0;
    return f->session->dispatch_dnd_drop(f->widget_index, static_cast<int>(x), static_cast<int>(y),
                                         fmts.empty() ? nullptr : fmts.data(),
                                         static_cast<uint32_t>(fmts.size()), suggested, buttonmap, item);
  }

  void dnd_verdict(int frame, uint32_t action)
  {
    JNIEnv* e = env();
    if (!e || !g_dnd) return;
    e->CallStaticVoidMethod(g_dnd, m_dnd_verdict, static_cast<jint>(frame), static_cast<jint>(action));
    jni_failed(e);
  }

  void dnd_release(int drop_id)
  {
    if (drop_id == 0) return;
    JNIEnv* e = env();
    if (!e || !g_dnd) return;
    e->CallStaticVoidMethod(g_dnd, m_dnd_release, static_cast<jint>(drop_id));
    jni_failed(e);
  }

  // A drop's documents, once the drop is accepted: each copied to
  // <cache>/neui-drop/<n>/<name> and listed as a file:// URI; the first of
  // each type also under its own MIME type as bytes - up to
  // k_android_drop_inline_max, a larger one by its path only (as on the web,
  // which has no such cap). The previous accepted drop's directory goes now
  // (kept "until the next drop", as on the web): a refused drop copies and
  // deletes nothing.
  void drop_documents(const std::vector<std::string>& uris, neui_detail::DataItem& item)
  {
    if (uris.empty()) return;
    const std::string& cache = cache_dir();
    if (cache.empty()) return;
    remove_tree(last_drop_dir());
    const std::string dir = neui_detail::android_drop_dir(cache, ++g_drop_seq);
    last_drop_dir() = dir;
    if (!make_dirs(dir)) return;
    std::string list;
    std::vector<std::string> taken;
    for (const std::string& uri : uris) {
      std::string leaf = neui_detail::android_doc_leaf(call_string(g_files, m_files_name, uri));
      std::string path = neui_detail::path_join(dir, leaf);
      for (int k = 2; access(path.c_str(), F_OK) == 0; ++k)   // two documents, one name
        path = neui_detail::path_join(dir, std::to_string(k) + "-" + leaf);
      if (copy_from_document(uri, path) < 0) {
        __android_log_print(ANDROID_LOG_WARN, k_tag, "dropped document not readable, left out");
        std::remove(path.c_str());
        continue;
      }
      list += neui_detail::android_file_uri(path) + "\r\n";
      const std::string type = call_string(g_files, m_files_type, uri);
      bool have = false;
      for (const std::string& t : taken) if (t == type) have = true;
      if (type.empty() || type.find('/') == std::string::npos || have) continue;
      struct stat st;
      if (stat(path.c_str(), &st) != 0 || st.st_size < 0 ||
          static_cast<uint64_t>(st.st_size) > neui_detail::k_android_drop_inline_max) {
        __android_log_print(ANDROID_LOG_INFO, k_tag, "dropped document over the inline cap: by path only");
        continue;
      }
      taken.push_back(type);
      std::vector<char> bytes;
      bytes.reserve(static_cast<size_t>(st.st_size));
      if (FILE* fp = std::fopen(path.c_str(), "rb")) {
        char buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, fp)) > 0 &&
                       bytes.size() + n <= neui_detail::k_android_drop_inline_max;)
          bytes.insert(bytes.end(), buf, buf + n);
        std::fclose(fp);
        item.set_format(type, bytes.data(), static_cast<uint32_t>(bytes.size()));   // <= the cap: fits
      }
    }
    if (!list.empty()) item.set_format(NEUI_MIME_URI_LIST, list.data(), static_cast<uint32_t>(list.size()));
  }

  // EV_DND: a drag from another app over frame `f` (org.neui.NeuiDnd). Android
  // has no modifier convention for it: the drag offers COPY. Each dispatch
  // reads formats of its own (a copy), so a nested loop run from a handler -
  // which may handle the next EV_DND and replace the drag's state - cannot
  // pull them from under it.
  void handle_dnd(AndroidFrame* f, const Record& r)
  {
    const int kind = r.i[0];
    const float d = f->density > 0.0f ? f->density : 1.0f;
    const float x = r.a / d, y = r.b / d;
    ExtDrag& ext = ext_drag();
    if (kind == 1) {   // ENTER: the formats, from its ClipDescription
      ext.frame = f->id;
      ext.mimes = neui_detail::android_drop_formats(neui_detail::android_split_lines(r.text));
    }
    if (ext.frame != f->id) {   // no ENTER for this frame (dropped while blocked)
      ext.frame = f->id;
      ext.mimes.clear();
    }
    const std::vector<std::string> mimes = ext.mimes;
    std::vector<const char*> fmts;
    for (auto& m : mimes) fmts.push_back(m.c_str());
    const uint32_t allowed = NEUI_DND_ACTION_COPY;
    const uint32_t sugg = neui_detail::dnd_suggest_action(allowed, false, false);
    const int frame = f->id;
    switch (kind) {
      case 1:
      case 2: {
        const uint32_t act = dnd_over(f, x, y, fmts, sugg, 0) & allowed;
        dnd_verdict(frame, act);
        break;
      }
      case 3:
      case 5:
        if (g_dnd_over == frame) dnd_out();
        if (kind == 5) ext_drag() = ExtDrag();
        break;
      case 4: {
        // A last move at the drop point with the formats the drag offered; only
        // when the target still accepts are the documents copied (another
        // app's provider, under the permission NeuiDnd holds for this drop)
        // and the drop dispatched with the formats the item really has.
        ext_drag() = ExtDrag();
        const uint32_t act = dnd_over(f, x, y, fmts, sugg, 0) & allowed;
        if (act == 0) {
          dnd_out();
          dnd_release(r.i[1]);
          break;
        }
        neui_detail::DataItem item;
        if (!r.text2.empty())
          item.set_format(NEUI_MIME_TEXT, r.text2.data(), static_cast<uint32_t>(r.text2.size()));
        if (!r.text3.empty())
          item.set_format(NEUI_MIME_HTML, r.text3.data(), static_cast<uint32_t>(r.text3.size()));
        drop_documents(neui_detail::android_split_lines(r.text4), item);
        dnd_release(r.i[1]);
        std::vector<std::string> have;
        std::vector<const char*> hf;
        item.for_each_mime([&](const std::string& m) { have.push_back(m); });
        for (auto& m : have) hf.push_back(m.c_str());
        AndroidFrame* g = find_frame(frame);
        if (!g || !g->session || g_dnd_over != frame) { dnd_out(); break; }
        g_dnd_over = 0;
        g->session->dispatch_dnd_drop(g->widget_index, static_cast<int>(x), static_cast<int>(y),
                                      hf.empty() ? nullptr : hf.data(), static_cast<uint32_t>(hf.size()),
                                      sugg, 0, &item);
        break;
      }
      default:
        break;
    }
  }

  // The in-app drag lets go of its pointer stream: the source frame's mouse
  // buttons are the drag's last view of them (its release record is no
  // second release), the classifier has forgotten the gesture, nothing is
  // pressed, and the preview goes. After this, records of that frame are the
  // frame's again - a dialog or popup opened from the drop handler gets its
  // first tap.
  void drag_release_stream(AppDrag* d)
  {
    // Once: after the drop handler ran, the frame's gesture is somebody
    // else's (a tap on a dialog the handler opened).
    const bool first = !d->released;
    d->released = true;
    if (AndroidFrame* g = first ? find_frame(d->frame) : nullptr) {
      g->mouse_buttons = d->mouse ? d->buttons : 0u;
      g->gesture.reset();
      if (g->session) g->session->set_pressed(0);
    }
    if (JNIEnv* e = env()) {
      if (g_dnd) {
        e->CallStaticVoidMethod(g_dnd, m_dnd_hide);
        jni_failed(e);
      }
    }
  }

  // A nested loop begins (a modal show, popup_menu, a message box, a file
  // dialog) while an in-app drag runs: the drag ends, cancelled - the loop
  // needs the pointer, and the drag cannot go on under a modal UI; begin_drag
  // returns NONE. Inside the drag's ENTER / MOVE dispatch the target hears
  // LEAVE when its handler returns; from anywhere else (a timer handler, a
  // key handler) it hears LEAVE now, before the loop runs. (A drop has
  // already given up the stream before its dispatch, see drag_record.)
  void drag_yield_to_nested_loop()
  {
    AppDrag* d = g_drag;
    if (!d || !d->running) return;
    d->running = false;
    drag_release_stream(d);
    if (d->in_dispatch) d->cancelled_in_dispatch = true;
    else dnd_out();   // client code: the LEAVE
  }

  // A record while an in-app drag runs: the drag's own pointer stream drives
  // it (true: taken). Escape and Back cancel it; another frame's pointer input
  // is dropped (the drag owns the pointer); everything else goes on as usual.
  bool drag_record(const Record& r)
  {
    AppDrag* d = g_drag;
    if (!d || !d->running) return false;
    switch (r.type) {
      case EV_KEY:
        if (r.i[0] == AKEY_EVENT_ACTION_DOWN && r.i[1] == AKEYCODE_ESCAPE) {
          d->running = false;
          drag_release_stream(d);
          dnd_out();
          g_swallow_esc_up = true;
          return true;
        }
        return false;
      case EV_BACK:
        d->running = false;
        drag_release_stream(d);
        dnd_out();
        return true;
      case EV_TOUCH: case EV_MOUSE: case EV_HOVER: case EV_SCROLL:
        break;
      default:
        return false;
    }
    if (r.frame != d->frame) return true;
    AndroidFrame* f = find_frame(r.frame);
    if (!f || !f->session) { d->running = false; return true; }
    const float dens = f->density > 0.0f ? f->density : 1.0f;
    const float x = r.a / dens, y = r.b / dens;
    neui_detail::AndroidDragStep step = neui_detail::AndroidDragStep::Ignore;
    uint32_t bm = 0;
    d->meta = static_cast<uint32_t>(r.i[4]);
    if (r.type == EV_TOUCH && !d->mouse) {
      step = neui_detail::android_drag_touch(r.i[0], r.i[5] != 0);
      bm = neui_detail::android_buttonmap(0, d->meta, false) | NEUI_MK_LBUTTON;
    } else if (r.type == EV_MOUSE && d->mouse) {
      d->buttons = neui_detail::android_mouse_buttons(r.i[0], static_cast<uint32_t>(r.i[3])).buttons;
      step = neui_detail::android_drag_mouse(r.i[0], d->buttons);
      bm = neui_detail::android_buttonmap(d->buttons, d->meta, false);
    }
    const uint32_t sugg = neui_detail::android_drag_suggest(d->allowed, d->meta);
    switch (step) {
      case neui_detail::AndroidDragStep::Over:
        d->in_dispatch = true;
        d->accepted = dnd_over(f, x, y, d->fmts, sugg, bm) & d->allowed;   // client code
        d->in_dispatch = false;
        if (d->cancelled_in_dispatch) dnd_out();   // a nested loop ended the drag: LEAVE now
        break;
      case neui_detail::AndroidDragStep::Drop: {
        // The stream is given up BEFORE the drop is dispatched: the drop
        // handler may run a nested loop (a modal dialog, popup_menu) whose
        // input comes from this frame. `d` lives on begin_drag's stack,
        // which is still waiting: safe.
        d->running = false;
        drag_release_stream(d);
        d->result = dnd_drop(f, x, y, d->fmts, sugg, bm & ~NEUI_MK_LBUTTON, d->item) & d->allowed;
        break;
      }
      case neui_detail::AndroidDragStep::Cancel:
        d->running = false;
        drag_release_stream(d);
        dnd_out();
        break;
      case neui_detail::AndroidDragStep::Ignore:
        break;
    }
    return true;
  }

  // ---- The queue -------------------------------------------------------------------

  void drain_pipe()
  {
    if (g_pipe[0] < 0) return;
    char buf[64];
    while (read(g_pipe[0], buf, sizeof buf) > 0) {}
  }

  void for_each_frame(void (*fn)(AndroidFrame*))
  {
    std::vector<int> ids;
    for (auto& kv : frames()) ids.push_back(kv.first);
    for (int id : ids)
      if (AndroidFrame* f = find_frame(id)) fn(f);
  }

  // One focus change of a frame's window. The session counts as focused while
  // any of its frames' windows is: a DIALOG's window takes the focus from the
  // Activity's, and the two records can come in either order.
  void handle_focus(AndroidFrame* f, bool gained)
  {
    Session* s = f->session;
    const int id = f->id;
    f->os_focused = gained;
    bool any = false;
    for (auto& kv : frames())
      if (kv.second->session == s && kv.second->os_focused) any = true;
    s->_os_focused = any;
    if (gained) {
      // The window has the focus again: Android starts a new connection on
      // its own. The IME hears neui's text in a new epoch, so nothing it
      // remembers from before (or an old mirror) is taken for the truth.
      if (f->ime_widget != 0) f->ime_restart = true;   // only with a text target to republish
      s->frame_activated(f->widget_index);
    } else {
      ime_before_input(f);   // the IME leaves with the focus: its composition is committed
      // The window losing the focus takes its menus along, as an OS menu
      // closes when its window deactivates (Home, the notification shade, a
      // window of another app): a blocking popup_menu returns 0.
      if (s->_tree_popup_active && s->_tree_popup_frame == f->widget_index) s->close_tree_popup();
      s->close_menubar_menu();
      if ((f = find_frame(id))) mouse_leave(f);
    }
    if ((f = find_frame(id))) f->needs_paint = true;
  }

  bool is_input_record(int type)
  {
    return type == EV_TOUCH || type == EV_MOUSE || type == EV_HOVER || type == EV_SCROLL ||
           type == EV_KEY || type == EV_IME_EDIT;
  }

  // `keep`: the flag of the nested loop draining (null at the top level).
  // Draining stops after the record that clears it, so what follows is
  // dispatched by the loop the client returns to, not inside a modal call
  // that has already ended.
  void drain_queue(const bool* keep = nullptr)
  {
    for (;;) {
      if (keep && !*keep) {
        // Records left behind are the outer loop's: make sure its next
        // pollOnce does not sleep on them (the wake byte that announced them
        // may have been read already).
        bool left;
        {
          std::lock_guard<std::mutex> lock(queue_mutex());
          left = !queue().empty();
        }
        if (left) wake();
        return;
      }
      Record r;
      {
        std::lock_guard<std::mutex> lock(queue_mutex());
        if (queue().empty()) return;
        r = queue().front();
        queue().pop_front();
      }
      // An in-app drag owns the pointer: its stream's records drive it,
      // Escape and Back cancel it (drag_record).
      if (g_drag && drag_record(r)) {
        ime_sync_all();
        continue;
      }
      if (g_swallow_esc_up && r.type == EV_KEY && r.i[1] == AKEYCODE_ESCAPE) {
        if (r.i[0] == AKEY_EVENT_ACTION_UP) {
          g_swallow_esc_up = false;
          continue;
        }
        g_swallow_esc_up = false;   // a new press: its own pair
      }
      switch (r.type) {
        case EV_PAUSE:
          // An in-app drag ends (the pointer stream is gone with the window).
          if (g_drag && g_drag->running) { dnd_out(); g_drag->running = false; }
          // Whatever was pressed or panning ends here, without a click.
          for_each_frame(reset_input);
          break;
        case EV_RESUME:
          for (auto& kv : frames()) kv.second->needs_paint = true;
          break;
        case EV_STOP:
          g_stopped = true;
          break;
        case EV_START: {
          g_stopped = false;
          // A timer that came due while stopped fires once, now (the
          // TimerTable does not catch up), and the session clock resumes.
          const uint64_t now = now_ms();
          for (auto& kv : client_timer_sessions())
            if (kv.second.next_ms < now) kv.second.next_ms = now;
          for (auto& kv : frames())
            if (kv.second->clock_anim || kv.second->toast_anim) arm_heartbeat();
          break;
        }
        case EV_DESTROY:
          // Nothing can be shown or answered from here on: every nested loop
          // ends (a message box returns 0), the frames close without a veto.
          g_ending = true;
          close_all_frames();
          break;
        case EV_CONFIG:
          handle_config(r);
          break;
        case EV_INSETS:
          g_insets_px[0] = static_cast<int>(r.a);
          g_insets_px[1] = static_cast<int>(r.b);
          g_insets_px[2] = static_cast<int>(r.c);
          g_insets_px[3] = static_cast<int>(r.d);
          for_each_frame(apply_insets);
          break;
        case EV_IME_INSET:
          g_ime_px = static_cast<int>(r.a);
          apply_ime_inset();
          break;
        case EV_MSGBOX: {
          // r.frame is the box's token; a box nobody waits for any more (the
          // call gave up) is dropped.
          auto it = pending_boxes().find(r.frame);
          if (it != pending_boxes().end()) {
            it->second->result  = static_cast<int>(r.a);
            it->second->waiting = false;
          }
          break;
        }
        case EV_DOC: {
          // r.frame is the picker's token, as a message box's.
          auto it = pending_docs().find(r.frame);
          if (it != pending_docs().end()) {
            it->second->outcome = static_cast<int>(r.a);
            it->second->uris    = r.text;
            it->second->waiting = false;
          }
          break;
        }
        case EV_ROTATION:
          handle_rotation(r);
          break;
        default: {
          AndroidFrame* f = find_frame(r.frame);
          if (!f || !f->session) {   // the frame is gone (or never was)
            if (r.type == EV_DND && r.i[0] == 4) dnd_release(r.i[1]);   // a drop's grant
            break;
          }
          // A modal DIALOG or a message box blocks this frame: its input is
          // dropped (focus, surface and Back records still pass - Back is
          // routed session-wide).
          if (is_input_record(r.type) && frame_blocked(f)) break;
          switch (r.type) {
            case EV_SURFACE:
              f->has_surface = true;
              f->dropped_in_a_row = 0;
              apply_geometry(f, static_cast<uint32_t>(r.a), static_cast<uint32_t>(r.b), r.c);
              if ((f = find_frame(r.frame)) && (f->clock_anim || f->toast_anim)) arm_heartbeat();
              break;
            case EV_SURFACE_LOST:
              f->has_surface = false;
              break;
            case EV_FOCUS:
              handle_focus(f, r.a != 0.0f);
              break;
            case EV_BACK:
              handle_back(f);
              break;
            case EV_TOUCH:  handle_touch(f, r);  break;
            case EV_MOUSE:  handle_mouse(f, r);  break;
            case EV_HOVER:  handle_hover(f, r);  break;
            case EV_SCROLL: handle_scroll(f, r); break;
            case EV_KEY:    handle_key(f, r);    break;
            case EV_IME_EDIT: handle_ime_edit(f, r); break;
            case EV_DND: handle_dnd(f, r); break;
            default: break;
          }
          break;
        }
      }
      // A record may have changed text from the neui side (a key, a click,
      // a client handler): the IME hears of it before the next record is
      // read, so an edit it made against the old text is recognised as stale.
      ime_sync_all();
    }
  }

  // One turn of the loop: drain, then sleep until a record, a timer or - when
  // a frame is dirty - the next vsync, and paint if that came. cap_ms bounds
  // the sleep (-1 = none). `keep`: a nested loop's flag; once it is cleared
  // (by a record, a timer, a paint handler) the turn ends without sleeping
  // again, so the modal call returns at once.
  void loop_turn(int cap_ms, const bool* keep = nullptr)
  {
    // A nested loop also ends with the session (g_ending): nothing it waits
    // for can come any more.
    auto over = [keep]() { return g_quit || (keep && (!*keep || g_ending)); };
    drain_queue(keep);
    if (over()) return;   // the last window closed / the modal ended: don't wait again
    service_timers();
    if (over()) return;
    ime_sync_all();   // a timer handler may have changed text
    if (neui_detail::android_documents_pending()) {
      service_documents();   // client code (an event)
      if (over()) return;
    }
    if (any_paint_pending()) request_vsync();
    if (!g_vsync_due) {
      int fd = 0, events = 0;
      void* data = nullptr;
      const int id = ALooper_pollOnce(wait_timeout_ms(cap_ms), &fd, &events, &data);
      if (id == IDENT_WAKE) drain_pipe();
      if (id == IDENT_INOTIFY) service_documents();   // client code (an event)
      if (over()) return;
      drain_queue(keep);
      if (over()) return;
    }
    if (g_vsync_due) {
      g_vsync_due = false;
      flush_pending_paints();
      g_vsync_ns = 0;   // a paint outside a vsync (force_paint, pump_once) is "now"
      ime_sync_all();   // the paint walk placed the widgets (the caret)
    }
  }

  // ---- Metrics seams ------------------------------------------------------------------

  // NEUI_API_METRICS text width through Android's own shaping (the desktop
  // default is an average-glyph estimate).
  int metrics_measure_android(neui_session_t /*session*/, const char* text, const char* family,
                              float size_px, int weight)
  {
    if (!text || !*text) return 0;
    if (size_px <= 0.0f) size_px = neui_detail::METRIC_BASE_BODY_FONT * neui_detail::painted_ui_scale();
    static neui_render_ctx_t ctx = nullptr;
    auto* be = platform_get_backend();
    if (!ctx) ctx = be->create_offscreen_context(1, 1, 1.0f);
    if (!ctx) return neui_detail::metrics_measure_text_default(neui_session_t{}, text, family, size_px, weight);
    be->push_font(ctx, family, weight);
    const float w = be->measure_text(ctx, text, -1, size_px);
    be->pop_font(ctx);
    return static_cast<int>(std::ceil(w));
  }

  // NEUI_API_METRICS::safe_area_insets: the system bars and the cutout the
  // frame is drawn under. `top` is the whole top inset - status bar plus an
  // in-frame menubar band - so it matches get_client_rect, as on iOS; left /
  // right / bottom are the bars and cutout as they are, reported and not
  // subtracted. True only for a frame this platform layer owns (the seams
  // are a registry, metrics.h).
  bool metrics_safe_area_android(neui_session_t session, neui_widget_t frame,
                                 int* left, int* top, int* right, int* bottom)
  {
    Session* s = session_by_id(session.session);
    if (!s) return false;
    const uint32_t idx = frame.id & 0xffff;
    if (!s->_widgets.exists(idx)) return false;
    auto& fw = s->_widgets[idx];
    if (!fw.is_frame() || !fw.native_handle) return false;
    auto* f = static_cast<AndroidFrame*>(fw.native_handle);
    if (left)   *left   = f->ins_l;
    if (top)    *top    = s->frame_top_inset(idx);
    if (right)  *right  = f->ins_r;
    // The soft keyboard, while it is up, is the bottom edge (it covers the
    // navigation bar).
    if (bottom) *bottom = f->ime_b > f->ins_b ? f->ime_b : f->ins_b;
    return true;
  }

  // ---- APK assets -------------------------------------------------------------------

  bool read_asset(const char* path, std::string& out)
  {
    out.clear();
    std::string name;
    if (!g_assets || !neui_detail::android_asset_name(path, name)) return false;
    AAsset* a = AAssetManager_open(g_assets, name.c_str(), AASSET_MODE_BUFFER);
    if (!a) return false;
    const off64_t len = AAsset_getLength64(a);
    const void* buf = len > 0 ? AAsset_getBuffer(a) : nullptr;
    if (buf) out.assign(static_cast<const char*>(buf), static_cast<size_t>(len));
    AAsset_close(a);
    return !out.empty();
  }

  // ---- Frame creation --------------------------------------------------------------

  enum FrameKind { FRAME_APPWINDOW, FRAME_PLUGWINDOW, FRAME_DIALOG };

  // An APPWINDOW / PLUGWINDOW binds the Activity's surface. A second one, or
  // one created after the Activity went away, has no surface: it exists (its
  // widgets work) but is never painted, and it does not keep run() running.
  // A DIALOG gets a window, a surface and a renderer of its own
  // (NeuiDialogs.openDialog): its create size is the window's client size in
  // dp, clamped to the display (EV_SURFACE brings the real one, as RESIZE when
  // it differs). It dims and blocks the Activity only when its show is modal -
  // NEUI_ATTR_MODAL (default 1) and an owner, as widget_show decides.
  void create_frame(Session* session, uint32_t widget_index, WidgetData& wd, FrameKind kind)
  {
    platform_init();
    JNIEnv* e = env();
    auto* f = new AndroidFrame();
    f->id = g_next_frame_id++;
    f->session = session;
    f->widget_index = widget_index;
    f->is_dialog = kind == FRAME_DIALOG;
    frames()[f->id] = f;
    if (e && kind != FRAME_DIALOG && g_bridge) {
      jobject t = e->CallStaticObjectMethod(g_bridge, m_attach, static_cast<jint>(f->id));
      if (!jni_failed(e) && t) {
        f->target = e->NewGlobalRef(t);
        e->DeleteLocalRef(t);
      }
    } else if (e && kind == FRAME_DIALOG && g_dialogs) {
      const bool owned = wd.owner_index != 0 && session->_widgets.exists(wd.owner_index);
      const bool modal = owned && (!wd.attrs || wd.attrs->get_int(NEUI_ATTR_MODAL, 1) != 0);
      jstring title = neui_hwui_backend::new_jstring(e, wd.text.c_str());
      if (jni_failed(e)) title = nullptr;
      jobject t = e->CallStaticObjectMethod(g_dialogs, m_open_dialog, static_cast<jint>(f->id),
                                            static_cast<jint>(wd.width > 0 ? wd.width : 1),
                                            static_cast<jint>(wd.height > 0 ? wd.height : 1),
                                            modal ? JNI_TRUE : JNI_FALSE, title);
      if (!jni_failed(e) && t) {
        f->target = e->NewGlobalRef(t);
        e->DeleteLocalRef(t);
        dialog_order().push_back(f->id);
      }
      if (title) e->DeleteLocalRef(title);
    }
    if (!f->target && kind == FRAME_DIALOG) {
      // No window (the session is ending, or the glue refused): no native
      // handle either, so widget_show does not block on a dialog nobody can
      // see or close.
      __android_log_print(ANDROID_LOG_WARN, k_tag, "dialog frame %d has no window", f->id);
      frames().erase(f->id);
      delete f;
      return;
    }
    if (!f->target)
      __android_log_print(ANDROID_LOG_WARN, k_tag,
                          "frame %d has no surface (one top-level frame per Activity)", f->id);
    f->density = bridge_density();
    if (f->target) insets_at(f, f->density, f->ins_l, f->ins_t, f->ins_r, f->ins_b);
    wd.native_handle = f;
    wd.dpi = dpi_for(f->density);

    auto* backend = platform_get_backend();
    if (backend && f->target) {
      const int w = wd.width > 0 ? wd.width : 1, h = wd.height > 0 ? wd.height : 1;
      const auto pw = static_cast<uint32_t>(std::lround(static_cast<double>(w) * f->density));
      const auto ph = static_cast<uint32_t>(std::lround(static_cast<double>(h) * f->density));
      wd.render_ctx = backend->create_context(f->target, pw ? pw : 1, ph ? ph : 1);
      if (wd.render_ctx) {
        backend->update_dpi(wd.render_ctx, wd.dpi);
        neui_hwui_backend::set_scale(wd.render_ctx, f->density);
      }
    }
    if (!wd.text.empty() && kind != FRAME_DIALOG) platform_set_window_title(f, wd.text.c_str());
    f->needs_paint = true;
    if (kind == FRAME_APPWINDOW && f->target) { ++g_appwindow_count; f->counted = true; }
  }

  // ---- Message boxes -------------------------------------------------------------

  jobjectArray string_array(JNIEnv* e, const char* const* v, int n)
  {
    jclass sc = e->FindClass("java/lang/String");
    if (jni_failed(e) || !sc) return nullptr;
    jobjectArray a = e->NewObjectArray(n, sc, nullptr);
    e->DeleteLocalRef(sc);
    if (jni_failed(e) || !a) return nullptr;
    for (int i = 0; i < n; ++i) {
      jstring js = neui_hwui_backend::new_jstring(e, v[i] ? v[i] : "");
      if (jni_failed(e) || !js) continue;
      e->SetObjectArrayElement(a, i, js);
      e->DeleteLocalRef(js);
    }
    return a;
  }

  // ---- Stage 7: NEUI_API_ANDROID seams (hosts/shared/android/android_api.h) ----------

  bool seam_session_valid(uint32_t id) { return session_by_id(id) != nullptr; }

  AndroidFrame* frame_of(neui_session_t session, neui_widget_t frame)
  {
    Session* s = session_by_id(session.session);
    if (!s || ((frame.id >> 16) & 0xffff) != (session.session & 0xffff)) return nullptr;
    const uint32_t idx = frame.id & 0xffff;
    if (!s->_widgets.exists(idx)) return nullptr;
    auto& wd = s->_widgets[idx];
    if (!wd.is_frame() || !wd.native_handle) return nullptr;
    return static_cast<AndroidFrame*>(wd.native_handle);
  }

  // A frame widget of a live session - realized or not: an APPWINDOW gets its
  // native handle at show(), and the frame-scoped setters act on process-wide
  // state (the Activity's window), so a call before show() applies at once.
  bool seam_frame_valid(neui_session_t session, neui_widget_t frame)
  {
    Session* s = session_by_id(session.session);
    if (!s || ((frame.id >> 16) & 0xffff) != (session.session & 0xffff)) return false;
    const uint32_t idx = frame.id & 0xffff;
    return s->_widgets.exists(idx) && s->_widgets[idx].is_frame();
  }

  void bridge_call(jmethodID m, jvalue v)
  {
    JNIEnv* e = env();
    if (!e || !g_bridge || !m) return;
    e->CallStaticVoidMethodA(g_bridge, m, &v);
    jni_failed(e);
  }

  void seam_keep_on(bool on)          { jvalue v; v.z = on ? JNI_TRUE : JNI_FALSE; bridge_call(m_keep_on, v); }
  void seam_orientation(int o)        { jvalue v; v.i = o; bridge_call(m_orientation, v); }
  void seam_bars(bool hidden)         { jvalue v; v.z = hidden ? JNI_TRUE : JNI_FALSE; bridge_call(m_bars, v); }

  bool seam_display(int* rotation, int* w, int* h)
  {
    if (g_rotation < 0) return false;
    *rotation = g_rotation;
    *w = g_disp_w;
    *h = g_disp_h;
    return true;
  }

  // The APPWINDOW's soft-keyboard inset (dp); a DIALOG's window is panned by
  // the system: 0.
  bool seam_keyboard_inset(neui_session_t session, neui_widget_t frame, int* dp)
  {
    AndroidFrame* f = frame_of(session, frame);
    if (!f) return false;
    *dp = f->is_dialog ? 0 : f->ime_b;
    return true;
  }

  int seam_sdk_int()
  {
    static int sdk = 0;
    if (sdk == 0) {
      JNIEnv* e = env();
      if (e && g_bridge && m_sdk) {
        sdk = e->CallStaticIntMethod(g_bridge, m_sdk);
        if (jni_failed(e)) sdk = 0;
      }
    }
    return sdk;
  }

  // 0 = a copy may take as long as the provider needs; else the uptime (ms)
  // at which NeuiFiles.copyToDocument gives up (the bounded flush at exit).
  uint64_t g_copy_deadline_ms = 0;

  bool copy_time_left() { return g_copy_deadline_ms == 0 || now_ms() < g_copy_deadline_ms; }

  bool seam_copy_to_document(const std::string& path, const std::string& uri)
  {
    // What inotify already has about this file first: the write being
    // committed must not be copied a second time at the next loop turn
    // (android_copy_document clears its pending mark after this).
    drain_inotify();
    JNIEnv* e = env();
    if (!e || !g_files) return false;
    jstring jp = neui_hwui_backend::new_jstring(e, path.c_str());
    jstring ju = neui_hwui_backend::new_jstring(e, uri.c_str());
    bool ok = false;
    if (!jni_failed(e) && jp && ju) {
      ok = e->CallStaticBooleanMethod(g_files, m_files_to, jp, ju,
                                      static_cast<jlong>(g_copy_deadline_ms)) == JNI_TRUE;
      if (jni_failed(e)) ok = false;
    }
    if (jp) e->DeleteLocalRef(jp);
    if (ju) e->DeleteLocalRef(ju);
    return ok;
  }

  const neui_detail::AndroidSeams& android_seams_of_platform()
  {
    static neui_detail::AndroidSeams s = [] {
      neui_detail::AndroidSeams v;
      v.session_valid        = &seam_session_valid;
      v.frame_valid          = &seam_frame_valid;
      v.apply_keep_screen_on = &seam_keep_on;
      v.apply_orientation    = &seam_orientation;
      v.apply_bars_hidden    = &seam_bars;
      v.display              = &seam_display;
      v.keyboard_inset       = &seam_keyboard_inset;
      v.sdk_int              = &seam_sdk_int;
      v.copy_to_document     = &seam_copy_to_document;
      v.release_document     = &seam_release_document;
      return v;
    }();
    return s;
  }

} // namespace

  // ---- Entry points for android_main.cpp -----------------------------------------

  bool android_jni_init(JNIEnv* e)
  {
    if (g_bridge) return true;
    if (e->GetJavaVM(&g_vm) != JNI_OK) return false;
    jclass c = e->FindClass("org/neui/NeuiBridge");
    if (!c) { jni_failed(e); return false; }
    g_bridge = static_cast<jclass>(e->NewGlobalRef(c));
    e->DeleteLocalRef(c);
    m_attach        = e->GetStaticMethodID(g_bridge, "attachFrame", "(I)Lorg/neui/NeuiSurfaceTarget;");
    m_detach        = e->GetStaticMethodID(g_bridge, "detachFrame", "(Lorg/neui/NeuiSurfaceTarget;)V");
    m_density       = e->GetStaticMethodID(g_bridge, "density", "()F");
    m_set_title     = e->GetStaticMethodID(g_bridge, "setTitle", "(Ljava/lang/String;)V");
    m_main_returned = e->GetStaticMethodID(g_bridge, "onMainReturned", "(I)V");
    m_night         = e->GetStaticMethodID(g_bridge, "nightMode", "()Z");
    m_font_scale    = e->GetStaticMethodID(g_bridge, "fontScale", "()F");
    m_anim_scale    = e->GetStaticMethodID(g_bridge, "animatorScaleNow", "()F");
    m_pointer_icon  = e->GetStaticMethodID(g_bridge, "setPointerIcon", "(I)V");
    if (!m_attach || !m_detach || !m_density || !m_set_title || !m_main_returned ||
        !m_night || !m_font_scale || !m_anim_scale || !m_pointer_icon) {
      jni_failed(e);
      __android_log_print(ANDROID_LOG_ERROR, k_tag, "org.neui.NeuiBridge is missing a method");
      g_bridge = nullptr;
      return false;
    }
    // NeuiDialogs: found here, on the UI thread inside System.loadLibrary,
    // where the app's class loader is the one FindClass uses.
    jclass dc = e->FindClass("org/neui/NeuiDialogs");
    if (!dc) {
      jni_failed(e);
      __android_log_print(ANDROID_LOG_ERROR, k_tag, "org.neui.NeuiDialogs is missing");
      g_bridge = nullptr;
      return false;
    }
    g_dialogs = static_cast<jclass>(e->NewGlobalRef(dc));
    e->DeleteLocalRef(dc);
    m_open_dialog  = e->GetStaticMethodID(g_dialogs, "openDialog",
                                          "(IIIZLjava/lang/String;)Lorg/neui/NeuiSurfaceTarget;");
    m_close_dialog = e->GetStaticMethodID(g_dialogs, "closeDialog", "(Lorg/neui/NeuiSurfaceTarget;)V");
    m_show_dialog  = e->GetStaticMethodID(g_dialogs, "showDialog", "(Lorg/neui/NeuiSurfaceTarget;Z)V");
    m_dialog_title = e->GetStaticMethodID(g_dialogs, "setDialogTitle",
                                          "(Lorg/neui/NeuiSurfaceTarget;Ljava/lang/String;)V");
    m_message_box  = e->GetStaticMethodID(g_dialogs, "messageBox",
                                          "(ILjava/lang/String;Ljava/lang/String;[I[Ljava/lang/String;IZII)Z");
    m_dismiss_box  = e->GetStaticMethodID(g_dialogs, "dismissMessageBox", "(I)V");
    m_cancel_box   = e->GetStaticMethodID(g_dialogs, "cancelMessageBox", "(I)V");
    if (!m_open_dialog || !m_close_dialog || !m_show_dialog || !m_dialog_title || !m_message_box ||
        !m_dismiss_box || !m_cancel_box) {
      jni_failed(e);
      __android_log_print(ANDROID_LOG_ERROR, k_tag, "org.neui.NeuiDialogs is missing a method");
      g_bridge = nullptr;
      g_dialogs = nullptr;
      return false;
    }
    // NeuiIme and NeuiClipboard (Stage 5), found here for the same reason.
    jclass ic = e->FindClass("org/neui/NeuiIme");
    jclass cc = ic ? e->FindClass("org/neui/NeuiClipboard") : nullptr;
    if (!ic || !cc) {
      jni_failed(e);
      __android_log_print(ANDROID_LOG_ERROR, k_tag, "org.neui.NeuiIme / NeuiClipboard is missing");
      g_bridge = nullptr;
      g_dialogs = nullptr;
      return false;
    }
    g_ime = static_cast<jclass>(e->NewGlobalRef(ic));
    e->DeleteLocalRef(ic);
    g_clip = static_cast<jclass>(e->NewGlobalRef(cc));
    e->DeleteLocalRef(cc);
    m_ime_publish  = e->GetStaticMethodID(g_ime, "publish", "(IIIILjava/lang/String;IIIIII)V");
    m_ime_caret    = e->GetStaticMethodID(g_ime, "caret", "(IIII)V");
    m_ime_keyboard = e->GetStaticMethodID(g_ime, "keyboard", "(IZ)V");
    m_clip_set     = e->GetStaticMethodID(g_clip, "setClip", "(Ljava/lang/String;Ljava/lang/String;JJZ)Z");
    m_clip_get     = e->GetStaticMethodID(g_clip, "getClip", "()[Ljava/lang/String;");
    m_clip_has     = e->GetStaticMethodID(g_clip, "hasText", "()Z");
    if (!m_ime_publish || !m_ime_caret || !m_ime_keyboard || !m_clip_set || !m_clip_get || !m_clip_has) {
      jni_failed(e);
      __android_log_print(ANDROID_LOG_ERROR, k_tag, "org.neui.NeuiIme / NeuiClipboard is missing a method");
      g_bridge = nullptr;
      g_dialogs = nullptr;
      g_ime = nullptr;
      g_clip = nullptr;
      return false;
    }
    // Stage 7: NeuiFiles, NeuiDnd and NeuiBridge's window-state setters.
    jclass fc = e->FindClass("org/neui/NeuiFiles");
    jclass nc = fc ? e->FindClass("org/neui/NeuiDnd") : nullptr;
    if (!fc || !nc) {
      jni_failed(e);
      __android_log_print(ANDROID_LOG_ERROR, k_tag, "org.neui.NeuiFiles / NeuiDnd is missing");
      g_bridge = nullptr;
      return false;
    }
    g_files = static_cast<jclass>(e->NewGlobalRef(fc));
    e->DeleteLocalRef(fc);
    g_dnd = static_cast<jclass>(e->NewGlobalRef(nc));
    e->DeleteLocalRef(nc);
    m_files_request = e->GetStaticMethodID(g_files, "request",
        "(IZ[Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;ZLjava/lang/String;)Z");
    m_files_cancel  = e->GetStaticMethodID(g_files, "cancel", "(I)V");
    m_files_cache   = e->GetStaticMethodID(g_files, "cacheDir", "()Ljava/lang/String;");
    m_files_name    = e->GetStaticMethodID(g_files, "displayName", "(Ljava/lang/String;)Ljava/lang/String;");
    m_files_type    = e->GetStaticMethodID(g_files, "typeOf", "(Ljava/lang/String;)Ljava/lang/String;");
    m_files_from    = e->GetStaticMethodID(g_files, "copyFromDocument", "(Ljava/lang/String;Ljava/lang/String;)J");
    m_files_to      = e->GetStaticMethodID(g_files, "copyToDocument", "(Ljava/lang/String;Ljava/lang/String;J)Z");
    m_dnd_target    = e->GetStaticMethodID(g_dnd, "setTarget", "(IZ)V");
    m_dnd_verdict   = e->GetStaticMethodID(g_dnd, "verdict", "(II)V");
    m_dnd_release   = e->GetStaticMethodID(g_dnd, "release", "(I)V");
    m_dnd_show      = e->GetStaticMethodID(g_dnd, "showPreview", "(I[BIIIIFF)V");
    m_dnd_hide      = e->GetStaticMethodID(g_dnd, "hidePreview", "()V");
    m_keep_on       = e->GetStaticMethodID(g_bridge, "setKeepScreenOn", "(Z)V");
    m_orientation   = e->GetStaticMethodID(g_bridge, "setRequestedOrientation", "(I)V");
    m_bars          = e->GetStaticMethodID(g_bridge, "setBarsHidden", "(Z)V");
    m_sdk           = e->GetStaticMethodID(g_bridge, "sdkInt", "()I");
    if (!m_files_request || !m_files_cancel || !m_files_cache || !m_files_name || !m_files_type ||
        !m_files_from || !m_files_to || !m_dnd_target || !m_dnd_verdict || !m_dnd_release ||
        !m_dnd_show || !m_dnd_hide || !m_keep_on || !m_orientation || !m_bars || !m_sdk) {
      jni_failed(e);
      __android_log_print(ANDROID_LOG_ERROR, k_tag, "a Stage 7 glue method is missing");
      g_bridge = nullptr;
      g_files = nullptr;
      g_dnd = nullptr;
      return false;
    }
    std::lock_guard<std::mutex> lock(queue_mutex());
    ensure_pipe_locked();
    return true;
  }

  // The UI thread, from nativeStart (once per process, before main()).
  void android_set_assets(JNIEnv* e, jobject asset_manager)
  {
    if (g_asset_ref || !asset_manager) return;
    g_asset_ref = e->NewGlobalRef(asset_manager);
    g_assets = AAssetManager_fromJava(e, g_asset_ref);
    // Fonts, component JSON, sidecars and shader sources by relative name
    // come from the APK too (resource_provider.h, read_file_bytes).
    neui_detail::bundled_bytes_reader() = &read_asset;
  }

  // Any thread (the UI thread, through NeuiBridge.nativePost).
  void android_post(int type, int frame, float a, float b, float c, float d)
  {
    Record r;
    r.type = type; r.frame = frame;
    r.a = a; r.b = b; r.c = c; r.d = d;
    push_record(r);
  }

  void android_post_input(int type, int frame, const int32_t i[6], int64_t t,
                          float a, float b, float c, float d)
  {
    Record r;
    r.type = type; r.frame = frame;
    r.a = a; r.b = b; r.c = c; r.d = d;
    for (int k = 0; k < 6; ++k) r.i[k] = i[k];
    r.t = t;
    push_record(r);
  }

  // The UI thread (NeuiBridge.nativePostIme): an IME edit of the mirror,
  // its text already UTF-8 and its offsets bytes (android_main.cpp converts).
  void android_post_ime(int frame, uint32_t widget, uint32_t epoch, int kind, std::string&& text,
                        const int32_t offs[4], int rel, std::string&& rel_text, int rel_before,
                        int rel_after)
  {
    Record r;
    r.type  = EV_IME_EDIT;
    r.frame = frame;
    r.i[0] = static_cast<int32_t>(widget);
    r.i[1] = static_cast<int32_t>(epoch);
    r.i[2] = kind;
    for (int k = 0; k < 4; ++k) r.i[3 + k] = offs[k];
    r.i[7] = rel;
    r.i[8] = rel_before;
    r.i[9] = rel_after;
    r.text  = std::move(text);
    r.text2 = std::move(rel_text);
    push_record(r);
  }

  // The UI thread (NeuiBridge.nativePostText): EV_DOC.
  void android_post_text(int type, int frame, int a, std::string&& text)
  {
    Record r;
    r.type = type; r.frame = frame;
    r.a = static_cast<float>(a);
    r.text = std::move(text);
    push_record(r);
  }

  // The UI thread (NeuiBridge.nativePostDnd): a drag from another app.
  void android_post_dnd(int frame, int kind, float x, float y, int drop_id, std::string&& mimes,
                        std::string&& text, std::string&& html, std::string&& uris)
  {
    Record r;
    r.type = EV_DND; r.frame = frame;
    r.a = x; r.b = y;
    r.i[0] = kind;
    r.i[1] = drop_id;
    r.text  = std::move(mimes);
    r.text2 = std::move(text);
    r.text3 = std::move(html);
    r.text4 = std::move(uris);
    push_record(r);
  }

  void android_main_returned(int code)
  {
    // A document the client wrote just before main() returned still reaches
    // its document: the write-backs inotify has are done now, before the
    // process exits - within 3 s in all (d/android.h), so a slow provider
    // cannot keep a finished app alive.
    drain_inotify();
    if (neui_detail::android_documents_pending()) {
      g_copy_deadline_ms = now_ms() + 3000;
      neui_detail::android_flush_documents(&copy_time_left);
      int left = 0;
      for (auto& kv : neui_detail::android_documents()) {
        if (kv.second.pending) ++left;
        if (kv.second.state == NEUI_ANDROID_DOC_FAILED)
          __android_log_print(ANDROID_LOG_WARN, k_tag, "at exit: a write-back failed or ran out of time");
      }
      if (left > 0)
        __android_log_print(ANDROID_LOG_WARN, k_tag, "at exit: %d write-back(s) not done within 3 s", left);
      g_copy_deadline_ms = 0;
    }
    JNIEnv* e = env();
    if (!e || !g_bridge) return;
    e->CallStaticVoidMethod(g_bridge, m_main_returned, static_cast<jint>(code));
    jni_failed(e);
  }

  // ---- Platform seam ------------------------------------------------------------------

  // On the neui thread (the first Session): the looper and the vsync source
  // belong to the thread that runs the loop. The configuration is read here
  // once, so the first frame already has the right palette, text scale and
  // reduced motion; later changes come as EV_CONFIG records.
  void platform_init()
  {
    static bool inited = false;
    if (inited) return;
    inited = true;
    g_looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
    {
      std::lock_guard<std::mutex> lock(queue_mutex());
      ensure_pipe_locked();
    }
    // Without a callback the ident is what pollOnce returns for the pipe;
    // ALLOW_NON_CALLBACKS above is what permits that (Stage 0, item 6).
    if (g_looper && g_pipe[0] >= 0)
      ALooper_addFd(g_looper, g_pipe[0], IDENT_WAKE, ALOOPER_EVENT_INPUT, nullptr, nullptr);
    if (const char* v = getenv("NEUI_ANDROID_IME_LOG")) g_ime_log = v[0] == '1';
    neui_detail::metrics_add_measure_seam(&metrics_measure_android);
    neui_detail::metrics_add_safe_area_seam(&metrics_safe_area_android);
    // NEUI_API_ANDROID (added, not assigned).
    neui_detail::android_add_seams(&android_seams_of_platform());
    // File-dialog paths: what an earlier process left in the cache is stale
    // (d/android.h); writes to the paths this one hands out are watched.
    if (!cache_dir().empty()) {
      remove_tree(neui_detail::path_join(cache_dir(), "neui-docs"));
      remove_tree(neui_detail::path_join(cache_dir(), "neui-drop"));
    }
    g_inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (g_looper && g_inotify >= 0)
      ALooper_addFd(g_looper, g_inotify, IDENT_INOTIFY, ALOOPER_EVENT_INPUT, nullptr, nullptr);
    if (JNIEnv* e = env()) {
      if (g_bridge) {
        const bool night = e->CallStaticBooleanMethod(g_bridge, m_night) != JNI_FALSE;
        if (!jni_failed(e)) neui_detail::theme_apply_android_night(night);
        const float fs = e->CallStaticFloatMethod(g_bridge, m_font_scale);
        if (!jni_failed(e)) apply_font_scale(fs);
        const float as = e->CallStaticFloatMethod(g_bridge, m_anim_scale);
        if (!jni_failed(e)) g_reduced_motion = as == 0.0f;
      }
    }
  }

  neui_render_backend_t* platform_get_backend()
  {
    return neui_hwui_backend::get_backend();
  }

  void platform_create_appwindow(Session* session, uint32_t widget_index, WidgetData& wd)
  {
    create_frame(session, widget_index, wd, FRAME_APPWINDOW);
  }

  // Standalone only (plans decision 5): a PLUGWINDOW takes the Activity's
  // surface like an APPWINDOW but does not keep run() running.
  void platform_create_plugwindow(Session* session, uint32_t widget_index, WidgetData& wd)
  {
    create_frame(session, widget_index, wd, FRAME_PLUGWINDOW);
  }

  // An android.app.Dialog window with a surface and a renderer of its own
  // (create_frame). The owner needs no native link: the window manager puts
  // the newest window on top, and a modal show blocks the owner's input both
  // in the window manager (a touch-modal, focused dialog window) and here
  // (platform_set_window_enabled).
  void platform_create_dialog(Session* session, uint32_t widget_index, WidgetData& wd,
                              void* /*owner_native*/)
  {
    create_frame(session, widget_index, wd, FRAME_DIALOG);
  }

  void platform_destroy_window(WidgetData& wd)
  {
    if (!wd.native_handle) return;
    teardown_window(static_cast<AndroidFrame*>(wd.native_handle), &wd);
  }

  // A DIALOG's window is shown / hidden (NeuiDialogs.showDialog); the
  // Activity's surface is always there while the Activity is.
  static void show_dialog_window(AndroidFrame* f, bool show)
  {
    if (!f || !f->is_dialog || !f->target || !g_dialogs) return;
    if (JNIEnv* e = env()) {
      e->CallStaticVoidMethod(g_dialogs, m_show_dialog, f->target, show ? JNI_TRUE : JNI_FALSE);
      jni_failed(e);
    }
  }

  void platform_show_window(void* native_handle)
  {
    if (!native_handle) return;
    auto* f = static_cast<AndroidFrame*>(native_handle);
    f->needs_paint = true;
    show_dialog_window(f, true);
  }

  void platform_hide_window(void* native_handle)
  {
    show_dialog_window(static_cast<AndroidFrame*>(native_handle), false);
  }

  // The owner of a modal DIALOG: its input records are dropped while the
  // dialog's show runs (drain_queue, frame_blocked - worked out from the
  // dialogs, not from this call). The window manager already routes touches
  // and keys to the dialog's window; this also covers records queued before
  // it opened. Being disabled ends what is in flight on the owner first
  // (reset_input: a held press gets its UP and GESTURE_END, an armed long
  // press is forgotten), since its release will not get through.
  void platform_set_window_enabled(void* native_handle, bool enabled)
  {
    if (!native_handle || enabled) return;
    reset_input(static_cast<AndroidFrame*>(native_handle));   // client code: nothing after it
  }

  // Focus follows the windows on Android: the newest one has it.
  void platform_activate_window(void* /*native_handle*/) {}

  // The Activity's title (what the recents screen shows); a DIALOG's is its
  // window's title (no title bar is drawn: what accessibility and the window
  // manager see).
  void platform_set_window_title(void* native_handle, const char* text)
  {
    auto* f = static_cast<AndroidFrame*>(native_handle);
    if (!f || !f->target) return;
    JNIEnv* e = env();
    if (!e || !g_bridge) return;
    jstring s = neui_hwui_backend::new_jstring(e, text ? text : "");
    if (jni_failed(e) || !s) return;
    if (f->is_dialog) {
      if (g_dialogs) e->CallStaticVoidMethod(g_dialogs, m_dialog_title, f->target, s);
    } else {
      e->CallStaticVoidMethod(g_bridge, m_set_title, s);
    }
    jni_failed(e);
    e->DeleteLocalRef(s);
  }

  // The frame is the Activity's surface: its size and position are the
  // window manager's (RESIZE reports them), as on iOS.
  void platform_set_window_pos(void* /*native_handle*/, int /*x*/, int /*y*/, int /*w*/, int /*h*/,
                               uint32_t /*dpi*/) {}

  // Synchronous, as on Linux and the web.
  void platform_post_close(void* native_handle)
  {
    if (native_handle) handle_close(static_cast<AndroidFrame*>(native_handle));
  }

  float platform_get_scale_factor(void* native_handle)
  {
    if (!native_handle) return 1.0f;
    const float s = static_cast<AndroidFrame*>(native_handle)->density;
    return s > 0.0f ? s : 1.0f;
  }

  // A new invalidation also re-opens the dropped-frame budget (paint_window).
  void platform_invalidate(void* native_handle)
  {
    if (!native_handle) return;
    auto* f = static_cast<AndroidFrame*>(native_handle);
    f->needs_paint = true;
    f->dropped_in_a_row = 0;
  }

  // Partial repaint (Stage 6): the rect joins the frame's damage, unless a
  // full repaint is pending anyway. Window units = logical px (no frame zoom
  // on Android).
  void platform_invalidate_rect(void* native_handle, int x, int y, int w, int h)
  {
    if (!native_handle) return;
    auto* f = static_cast<AndroidFrame*>(native_handle);
    f->dropped_in_a_row = 0;
    if (f->needs_paint) return;
    f->damage.add({ x, y, w, h });
  }

  // Paint now. Presents outside the vsync pacing, which is fine for the rare
  // geometry query this exists for.
  void platform_force_paint(void* native_handle)
  {
    auto* f = static_cast<AndroidFrame*>(native_handle);
    if (!f || g_in_paint || !f->has_surface) return;
    paint_window(f);
  }

  bool platform_run()
  {
    platform_init();
    g_quit = false;
    ++g_loop_depth;
    while (!g_quit && g_appwindow_count > 0) loop_turn(-1);
    --g_loop_depth;
    return true;
  }

  // Non-blocking: dispatch what the looper has (the pipe, a vsync callback),
  // drain, run the timers and paint now - a client's own loop paces itself.
  bool platform_pump_once()
  {
    platform_init();
    int fd = 0, events = 0;
    void* data = nullptr;
    const int id = ALooper_pollOnce(0, &fd, &events, &data);
    if (id == IDENT_WAKE) drain_pipe();
    if (id == IDENT_INOTIFY || neui_detail::android_documents_pending()) service_documents();
    drain_queue();
    service_timers();
    g_vsync_due = false;
    g_vsync_ns = 0;   // not paced by a vsync: "now"
    flush_pending_paints();
    ime_sync_all();
    return !g_quit;
  }

  // The nested loop of a modal DIALOG's show and popup_menu: the same loop as
  // run(), on the same stack, until the flag is cleared (a record, a timer or
  // a paint handler did) or the last APPWINDOW closed. It sleeps like run()
  // does - no polling: a flag cleared without a record behind it
  // (close_tree_popup from a timer) wakes it through platform_wake_event_pump.
  bool platform_run_modal_until(bool* keep_running)
  {
    platform_init();
    drag_yield_to_nested_loop();   // a nested loop begins: an in-app drag ends (LEAVE: client code)
    ++g_loop_depth;
    while (keep_running && *keep_running && !g_quit && !g_ending) loop_turn(-1, keep_running);
    --g_loop_depth;
    // The loop it returns to may have records waiting that this one left.
    wake();
    return !g_quit;
  }

  // The byte makes the current sleep end now, so a nested loop re-tests its
  // flag.
  void platform_wake_event_pump() { wake(); }

  // DAW embedding is deferred on Android (plans "Owner decisions"): no foreign
  // parent to embed into.
  void platform_set_embed_parent(Session* session, uint32_t widget_index, void* native_parent)
  {
    if (!session) return;
    auto* wd = session->get_widget(widget_index);
    if (wd) wd->embed_parent = reinterpret_cast<uintptr_t>(native_parent);
  }
  int  platform_embed_event_fd(void* /*native_handle*/) { return -1; }
  void platform_embed_pump_and_tick(void* /*native_handle*/) {}

  // ---- Menu bar ----------------------------------------------------------------------
  // The in-frame band, as on Linux and the web: Session paints it and its
  // cascade and routes their input (host.cpp); this layer only feeds the
  // pointer and the keys. It sits below the status bar (menubar_band_top),
  // and the frame's top inset is the status bar plus the band. Menu items
  // are model-only here, so every structural call is a no-op; create returns
  // a non-null sentinel so the model populates (as on Linux).
  bool  platform_menubar_in_frame()                                                     { return true; }
  int   platform_frame_extra_top_inset(void* nh, bool /*has_menubar*/)
  {
    auto* f = static_cast<AndroidFrame*>(nh);
    return f && f->target ? f->ins_t : 0;
  }
  void* platform_menubar_create(uint32_t /*widget_id*/)                                 { return reinterpret_cast<void*>(0x1); }
  void  platform_menubar_destroy(void* /*hmenu*/)                                       {}
  void  platform_menubar_attach(void* frame, void* /*hmenu*/)
  {
    if (frame) platform_invalidate(frame);
  }
  void  platform_menubar_refresh(void* frame)
  {
    if (frame) platform_invalidate(frame);
  }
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

  // The launcher icon is the APK's; there is no per-window icon.
  void platform_set_window_icon(WidgetData& /*wd*/, const char* /*path*/) {}
  // The window manager sizes the Activity.
  void platform_apply_size_constraints(void* /*nh*/, int /*minw*/, int /*minh*/,
                                       int /*maxw*/, int /*maxh*/) {}

  // ---- Images: vendored stb_image ----------------------------------------------------
  // A relative path is looked up among the APK's assets first (the examples'
  // images are packed there under the names the other platforms find next to
  // the executable), then on the file system. The @2x / @3x variants need
  // nothing here: AssetStore asks for each candidate name in turn.
  uint8_t* platform_load_image(const char* path, uint32_t* width_out, uint32_t* height_out)
  {
    std::string bytes;
    if (read_asset(path, bytes))
      return neui_detail::load_image_bgra8_stb_memory(reinterpret_cast<const uint8_t*>(bytes.data()),
                                                      bytes.size(), width_out, height_out);
    return neui_detail::load_image_bgra8_stb(path, width_out, height_out);
  }
  uint8_t* platform_load_image_bytes(const uint8_t* data, size_t len,
                                     uint32_t* width_out, uint32_t* height_out)
  {
    return neui_detail::load_image_bgra8_stb_memory(data, len, width_out, height_out);
  }
  void platform_free_image(uint8_t* pixels)
  {
    neui_detail::free_image_bgra8_stb(pixels);
  }

  // ---- Clipboard: ClipboardManager (org.neui.NeuiClipboard) --------------------------
  // From the neui thread (plans decision 7). ClipData carries plain text and
  // HTML; every other format of a written item (text/uri-list, a custom MIME)
  // is kept in-process under the serial number the clip carries in its
  // ClipDescription extras, and read back whole while that clip is still the
  // system's (hosts/shared/android/clipboard_android.h). Android 10+ refuses
  // a read while the app's window has no input focus: that reads as empty.
  // No PRIMARY selection on Android.

  namespace
  {
    struct OwnClip
    {
      int64_t serial = 0;
      neui_detail::DataItem item;
    };
    OwnClip& own_clip() { static auto* c = new OwnClip(); return *c; }   // immortal, as frames()
    int64_t g_clip_serial = 0;
    // Drawn once per process: the serial alone counts from 1 in every neui
    // app (clipboard_android.h, android_clip_is_ours).
    int64_t clip_nonce()
    {
      static int64_t n = 0;
      while (n == 0) {
        std::random_device rd;
        n = (static_cast<int64_t>(rd()) << 32) ^ static_cast<int64_t>(rd());
      }
      return n;
    }

    // `len` bytes of UTF-8 as a Java string - embedded NULs included (the
    // backend's new_jstring stops at the first).
    jstring jstring_of(JNIEnv* e, const std::string& utf8)
    {
      std::vector<uint16_t> u;
      neui_detail::ime_utf8_to_utf16(utf8, u, nullptr, 0);
      static const jchar k_empty = 0;
      jstring js = e->NewString(u.empty() ? &k_empty : reinterpret_cast<const jchar*>(u.data()),
                                static_cast<jsize>(u.size()));
      if (jni_failed(e)) return nullptr;
      return js;
    }

    // A copy from a field marked NEUI_ATTR_PASSWORD (the focused text widget
    // of any frame): the clip is flagged sensitive (API 33+), so the system's
    // clipboard preview does not show it.
    bool copying_from_password()
    {
      for (auto& kv : frames()) {
        Session* s = kv.second->session;
        if (!s) continue;
        const uint32_t fw = s->_focused_widget;
        if (fw == 0 || !s->_widgets.exists(fw)) continue;
        auto& wd = s->_widgets[fw];
        if (wd.is_text_input() && wd.attrs && wd.attrs->get_int(NEUI_ATTR_PASSWORD, 0) != 0) return true;
      }
      return false;
    }

    std::string utf8_of(JNIEnv* e, jstring js)
    {
      std::string out;
      if (!js) return out;
      const jsize n = e->GetStringLength(js);
      std::vector<uint16_t> u(static_cast<size_t>(n));
      if (n > 0) e->GetStringRegion(js, 0, n, reinterpret_cast<jchar*>(u.data()));
      neui_detail::ime_utf16_to_utf8(u.data(), static_cast<int>(n), out, nullptr, 0);
      return out;
    }

    // The system clip: its text (or the text of its HTML), its HTML, and the
    // serial neui wrote into it (0 = another app's). False = no clip, or the
    // read was refused.
    struct ClipIn { bool has_text = false, has_html = false; std::string text, html; int64_t serial = 0, nonce = 0; };

    bool clip_read(ClipIn& in)
    {
      JNIEnv* e = env();
      if (!e || !g_clip) return false;
      auto arr = static_cast<jobjectArray>(e->CallStaticObjectMethod(g_clip, m_clip_get));
      if (jni_failed(e) || !arr) return false;
      const jsize n = e->GetArrayLength(arr);
      auto at = [&](jsize i, std::string& out) {
        if (i >= n) return false;
        auto js = static_cast<jstring>(e->GetObjectArrayElement(arr, i));
        if (!js) return false;
        out = utf8_of(e, js);
        e->DeleteLocalRef(js);
        return true;
      };
      in.has_text = at(0, in.text);
      in.has_html = at(1, in.html);
      std::string serial, nonce;
      if (at(2, serial)) in.serial = std::strtoll(serial.c_str(), nullptr, 10);
      if (at(3, nonce)) in.nonce = std::strtoll(nonce.c_str(), nullptr, 10);
      e->DeleteLocalRef(arr);
      return in.has_text || in.has_html;
    }

    bool clip_write(const neui_detail::DataItem& item)
    {
      JNIEnv* e = env();
      if (!e || !g_clip) return false;
      const auto o = neui_detail::android_clip_out(item);
      if (!o.has_text && !o.has_html && !o.others) return false;
      const int64_t serial = ++g_clip_serial;
      // No text (an HTML-only item): null, and the Java side derives a plain
      // text from the HTML, so another app does not paste "".
      jstring jt = o.has_text ? jstring_of(e, o.text) : nullptr;
      jstring jh = o.has_html ? jstring_of(e, o.html) : nullptr;
      const jboolean ok = e->CallStaticBooleanMethod(g_clip, m_clip_set, jt, jh, static_cast<jlong>(serial),
                                                     static_cast<jlong>(clip_nonce()),
                                                     copying_from_password() ? JNI_TRUE : JNI_FALSE);
      const bool written = !jni_failed(e) && ok == JNI_TRUE;
      if (jt) e->DeleteLocalRef(jt);
      if (jh) e->DeleteLocalRef(jh);
      if (written) {
        own_clip().serial = serial;
        own_clip().item = neui_detail::DataItem{};
        item.for_each_format([&](const std::string& mime, const std::vector<uint8_t>& bytes) {
          own_clip().item.set_format(mime, bytes.data(), static_cast<uint32_t>(bytes.size()));
        });
      }
      return written;
    }
  }

  bool platform_clipboard_set_text(const char* utf8, uint32_t length)
  {
    neui_detail::DataItem it;
    it.set_format(NEUI_MIME_TEXT, utf8 ? utf8 : "", utf8 ? length : 0u);
    return clip_write(it);
  }

  int platform_clipboard_get_text(char* buf, int buflen)
  {
    ClipIn in;
    if (!clip_read(in) || !in.has_text) return neui_detail::android_clip_copy_text(nullptr, 0, buf, buflen);
    return neui_detail::android_clip_copy_text(in.text.data(), in.text.size(), buf, buflen);
  }

  bool platform_clipboard_has_text()
  {
    JNIEnv* e = env();
    if (!e || !g_clip) return false;
    const jboolean b = e->CallStaticBooleanMethod(g_clip, m_clip_has);
    return !jni_failed(e) && b == JNI_TRUE;
  }

  void platform_clipboard_set_primary(const char* /*u*/, uint32_t /*l*/)      {}
  int  platform_clipboard_get_primary(char* /*b*/, int /*n*/)                 { return 0; }

  bool platform_clipboard_write_item(const neui_detail::DataItem& item)
  {
    return clip_write(item);
  }

  bool platform_clipboard_read_item(neui_detail::DataItem& item)
  {
    ClipIn in;
    if (!clip_read(in)) return false;
    if (neui_detail::android_clip_is_ours(own_clip().serial, clip_nonce(), in.serial, in.nonce)) {
      // Our own clip: every format it was written with.
      bool any = false;
      own_clip().item.for_each_format([&](const std::string& mime, const std::vector<uint8_t>& bytes) {
        item.set_format(mime, bytes.data(), static_cast<uint32_t>(bytes.size()));
        any = true;
      });
      if (any) return true;
    }
    if (in.has_text) item.set_format(NEUI_MIME_TEXT, in.text.data(), static_cast<uint32_t>(in.text.size()));
    if (in.has_html) item.set_format(NEUI_MIME_HTML, in.html.data(), static_cast<uint32_t>(in.html.size()));
    return in.has_text || in.has_html;
  }

  // ---- Drag and drop (Stage 7) --------------------------------------------------------
  // Drop target: the frame's view answers Android's drag events while the frame
  // is registered (org.neui.NeuiDnd; handle_dnd). Drag source: an in-app drag
  // that takes over the pointer stream it was started from (below); dragging
  // out to another app is deferred (plans "Deferred").

  bool platform_dnd_register_window(void* native_handle, void* /*session_ptr*/,
                                    uint32_t /*frame_widget_id*/)
  {
    auto* f = static_cast<AndroidFrame*>(native_handle);
    if (!f || !g_dnd) return false;
    JNIEnv* e = env();
    if (!e) return false;
    e->CallStaticVoidMethod(g_dnd, m_dnd_target, static_cast<jint>(f->id), JNI_TRUE);
    if (jni_failed(e)) return false;
    f->drop_target = true;
    return true;
  }

  void platform_dnd_accepted_formats_changed(void*, void*, uint32_t) {}   // no per-type registration

  void platform_dnd_unregister_window(void* native_handle)
  {
    auto* f = static_cast<AndroidFrame*>(native_handle);
    if (!f || !f->drop_target) return;
    f->drop_target = false;
    if (g_dnd_over == f->id) g_dnd_over = 0;   // the frame is going: no LEAVE
    if (JNIEnv* e = env()) {
      e->CallStaticVoidMethod(g_dnd, m_dnd_target, static_cast<jint>(f->id), JNI_FALSE);
      jni_failed(e);
    }
  }

  // The in-app drag's preview: premultiplied pixels, shown by the UI thread
  // over the frame's view and moved with the pointer there (NeuiDnd).
  struct AndroidDragPreview
  {
    std::vector<uint8_t> rgba;   // premultiplied RGBA (Bitmap.copyPixelsFromBuffer's order)
    uint32_t w_px = 0, h_px = 0;
    float    scale = 1.0f;       // the asset's pixels per logical px
  };

  void* platform_make_drag_preview(const uint8_t* bgra_premul, uint32_t w_px, uint32_t h_px, float scale)
  {
    if (!bgra_premul || w_px == 0 || h_px == 0) return nullptr;
    auto* p = new AndroidDragPreview();
    const size_t n = static_cast<size_t>(w_px) * h_px;
    p->rgba.resize(n * 4);
    for (size_t i = 0; i < n; ++i) {   // BGRA -> RGBA, still premultiplied
      p->rgba[i * 4 + 0] = bgra_premul[i * 4 + 2];
      p->rgba[i * 4 + 1] = bgra_premul[i * 4 + 1];
      p->rgba[i * 4 + 2] = bgra_premul[i * 4 + 0];
      p->rgba[i * 4 + 3] = bgra_premul[i * 4 + 3];
    }
    p->w_px = w_px;
    p->h_px = h_px;
    p->scale = scale > 0.0f ? scale : 1.0f;
    return p;
  }

  namespace
  {
    // Hands a preview to the UI thread for frame `frame` (null: none).
    void show_drag_preview(int frame, const AndroidDragPreview* p, int hot_x, int hot_y)
    {
      JNIEnv* e = env();
      AndroidFrame* f = find_frame(frame);
      if (!e || !g_dnd || !f) return;
      if (!p) {
        e->CallStaticVoidMethod(g_dnd, m_dnd_hide);
        jni_failed(e);
        return;
      }
      jbyteArray px = e->NewByteArray(static_cast<jsize>(p->rgba.size()));
      if (jni_failed(e) || !px) return;
      e->SetByteArrayRegion(px, 0, static_cast<jsize>(p->rgba.size()),
                            reinterpret_cast<const jbyte*>(p->rgba.data()));
      // On screen: the asset's logical size at the frame's density.
      const float dens = f->density > 0.0f ? f->density : 1.0f;
      const float k = dens / p->scale;
      const auto w = static_cast<jint>(std::lround(static_cast<double>(p->w_px) * k));
      const auto h = static_cast<jint>(std::lround(static_cast<double>(p->h_px) * k));
      e->CallStaticVoidMethod(g_dnd, m_dnd_show, static_cast<jint>(frame), px,
                              static_cast<jint>(p->w_px), static_cast<jint>(p->h_px), w > 0 ? w : 1,
                              h > 0 ? h : 1, hot_x >= 0 ? static_cast<jfloat>(hot_x * dens) : -1.0f,
                              hot_y >= 0 ? static_cast<jfloat>(hot_y * dens) : -1.0f);
      jni_failed(e);
      e->DeleteLocalRef(px);
    }
  }

  bool platform_dnd_update_drag_preview(void* preview_native, int hot_x, int hot_y)
  {
    std::unique_ptr<AndroidDragPreview> p(static_cast<AndroidDragPreview*>(preview_native));
    if (!p || !g_drag || !g_drag->running) return false;
    show_drag_preview(g_drag->frame, p.get(), hot_x, hot_y);
    return true;
  }

  // An in-app drag: blocking, a nested loop until the pointer that started it
  // is released (the drop), the stream is cancelled, Escape or Back. It takes
  // over that pointer stream - the touch classifier's gesture (or the mouse
  // press) the client called this from: the classifier forgets the gesture
  // and the pressed widget is cleared without an UP or a CLICK (as a desktop
  // OS drag loop swallows the release). Targets are the drop targets of the
  // frame it started in: a touch stream stays with its window on Android.
  // Called with nothing held (no touch, no mouse button), it returns NONE at
  // once, as a desktop drag ends when the button is already up. Returns the
  // negotiated action, NONE when cancelled or refused.
  uint32_t platform_dnd_begin_drag(void* native_handle, neui_detail::DataItem* item,
                                   uint32_t allowed_actions, void* preview_native,
                                   int hot_x, int hot_y)
  {
    std::unique_ptr<AndroidDragPreview> preview(static_cast<AndroidDragPreview*>(preview_native));
    auto* f = static_cast<AndroidFrame*>(native_handle);
    if (!f || !item || !f->session || g_drag || g_ending || g_quit || frame_blocked(f)) return 0;
    if (g_in_paint) {   // a paint never runs a nested loop of its own making
      __android_log_print(ANDROID_LOG_WARN, k_tag, "begin_drag during paint refused");
      return 0;
    }
    const bool touch = f->gesture.active();
    const bool mouse = (f->mouse_buttons & neui_detail::android_input::kButtonPrimary) != 0;
    if (!touch && !mouse) return 0;
    AppDrag d;
    d.frame   = f->id;
    d.item    = item;
    d.allowed = allowed_actions ? allowed_actions : (NEUI_DND_ACTION_COPY | NEUI_DND_ACTION_MOVE);
    d.mouse   = !touch;
    d.buttons = f->mouse_buttons;
    item->for_each_mime([&](const std::string& m) { d.mimes.push_back(m); });
    for (auto& m : d.mimes) d.fmts.push_back(m.c_str());
    // The stream is the drag's from here: the classifier forgets it (no
    // actions), the press ends without an UP, no long press fires.
    f->gesture.reset();
    f->session->set_pressed(0);
    const int src_id = f->id;
    if (preview) show_drag_preview(src_id, preview.get(), hot_x, hot_y);
    g_drag = &d;
    ++g_loop_depth;
    while (d.running && !g_quit && !g_ending) loop_turn(-1, &d.running);
    --g_loop_depth;
    const bool ended_under = d.running;   // the loop ended under the drag (quit, session end)
    d.running = false;
    g_drag = nullptr;
    wake();   // records this loop left are the outer loop's
    // Whatever ended it, the stream is the frame's again and the preview -
    // also one update_drag_preview made for a drag begun without - goes, also
    // when the source frame is gone.
    drag_release_stream(&d);
    if (ended_under) dnd_out();
    return ended_under ? 0 : d.result;
  }

  // Cursors: the mouse pointer's PointerIcon over the frame's view. Only a
  // change crosses to the UI thread.
  void platform_set_cursor(int kind)
  {
    static int current = -1;
    const int type = neui_detail::android_pointer_icon(kind);
    if (type == current) return;
    current = type;
    JNIEnv* e = env();
    if (!e || !g_bridge) return;
    e->CallStaticVoidMethod(g_bridge, m_pointer_icon, static_cast<jint>(type));
    jni_failed(e);
  }

  // Relative pointer: deferred (plans "Deferred").
  bool platform_supports_relative_pointer()                 { return false; }
  bool platform_begin_relative_pointer(void*, int*, int*)   { return false; }
  void platform_end_relative_pointer(void*, int, int)       {}

  // NEUI_ATTR_UI_SCALE is deferred (plans "Deferred").
  bool platform_supports_ui_scale() { return false; }
  // The tree popup's input is routed here (touch, mouse, keys), so
  // popup_menu is the shared tree popup and popup_tree_menu works.
  bool platform_supports_tree_popup() { return true; }

  // Popup surfaces wait for the portable in-frame backing (plans decision 5).
  bool platform_supports_popup_surface() { return false; }

  void platform_get_work_area(void* /*near_native*/, int* x, int* y, int* w, int* h)
  {
    // A plausible box rather than zeros: the contract is that clamping never
    // collapses to 0x0.
    if (x) *x = 0;
    if (y) *y = 0;
    if (w) *w = 1024;
    if (h) *h = 768;
  }

  void platform_client_to_screen(void* /*native_handle*/, int lx, int ly, int* sx, int* sy)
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

  // Client timers (NEUI_API_TIMER): deadlines in the pollOnce timeout.
  void platform_timer_start(Session* session, uint32_t interval_ms)
  {
    if (!session || interval_ms == 0) return;
    auto& t = client_timer_sessions()[session];
    // Setting the interval it already runs at leaves the phase alone.
    if (t.interval_ms == interval_ms && t.next_ms != 0) return;
    t.interval_ms = interval_ms;
    t.next_ms     = now_ms() + interval_ms;
    wake();
  }

  void platform_timer_stop(Session* session)
  {
    if (session) client_timer_sessions().erase(session);
  }

  // Accessibility: TalkBack is deferred (plans "Deferred"). Declarations are
  // stored and go unread.
  void platform_a11y_notify(void*, uint32_t, int)       {}
  void platform_a11y_announce(void*, const char*, bool) {}
  bool platform_a11y_is_listening()                     { return false; }

  void platform_start_toast_animation(void* native_handle)
  {
    if (!native_handle) return;
    static_cast<AndroidFrame*>(native_handle)->toast_anim = true;
    arm_heartbeat();
  }

  void platform_stop_toast_animation(void* native_handle)
  {
    if (native_handle) static_cast<AndroidFrame*>(native_handle)->toast_anim = false;
  }

  void platform_set_animation_timer(void* native_handle, uint32_t interval_ms)
  {
    if (!native_handle) return;
    auto* f = static_cast<AndroidFrame*>(native_handle);
    f->clock_anim = interval_ms != 0;
    if (f->clock_anim) arm_heartbeat();
  }

  // The system's reduce-motion: an animator duration scale of 0 (Developer
  // options, or Accessibility > Remove animations).
  bool platform_reduced_motion() { return g_reduced_motion; }

  uint64_t platform_now_ms() { return now_ms(); }

  // An AlertDialog (NeuiDialogs.messageBox), blocking: the nested loop runs
  // until its EV_MSGBOX record arrives. The buttons are the Win32 set mapped
  // by meaning (dialog_android.h, android_msgbox); Back returns the box's
  // cancel result. The owner frame's input is dropped meanwhile, as on Linux.
  // 0 = failure per the contract, and what a box returns when the app quits
  // under it (the box is taken down then).
  int platform_message_box(void* native_handle, const char* text, const char* caption,
                           uint32_t flags)
  {
    auto* f = static_cast<AndroidFrame*>(native_handle);
    // The session is ending (asked from an APP_QUIT handler as the last
    // Activity finishes): no window can show it, nobody can answer.
    if (!f || !g_dialogs || g_ending) return 0;
    JNIEnv* e = env();
    if (!e) return 0;
    // A nested loop begins: an in-app drag ends, and its LEAVE is client code
    // that may close the owner - looked up again by id. Then what is in
    // flight on the owner ends: its release will not get through while the
    // box is up (client code too).
    const int owner_id = f->id;
    drag_yield_to_nested_loop();
    if (!(f = find_frame(owner_id))) return 0;
    reset_input(f);
    if (!(f = find_frame(owner_id))) return 0;
    const auto m = neui_detail::android_msgbox(flags);
    const int token = g_next_box_token++;
    jintArray ids = e->NewIntArray(3);
    if (jni_failed(e) || !ids) return 0;
    const jint idv[3] = { m.id[0], m.id[1], m.id[2] };
    e->SetIntArrayRegion(ids, 0, 3, idv);
    jobjectArray labels = string_array(e, m.label, 3);
    jstring jcap = neui_hwui_backend::new_jstring(e, caption ? caption : "");
    if (jni_failed(e)) jcap = nullptr;
    jstring jtext = neui_hwui_backend::new_jstring(e, text ? text : "");
    if (jni_failed(e)) jtext = nullptr;
    PendingBox box;
    box.session = f->session;
    pending_boxes()[token] = &box;
    bool shown = false;
    if (labels) {
      // False: the Java side refuses too (the session is ending there).
      const jboolean ok = e->CallStaticBooleanMethod(g_dialogs, m_message_box, static_cast<jint>(token),
                                                     jcap, jtext, ids, labels,
                                                     static_cast<jint>(m.back_result),
                                                     m.cancel_on_outside ? JNI_TRUE : JNI_FALSE,
                                                     static_cast<jint>(m.default_slot),
                                                     static_cast<jint>(m.icon));
      shown = !jni_failed(e) && ok == JNI_TRUE;
    }
    if (jtext) e->DeleteLocalRef(jtext);
    if (jcap) e->DeleteLocalRef(jcap);
    if (labels) e->DeleteLocalRef(labels);
    e->DeleteLocalRef(ids);
    if (!shown) {
      pending_boxes().erase(token);
      return 0;
    }
    // The owner's input is blocked while the box waits (frame_blocked); by id
    // afterwards: a handler running in the loop may close it.
    ++f->boxes_open;
    ++g_loop_depth;
    while (box.waiting && !g_quit && !g_ending) loop_turn(-1, &box.waiting);
    --g_loop_depth;
    pending_boxes().erase(token);
    wake();   // records this loop left are the outer loop's
    if (box.waiting) {
      // Nobody answered (the app is quitting, or the last Activity finished):
      // the box goes, no result.
      if (JNIEnv* e2 = env()) {
        e2->CallStaticVoidMethod(g_dialogs, m_dismiss_box, static_cast<jint>(token));
        jni_failed(e2);
      }
      box.result = 0;
    }
    if (AndroidFrame* g = find_frame(owner_id))
      if (g->boxes_open > 0) --g->boxes_open;
    return box.result;
  }

  // The system's document picker (the Storage Access Framework, org.neui.NeuiFiles),
  // blocking like a message box: the nested loop runs until the picker's
  // EV_DOC record arrives. An opened document is copied to
  // <cache>/neui-docs/<n>/<its name> and that path is handed out; a save hands
  // out such a path for the document the picker created (empty). Every path
  // stays linked to its document (android_api.h: a write the client closes,
  // or a rename onto it, is copied back at the next loop turn;
  // NEUI_API_ANDROID::commit_document does it at once).
  //
  // -1: no picker could be shown - no frame, the session ending, another
  // picker open, NEUI_FD_DIRECTORY (a folder is a tree URI with no path to
  // give), no picker app on the device. 0: cancelled, also when the session
  // ends under the picker (the last Activity finished: nobody can answer), or
  // when no picked document could be read.
  int platform_file_dialog(void* native_handle, int save, const neui_file_dialog_t* desc,
                           neui_file_path_cb cb, void* userdata)
  {
    auto* f = static_cast<AndroidFrame*>(native_handle);
    if (!f || !g_files || g_ending || g_quit || !pending_docs().empty()) return -1;
    if (!save && desc && (desc->flags & NEUI_FD_DIRECTORY)) return -1;
    JNIEnv* e = env();
    if (!e || cache_dir().empty()) return -1;
    // A nested loop begins: an in-app drag ends, and its LEAVE is client code
    // that may close the owner - looked up again by id (gone: no dialog, -1).
    // Then what is in flight on the owner ends (as for a message box).
    const int owner_id = f->id;
    drag_yield_to_nested_loop();
    if (!(f = find_frame(owner_id))) return -1;
    reset_input(f);
    if (!(f = find_frame(owner_id))) return -1;

    const std::vector<std::string> mimes = save ? std::vector<std::string>()
                                                : neui_detail::android_filter_mimes(desc);
    const std::string title = save ? neui_detail::android_save_title(desc) : std::string();
    const std::string save_mime = save ? neui_detail::android_save_mime(title) : std::string();
    const bool multiple = !save && desc && (desc->flags & NEUI_FD_MULTISELECT);
    // EXTRA_INITIAL_URI takes a document URI; a file system path means
    // nothing to the picker.
    const std::string initial = desc && desc->initial_dir && !std::strncmp(desc->initial_dir, "content://", 10)
                                  ? std::string(desc->initial_dir) : std::string();
    std::vector<const char*> mv;
    for (auto& m : mimes) mv.push_back(m.c_str());
    jobjectArray jm = string_array(e, mv.data(), static_cast<int>(mv.size()));
    jstring jt = neui_hwui_backend::new_jstring(e, title.c_str());
    if (jni_failed(e)) jt = nullptr;
    jstring js = neui_hwui_backend::new_jstring(e, save_mime.c_str());
    if (jni_failed(e)) js = nullptr;
    jstring ji = initial.empty() ? nullptr : neui_hwui_backend::new_jstring(e, initial.c_str());
    if (jni_failed(e)) ji = nullptr;
    const int token = g_next_doc_token++;
    PendingDoc doc;
    pending_docs()[token] = &doc;
    bool asked = false;
    if (jm) {
      const jboolean ok = e->CallStaticBooleanMethod(g_files, m_files_request, static_cast<jint>(token),
                                                     save ? JNI_TRUE : JNI_FALSE, jm, jt, js,
                                                     multiple ? JNI_TRUE : JNI_FALSE, ji);
      asked = !jni_failed(e) && ok == JNI_TRUE;
    }
    if (ji) e->DeleteLocalRef(ji);
    if (js) e->DeleteLocalRef(js);
    if (jt) e->DeleteLocalRef(jt);
    if (jm) e->DeleteLocalRef(jm);
    if (!asked) {
      pending_docs().erase(token);
      return -1;
    }
    // The owner's input is blocked while the picker is up (frame_blocked);
    // by id afterwards: a handler running in the loop may close it.
    ++f->boxes_open;
    ++g_loop_depth;
    while (doc.waiting && !g_quit && !g_ending) loop_turn(-1, &doc.waiting);
    --g_loop_depth;
    pending_docs().erase(token);
    wake();   // records this loop left are the outer loop's
    if (AndroidFrame* g = find_frame(owner_id))
      if (g->boxes_open > 0) --g->boxes_open;
    if (doc.waiting) {
      // Nobody can answer any more (the app is quitting, the last Activity
      // finished): the picker goes.
      if (JNIEnv* e2 = env()) {
        e2->CallStaticVoidMethod(g_files, m_files_cancel, static_cast<jint>(token));
        jni_failed(e2);
      }
      return 0;
    }
    if (doc.outcome < 0) return -1;   // no picker on this device
    if (doc.outcome == 0) return 0;

    int n = 0;
    for (const std::string& uri : neui_detail::android_split_lines(doc.uris)) {
      if (save && n == 1) break;
      const std::string dir = neui_detail::android_doc_dir(cache_dir(), ++g_doc_seq);
      if (!make_dirs(dir)) {
        __android_log_print(ANDROID_LOG_WARN, k_tag, "cannot create %s", dir.c_str());
        continue;
      }
      const std::string leaf = neui_detail::android_doc_leaf(call_string(g_files, m_files_name, uri),
                                                             save ? title : std::string("document"));
      const std::string path = neui_detail::path_join(dir, leaf);
      if (!save && copy_from_document(uri, path) < 0) {
        __android_log_print(ANDROID_LOG_WARN, k_tag, "the picked document could not be read");
        std::remove(path.c_str());
        continue;
      }
      neui_detail::android_link_document(path, uri);
      watch_document(path);
      ++n;
      if (cb) cb(userdata, path.c_str());   // client code
    }
    return n;
  }

  // ---- NEUI_API_ANDROID (Stage 7) -----------------------------------------------------

  void* platform_android_api()
  {
    platform_init();   // the seams
    return &neui_detail::k_android_api;
  }

  void platform_android_session_shutdown(uint32_t session_id)
  {
    neui_detail::android_session_shutdown(session_id);
  }

} // namespace xpl_host
