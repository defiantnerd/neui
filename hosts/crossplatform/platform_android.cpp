// Android platform layer for the crossplatform host (plans/android-host.md).
//
// Threads. The client's main() runs on a native "neui" thread that
// android_main.cpp starts from the Activity's first onCreate; every Session
// call, client callback and paint happens there. The UI thread never waits on
// it: the Java glue (hosts/shared/android/java/org/neui) only queues records
// (NeuiBridge.post -> android_post) keyed by frame id - the frame may be gone
// by the time a record is read - and wakes the neui thread's ALooper through a
// pipe. The loop is the Linux select() loop shape with the web host's
// queue-only rule: ALooper_pollOnce sleeps until a record, the next timer or a
// vsync; platform_run, platform_run_modal_until and pump_once are that loop
// with different exit conditions, so a nested loop runs on the same stack.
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
// through neui_hwui_backend::set_scale, as on the web. Losing the surface
// (Home, a screen lock, an Activity instance the system recreates) leaves
// the frame surfaceless - it keeps its widgets and is simply not painted -
// and the next surface, from whichever instance provides it, repaints it in
// full. The last Activity instance finishing (Back, finish) closes every
// frame through the no-veto path (APP_QUIT is delivered but cannot keep it),
// so run() returns; main() returning finishes the Activity and the process
// exits.
//
// Stage 2 is output only. Input, DIALOG frames, menus, message boxes,
// clipboard, IME, cursors and APK assets are honest no-ops or failures below,
// each naming the stage that brings it.

#include "host.h"
#include "platform.h"
#include <neui/neui.h>

#include <jni.h>
#include <android/choreographer.h>
#include <android/log.h>
#include <android/looper.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// Full DataItem definition for the item-based clipboard stubs below.
#include "../shared/clipboard_item.h"
#include "../shared/metrics.h"
#include "../../backends/hwui/hwui_backend.h"

// This TU emits the single stb_image implementation for the Android host.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO_DEPRECATED
#include "../shared/image_loader_stb.h"

namespace xpl_host
{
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
    EV_FOCUS = 6, EV_DENSITY = 7,
  };
  struct Record { int type; int frame; float a, b, c, d; };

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

  // ---- Frames ------------------------------------------------------------------

  struct AndroidFrame
  {
    int       id           = 0;
    Session*  session      = nullptr;
    uint32_t  widget_index = 0;
    bool      counted      = false;    // contributes to g_appwindow_count
    jobject   target       = nullptr;  // NeuiSurfaceTarget (global ref), null = surfaceless
    bool      has_surface  = false;
    float     density      = 1.0f;     // physical px per logical px (dp)
    uint32_t  px_w = 0, px_h = 0;      // surface size, physical px
    bool      needs_paint  = false;
    bool      toast_anim   = false;
    bool      clock_anim   = false;
    bool      warned_drop  = false;
    int       dropped_in_a_row = 0;   // present_dropped results since the last frame shown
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
  bool     g_in_paint        = false;
  int      g_loop_depth      = 0;

  ALooper* g_looper       = nullptr;
  bool     g_vsync_posted = false;   // a frame callback is pending
  bool     g_vsync_due    = false;   // it ran: paint at the next chance
  int64_t  g_vsync_ns     = 0;

  // The animation heartbeat: one 16 ms tick shared by every frame while any
  // of them animates (as on Linux and the web), 0 = idle.
  uint64_t g_next_tick_ms = 0;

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
    return f->needs_paint && f->has_surface;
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
    // kept for the next frame.
    f->needs_paint = false;
    if (!f->session) return;
    auto* wd = f->session->get_widget(f->widget_index);
    if (!wd || !wd->render_ctx) return;
    neui_hwui_backend::set_vsync_time(g_vsync_ns);
    g_in_paint = true;
    f->session->paint_frame(wd->render_ctx, f->widget_index, nullptr);
    g_in_paint = false;
    switch (neui_hwui_backend::last_present_status(wd->render_ctx)) {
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
        // lost surface being retried): paint again at the next vsync - but
        // not forever. After k_max_dropped in a row (half a second at 60 Hz)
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
        if (!f->warned_drop) {
          __android_log_print(ANDROID_LOG_WARN, k_tag, "frame %d: a frame was dropped", f->id);
          f->warned_drop = true;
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
    for (auto& kv : frames())
      if (kv.second->toast_anim || kv.second->clock_anim) return true;
    return false;
  }

  void arm_heartbeat()
  {
    if (g_next_tick_ms == 0) g_next_tick_ms = now_ms() + 16;
  }

  void tick_animations()
  {
    std::vector<int> ids;
    for (auto& kv : frames()) ids.push_back(kv.first);
    for (int id : ids) {
      AndroidFrame* f = find_frame(id);
      if (!f || !f->session) continue;
      if (f->toast_anim) f->needs_paint = true;
      if (f->clock_anim)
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
    if (m.empty()) return;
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

  void service_timers()
  {
    service_client_timers();
    if (g_next_tick_ms == 0) return;
    const uint64_t now = now_ms();
    if (now < g_next_tick_ms) return;
    tick_animations();
    g_next_tick_ms = any_window_animating() ? now + 16 : 0;
  }

  // pollOnce timeout: until the heartbeat or a client timer is due, or none.
  int wait_timeout_ms(int cap_ms)
  {
    uint64_t due = g_next_tick_ms;
    for (auto& kv : client_timer_sessions())
      if (due == 0 || kv.second.next_ms < due) due = kv.second.next_ms;
    int t = -1;
    if (due != 0) {
      const uint64_t now = now_ms();
      t = due <= now ? 0 : static_cast<int>(due - now);
    }
    if (cap_ms >= 0 && (t < 0 || t > cap_ms)) t = cap_ms;
    return t;
  }

  // ---- Frame geometry ------------------------------------------------------------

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
      if (wd->render_ctx) neui_hwui_backend::set_scale(wd->render_ctx, density);
    }
    f->px_w = pw;
    f->px_h = ph;
    s->resize_render_ctx(f->widget_index, pw, ph);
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

  void release_target(AndroidFrame* f)
  {
    if (!f->target) return;
    if (JNIEnv* e = env()) {
      e->CallStaticVoidMethod(g_bridge, m_detach, f->target);
      jni_failed(e);
      e->DeleteGlobalRef(f->target);
    }
    f->target = nullptr;
    f->has_surface = false;
  }

  void teardown_window(AndroidFrame* f, WidgetData* wd)
  {
    Session* s = f->session;
    auto* backend = platform_get_backend();
    if (wd && wd->render_ctx && backend) {
      if (s) s->_asset_manager.release_context(wd->render_ctx, backend);
      backend->destroy_context(wd->render_ctx);
      wd->render_ctx = nullptr;
    }
    if (wd) wd->native_handle = nullptr;
    release_target(f);
    const bool was_app = f->counted;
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

  void close_all_frames()
  {
    std::vector<int> ids;
    for (auto& kv : frames()) ids.push_back(kv.first);
    for (int id : ids)
      if (AndroidFrame* f = find_frame(id)) handle_close(f, /*gone*/true);
  }

  // ---- The queue -------------------------------------------------------------------

  void drain_pipe()
  {
    if (g_pipe[0] < 0) return;
    char buf[64];
    while (read(g_pipe[0], buf, sizeof buf) > 0) {}
  }

  void drain_queue()
  {
    for (;;) {
      Record r;
      {
        std::lock_guard<std::mutex> lock(queue_mutex());
        if (queue().empty()) return;
        r = queue().front();
        queue().pop_front();
      }
      switch (r.type) {
        case EV_PAUSE:
          break;   // the surface callbacks say what matters for painting
        case EV_RESUME:
          for (auto& kv : frames()) kv.second->needs_paint = true;
          break;
        case EV_DESTROY:
          close_all_frames();
          break;
        case EV_DENSITY: {
          std::vector<int> ids;
          for (auto& kv : frames()) ids.push_back(kv.first);
          for (int id : ids) {
            AndroidFrame* f = find_frame(id);
            if (f && f->target && f->px_w && f->px_h) apply_geometry(f, f->px_w, f->px_h, r.a);
          }
          break;
        }
        default: {
          AndroidFrame* f = find_frame(r.frame);
          if (!f || !f->session) break;   // the frame is gone (or never was)
          Session* s = f->session;
          switch (r.type) {
            case EV_SURFACE:
              f->has_surface = true;
              f->dropped_in_a_row = 0;
              apply_geometry(f, static_cast<uint32_t>(r.a), static_cast<uint32_t>(r.b), r.c);
              break;
            case EV_SURFACE_LOST:
              f->has_surface = false;
              break;
            case EV_FOCUS:
              if (r.a != 0.0f) {
                s->_os_focused = true;
                s->frame_activated(f->widget_index);
              } else {
                s->_os_focused = false;
                s->close_menubar_menu();
              }
              f->needs_paint = true;
              break;
            default: break;
          }
          break;
        }
      }
    }
  }

  // One turn of the loop: drain, then sleep until a record, a timer or - when
  // a frame is dirty - the next vsync, and paint if that came. cap_ms bounds
  // the sleep (-1 = none).
  void loop_turn(int cap_ms)
  {
    drain_queue();
    if (g_quit) return;   // the last window closed: don't wait again
    service_timers();
    if (any_paint_pending()) request_vsync();
    if (!g_vsync_due) {
      int fd = 0, events = 0;
      void* data = nullptr;
      const int id = ALooper_pollOnce(wait_timeout_ms(cap_ms), &fd, &events, &data);
      if (id == IDENT_WAKE) drain_pipe();
      drain_queue();
      if (g_quit) return;
    }
    if (g_vsync_due) {
      g_vsync_due = false;
      flush_pending_paints();
      g_vsync_ns = 0;   // a paint outside a vsync (force_paint, pump_once) is "now"
    }
  }

  // ---- Metrics seam ------------------------------------------------------------------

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

  // ---- Frame creation --------------------------------------------------------------

  // Binds the Activity's surface. A second top-level frame, or one created
  // after the Activity went away, has no surface: it exists (its widgets work)
  // but is never painted, and it does not keep run() running.
  void create_frame(Session* session, uint32_t widget_index, WidgetData& wd, bool is_appwindow)
  {
    platform_init();
    JNIEnv* e = env();
    auto* f = new AndroidFrame();
    f->id = g_next_frame_id++;
    f->session = session;
    f->widget_index = widget_index;
    frames()[f->id] = f;
    if (e && g_bridge) {
      jobject t = e->CallStaticObjectMethod(g_bridge, m_attach, static_cast<jint>(f->id));
      if (!jni_failed(e) && t) {
        f->target = e->NewGlobalRef(t);
        e->DeleteLocalRef(t);
      }
    }
    if (!f->target)
      __android_log_print(ANDROID_LOG_WARN, k_tag,
                          "frame %d has no surface (one top-level frame per Activity)", f->id);
    f->density = bridge_density();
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
    if (!wd.text.empty()) platform_set_window_title(f, wd.text.c_str());
    f->needs_paint = true;
    if (is_appwindow && f->target) { ++g_appwindow_count; f->counted = true; }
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
    if (!m_attach || !m_detach || !m_density || !m_set_title || !m_main_returned) {
      jni_failed(e);
      __android_log_print(ANDROID_LOG_ERROR, k_tag, "org.neui.NeuiBridge is missing a method");
      g_bridge = nullptr;
      return false;
    }
    std::lock_guard<std::mutex> lock(queue_mutex());
    ensure_pipe_locked();
    return true;
  }

  // Any thread (the UI thread, through NeuiBridge.nativePost).
  void android_post(int type, int frame, float a, float b, float c, float d)
  {
    {
      std::lock_guard<std::mutex> lock(queue_mutex());
      ensure_pipe_locked();
      queue().push_back({ type, frame, a, b, c, d });
    }
    wake();
  }

  void android_main_returned(int code)
  {
    JNIEnv* e = env();
    if (!e || !g_bridge) return;
    e->CallStaticVoidMethod(g_bridge, m_main_returned, static_cast<jint>(code));
    jni_failed(e);
  }

  // ---- Platform seam ------------------------------------------------------------------

  // On the neui thread (the first Session): the looper and the vsync source
  // belong to the thread that runs the loop.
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
    neui_detail::metrics_add_measure_seam(&metrics_measure_android);
  }

  neui_render_backend_t* platform_get_backend()
  {
    return neui_hwui_backend::get_backend();
  }

  void platform_create_appwindow(Session* session, uint32_t widget_index, WidgetData& wd)
  {
    create_frame(session, widget_index, wd, /*is_appwindow*/true);
  }

  // Standalone only (plans decision 5): a PLUGWINDOW takes the Activity's
  // surface like an APPWINDOW but does not keep run() running.
  void platform_create_plugwindow(Session* session, uint32_t widget_index, WidgetData& wd)
  {
    create_frame(session, widget_index, wd, /*is_appwindow*/false);
  }

  // Stage 4 (an android.app.Dialog window with its own surface). Until then no
  // window is made, so a modal show returns at once instead of blocking on a
  // dialog nobody can see.
  void platform_create_dialog(Session* /*session*/, uint32_t /*widget_index*/,
                              WidgetData& /*wd*/, void* /*owner_native*/) {}

  void platform_destroy_window(WidgetData& wd)
  {
    if (!wd.native_handle) return;
    teardown_window(static_cast<AndroidFrame*>(wd.native_handle), &wd);
  }

  void platform_show_window(void* native_handle)
  {
    if (native_handle) static_cast<AndroidFrame*>(native_handle)->needs_paint = true;
  }

  // The Activity's surface cannot be hidden from here; a hidden frame would
  // need Stage 4's window management.
  void platform_hide_window(void* /*native_handle*/) {}

  // Stage 3 brings input, so there is nothing to block yet.
  void platform_set_window_enabled(void* /*native_handle*/, bool /*enabled*/) {}
  void platform_activate_window(void* /*native_handle*/) {}

  // The Activity's title (what the recents screen shows).
  void platform_set_window_title(void* native_handle, const char* text)
  {
    auto* f = static_cast<AndroidFrame*>(native_handle);
    if (!f || !f->target) return;
    JNIEnv* e = env();
    if (!e || !g_bridge) return;
    jstring s = neui_hwui_backend::new_jstring(e, text ? text : "");
    if (jni_failed(e) || !s) return;
    e->CallStaticVoidMethod(g_bridge, m_set_title, s);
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

  // Full frames until Stage 6 (the backend has no set_frame_damage yet).
  void platform_invalidate_rect(void* native_handle, int, int, int, int)
  {
    platform_invalidate(native_handle);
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
    if (ALooper_pollOnce(0, &fd, &events, &data) == IDENT_WAKE) drain_pipe();
    drain_queue();
    service_timers();
    g_vsync_due = false;
    g_vsync_ns = 0;   // not paced by a vsync: "now"
    flush_pending_paints();
    return !g_quit;
  }

  bool platform_run_modal_until(bool* keep_running)
  {
    if (g_in_paint) {   // a paint never runs a nested loop
      __android_log_print(ANDROID_LOG_WARN, k_tag, "blocking call during paint refused");
      return !g_quit;
    }
    ++g_loop_depth;
    while (keep_running && *keep_running && !g_quit) loop_turn(16);
    --g_loop_depth;
    return !g_quit;
  }

  // The nested loops re-test their flag at least every 16 ms; the byte makes
  // the current sleep end now.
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
  // Stage 4: the in-frame band (as Linux and the web), which needs input
  // first. Until then the menubar is not drawn and reserves no space.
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

  // The launcher icon is the APK's; there is no per-window icon.
  void platform_set_window_icon(WidgetData& /*wd*/, const char* /*path*/) {}
  // The window manager sizes the Activity.
  void platform_apply_size_constraints(void* /*nh*/, int /*minw*/, int /*minh*/,
                                       int /*maxw*/, int /*maxh*/) {}

  // ---- Images: vendored stb_image ----------------------------------------------------
  // Files and bytes decode; a relative path is not looked up among the APK's
  // assets until Stage 3 (AAssetManager).
  uint8_t* platform_load_image(const char* path, uint32_t* width_out, uint32_t* height_out)
  {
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

  // ---- Clipboard: Stage 5 (ClipboardManager) -----------------------------------------
  bool platform_clipboard_set_text(const char* /*utf8*/, uint32_t /*length*/) { return false; }
  int  platform_clipboard_get_text(char* /*buf*/, int /*buflen*/)             { return 0;     }
  bool platform_clipboard_has_text()                                          { return false; }
  void platform_clipboard_set_primary(const char* /*u*/, uint32_t /*l*/)      {}
  int  platform_clipboard_get_primary(char* /*b*/, int /*n*/)                 { return 0; }
  bool platform_clipboard_write_item(const neui_detail::DataItem& /*item*/)   { return false; }
  bool platform_clipboard_read_item(neui_detail::DataItem& /*item*/)          { return false; }

  // ---- Drag and drop: Stage 7 -------------------------------------------------------
  bool platform_dnd_register_window(void* /*native_handle*/, void* /*session_ptr*/,
                                    uint32_t /*frame_widget_id*/)             { return false; }
  void platform_dnd_accepted_formats_changed(void*, void*, uint32_t) {}
  void platform_dnd_unregister_window(void* /*native_handle*/)                {}
  uint32_t platform_dnd_begin_drag(void* /*native_handle*/, neui_detail::DataItem* /*item*/,
                                   uint32_t /*allowed_actions*/, void* /*preview_native*/,
                                   int /*hot_x*/, int /*hot_y*/)              { return 0; }
  void* platform_make_drag_preview(const uint8_t* /*bgra_premul*/, uint32_t /*w_px*/,
                                   uint32_t /*h_px*/, float /*scale*/)        { return nullptr; }
  bool  platform_dnd_update_drag_preview(void* /*preview_native*/, int /*hot_x*/,
                                         int /*hot_y*/)                       { return false; }

  // Cursors: Stage 3 (PointerIcon, for a mouse).
  void platform_set_cursor(int /*kind*/) {}

  // Relative pointer: deferred (plans "Deferred").
  bool platform_supports_relative_pointer()                 { return false; }
  bool platform_begin_relative_pointer(void*, int*, int*)   { return false; }
  void platform_end_relative_pointer(void*, int, int)       {}

  // NEUI_ATTR_UI_SCALE is deferred; without input there is nothing to divide.
  bool platform_supports_ui_scale() { return false; }
  // popup_tree_menu needs input: Stage 4.
  bool platform_supports_tree_popup() { return false; }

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

  // Stage 3 reads the animator duration scale (the system's reduce-motion).
  bool platform_reduced_motion() { return false; }

  uint64_t platform_now_ms() { return now_ms(); }

  // Stage 4 (AlertDialog, blocking). 0 = failure per the contract.
  int platform_message_box(void* /*native_handle*/, const char* /*text*/,
                           const char* /*caption*/, uint32_t /*flags*/)        { return 0; }

  // Stage 7 (the Storage Access Framework). -1 (not 0) so the client can tell
  // this apart from a cancel.
  int platform_file_dialog(void* /*native_handle*/, int /*save*/,
                           const neui_file_dialog_t* /*desc*/,
                           neui_file_path_cb /*cb*/, void* /*userdata*/)       { return -1; }

} // namespace xpl_host
