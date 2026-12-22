// Android rendering backend for the crossplatform host (plans/android-host.md,
// decision 2): android.graphics.Canvas, hardware accelerated through HWUI.
//
// Shape mirror of backends/canvas2d/canvas2d_backend.cpp - the other backend
// whose drawing API lives across a language boundary - with these
// differences:
//   - Transport. Every slot appends to a native command buffer (an int[] of
//     opcodes and float bits, plus a char[] of UTF-16 text); end_frame hands
//     the frame to Java in one JNI call, which replays it into the canvas
//     (org.neui.NeuiRenderer). Stage 0 measured per-op JNI within ~5 % of the
//     buffer, so speed did not decide it; the buffer did because (1) the frame
//     lock (NeuiSurfaceTarget) is taken once per frame around binding +
//     syncAndDraw and never while client paint code runs, (2) the software
//     fallback can lock the Surface for exactly one replay, and (3) off-screen
//     contexts reuse it unchanged with a Canvas(Bitmap). A plain fill,
//     stroke, text or bitmap draw creates no Java object; a gradient (its
//     Shader), a dashed stroke (its DashPathEffect) and the first draw with a
//     new bitmap tint (a cached colour filter) do.
//   - Paths. An android.graphics.Path is transformed when it is DRAWN, but
//     neui maps path points by the transform current when they are ADDED
//     (Cairo / CG / Canvas 2D). So the path lives here, in the frame's base
//     space (every transform since begin_frame applied, the display scale
//     not), and each fill / stroke ships it mapped back through the inverse
//     of the transform current at that moment - exact, as Béziers are
//     affine-invariant - so the stroke width and dashes still follow the
//     current transform. Arcs become cubics here. The path survives every
//     other draw, as the contract asks.
//   - Text. Laid out and shaped by Android (Paint / Typeface, Minikin);
//     draw_text reproduces Cairo's box rules: split on '\n', centre the line
//     block vertically using the font's ascent + descent, clip to the box.
//     Widths are measured synchronously through JNI behind a cache keyed by
//     font + string; a font is (family, weight, italic) and gets an id that
//     the ops and the Java side share.
//   - Bitmaps live on the Java side (an id per android.graphics.Bitmap,
//     shared by every context). One destroyed while a frame that drew it is
//     still being recorded is released after that frame's replay. A display
//     list that drew it (base, or a patch node that outlives many frames)
//     keeps HWUI's own reference to the Bitmap, so dropping ours never pulls
//     pixels from under a node (Stage 0, item 5); the Bitmap is never written
//     after creation.
//   - Partial repaint (set_frame_damage, Stage 6): a partial frame records
//     only the host's culled ops into one patch node of the target's tree,
//     root = { base, patch[0..K-1] } (hosts/shared/android/
//     patch_pool_android.h decides which node; org.neui.NeuiSurfaceTarget
//     records and draws it). Anything that leaves the retained content in
//     doubt makes the next frame full.
//   - GPU shaders (Stage 8, API 33+): a .nsl program arrives as AGSL
//     (NEUI_SHADER_LANG_AGSL) and becomes one RuntimeShader on the Java side
//     (org.neui.NeuiShaders); a draw is one op with its uniforms, replayed in
//     device px into base or a patch node like any other op. Off-screen
//     contexts, the software path and NEUI_ANDROID_SHADERS=cpu decline them,
//     and the host draws the CPU executor's image.
//
// All coordinates are logical px (1 logical px = 1 dp); colours 0xAARRGGBB;
// bitmaps arrive as premultiplied BGRA8, which is what ARGB_8888 holds with R
// and B swapped (Stage 0: byte-exact both ways).

#include "hwui_backend.h"
#include "../shared/backend_util.h"
#include "../shared/sfnt_name.h"
// read_file_bytes: the one choke point that also reads the APK's bundled
// files (the platform layer installs the reader), so a font named by a
// relative path loads from the app's assets like an image does.
#include "../../hosts/shared/resource_provider.h"
// Partial repaint: the patch-node bookkeeping (Tier-1 tested).
#include "../../hosts/shared/android/patch_pool_android.h"

#include <android/api-level.h>
#include <android/bitmap.h>
#include <android/log.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace neui_hwui_backend
{
namespace
{
  // ---- Opcodes (org.neui.NeuiRenderer reads the same numbers) ---------------
  enum : int32_t {
    OP_SAVE = 1, OP_RESTORE = 2, OP_TRANSLATE = 3, OP_ROTATE = 4, OP_SCALE = 5,
    OP_CLIP_RECT = 6, OP_CLEAR = 7, OP_FILL_RECT = 8, OP_STROKE_RECT = 9,
    OP_TEXT = 10, OP_PATH = 11, OP_FILL_PATH = 12, OP_STROKE_STYLE = 13,
    OP_STROKE_PATH = 14, OP_GRADIENT = 15, OP_FILL_RECT_SHADER = 16,
    OP_FILL_PATH_SHADER = 17, OP_STROKE_PATH_SHADER = 18, OP_BITMAP = 19,
    OP_RUNTIME_SHADER = 20,
  };
  enum : int32_t { V_MOVE = 1, V_LINE = 2, V_QUAD = 3, V_CUBIC = 4, V_CLOSE = 5 };

  constexpr float k_pi = 3.14159265358979323846f;

  const char* k_tag = "neui";

  // ---- JNI handles, from jni_init ---------------------------------------------
  JavaVM*   g_vm = nullptr;
  jclass    g_renderer = nullptr;        // org.neui.NeuiRenderer (static methods)
  jclass    g_target   = nullptr;        // org.neui.NeuiSurfaceTarget
  jmethodID m_create_bitmap   = nullptr; // (II)Landroid/graphics/Bitmap;
  jmethodID m_register_bitmap = nullptr; // (Landroid/graphics/Bitmap;)I
  jmethodID m_release_bitmap  = nullptr; // (I)V
  jmethodID m_define_font     = nullptr; // (ILjava/lang/String;IZ)V
  jmethodID m_measure         = nullptr; // (IF[CI)F
  jmethodID m_metrics         = nullptr; // (IF[F)V
  jmethodID m_register_font   = nullptr; // ([BLjava/lang/String;)I
  jmethodID m_unregister_font = nullptr; // (I)V
  jmethodID m_drop_fonts      = nullptr; // dropFontsBelow(I)V
  jmethodID m_replay_bitmap   = nullptr; // (Landroid/graphics/Bitmap;[II[C)Z
  jmethodID m_present         = nullptr; // NeuiSurfaceTarget.present([II[CJ)I
  jmethodID m_last_hw         = nullptr; // NeuiSurfaceTarget.lastFrameHardware()Z
  jmethodID m_release_render  = nullptr; // NeuiSurfaceTarget.releaseRenderer()V
  jmethodID m_can_patch       = nullptr; // NeuiSurfaceTarget.canPatch(II)I
  jmethodID m_present_patch   = nullptr; // NeuiSurfaceTarget.presentPatch([II[CJ[II)I
  jmethodID m_create_shader   = nullptr; // NeuiRenderer.createShader(Ljava/lang/String;)I
  jmethodID m_release_shader  = nullptr; // NeuiRenderer.releaseShader(I)V
  jmethodID m_shaders_on_gpu  = nullptr; // NeuiSurfaceTarget.shadersOnGpu()Z
  jmethodID m_take_failed     = nullptr; // NeuiRenderer.takeFailedShaders()[I
  jmethodID m_max_tex_side    = nullptr; // NeuiRenderer.maxShaderBitmapSide()I
  bool g_jni_ok = false;

  int64_t g_vsync_ns = 0;

  // The env of the calling thread, attaching it if it is not yet (the neui
  // thread is attached at start; this covers any other caller).
  JNIEnv* env()
  {
    if (!g_vm) return nullptr;
    JNIEnv* e = nullptr;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) == JNI_OK) return e;
    JavaVMAttachArgs args = { JNI_VERSION_1_6, "neui", nullptr };
    if (g_vm->AttachCurrentThread(&e, &args) != JNI_OK) return nullptr;
    return e;
  }

  // A Java exception from a call into the glue is a bug there, not a client
  // error: log it and carry on with the call's failure value.
  bool failed(JNIEnv* e)
  {
    if (!e->ExceptionCheck()) return false;
    e->ExceptionDescribe();
    e->ExceptionClear();
    return true;
  }

  // Local references made inside one entry point go with it: the neui thread
  // never returns to Java, so nothing else would ever free them.
  struct LocalFrame
  {
    JNIEnv* e;
    explicit LocalFrame(JNIEnv* env_, int n = 16) : e(env_) { if (e) e->PushLocalFrame(n); }
    ~LocalFrame() { if (e) e->PopLocalFrame(nullptr); }
  };

  // NEUI_DEBUG_PAINT_STATS=1: once a second, what set_frame_damage decided
  // and why (logcat, tag neui-paint). Read once.
  struct DamageStats
  {
    long full = 0, partial = 0, partial_empty = 0, not_presented = 0;
    long no_base = 0, pool_full = 0, overdraw = 0, cost = 0, java_refused = 0, off = 0;
    long live_max = 0;
    long ints_full = 0, ints_partial = 0, text_full = 0, text_partial = 0;   // command buffer
    // JNI calls (into Java and array copies) and text measures, per window
    // frame. Counted whether or not the switch is on - plain integer
    // increments, cheaper than testing it; only the log line is gated.
    long jni = 0, measures = 0, measure_misses = 0;
    int64_t measure_ns = 0;
    int64_t last_ns = 0;
  };
  DamageStats g_stats;
  bool stats_on()
  {
    static const bool on = [] {
      const char* v = std::getenv("NEUI_DEBUG_PAINT_STATS");
      return v && *v && *v != '0';
    }();
    return on;
  }
  int64_t mono_ns()
  {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
  }
  // ---- Fonts ---------------------------------------------------------------------

  struct FontState
  {
    std::string family;     // empty = system default
    int         weight = 0; // CSS 100..900; 0 = Regular (400)
    bool        italic = false;
  };

  // (family, weight, italic) -> the id the ops and the Java table share. Ids
  // are never reused: a font registered or unregistered clears this map, and
  // fonts are re-defined under new ids, while the Java table keeps the old
  // ones for a frame still in flight.
  std::unordered_map<std::string, int32_t>& font_ids()
  {
    static auto* m = new std::unordered_map<std::string, int32_t>();
    return *m;
  }
  int32_t g_next_font_id = 1;

  int32_t font_id(const FontState& fs)
  {
    const int w = fs.weight > 0 ? fs.weight : 400;
    std::string key = fs.family;
    key += '\x1f';
    key += std::to_string(w);
    key += fs.italic ? 'i' : 'r';
    auto& ids = font_ids();
    auto it = ids.find(key);
    if (it != ids.end()) return it->second;
    JNIEnv* e = env();
    if (!e || !g_jni_ok) return 0;
    const int32_t id = g_next_font_id++;
    LocalFrame lf(e, 4);
    jstring fam = fs.family.empty() ? nullptr : new_jstring(e, fs.family.c_str());
    e->CallStaticVoidMethod(g_renderer, m_define_font, id, fam, w, fs.italic ? JNI_TRUE : JNI_FALSE);
    ++g_stats.jni;
    if (failed(e)) return 0;
    ids.emplace(std::move(key), id);
    return id;
  }

  // Text widths never change for a given font + size + string, and the host
  // asks constantly (caret math, wrapping, auto-size). Cleared wholesale when
  // it grows large or the set of fonts changes.
  std::unordered_map<std::string, float>& measure_cache()
  {
    static auto* m = new std::unordered_map<std::string, float>();
    return *m;
  }

  struct Metrics { float ascent, descent; };
  std::unordered_map<uint64_t, Metrics>& metrics_cache()
  {
    static auto* m = new std::unordered_map<uint64_t, Metrics>();
    return *m;
  }

  // Ids below this are no longer handed out (the set of fonts changed); the
  // Java table drops them once no frame that may use them is open.
  int32_t g_font_floor = 1;
  bool    g_prune_fonts = false;

  void fonts_changed()
  {
    font_ids().clear();
    measure_cache().clear();
    metrics_cache().clear();
    g_font_floor = g_next_font_id;
    g_prune_fonts = true;
  }

  // UTF-8 -> UTF-16 (what Java's char[] holds). Malformed bytes become
  // U+FFFD, one each, so a bad string still draws instead of vanishing.
  void append_utf16(std::vector<jchar>& out, const char* s, size_t n)
  {
    const auto* p = reinterpret_cast<const unsigned char*>(s);
    size_t i = 0;
    while (i < n) {
      uint32_t c = p[i];
      size_t len = 1;
      uint32_t cp = 0xFFFD;
      if (c < 0x80) { cp = c; }
      else if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; }
      else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
      else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; }
      else { out.push_back(0xFFFD); ++i; continue; }
      if (len > 1) {
        bool ok = i + len <= n;
        for (size_t k = 1; ok && k < len; ++k) {
          if ((p[i + k] & 0xC0) != 0x80) ok = false;
          else cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        if (!ok) { out.push_back(0xFFFD); ++i; continue; }
      }
      if (cp >= 0x10000 && cp <= 0x10FFFF) {
        cp -= 0x10000;
        out.push_back(static_cast<jchar>(0xD800 + (cp >> 10)));
        out.push_back(static_cast<jchar>(0xDC00 + (cp & 0x3FF)));
      } else {
        out.push_back(static_cast<jchar>(cp > 0x10FFFF ? 0xFFFD : cp));
      }
      i += len;
    }
  }

  // ---- Affine transform mirror -----------------------------------------------
  // x' = a x + c y + e,  y' = b x + d y + f  (renderer.h's get_device_transform
  // layout). Mirrors the canvas matrix minus the display scale.
  struct Mat
  {
    float a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    void map(float x, float y, float& ox, float& oy) const
    {
      ox = a * x + c * y + e;
      oy = b * x + d * y + f;
    }
    bool inverse(Mat& out) const
    {
      const double det = static_cast<double>(a) * d - static_cast<double>(b) * c;
      if (!(std::fabs(det) > 1e-12)) return false;
      const double id = 1.0 / det;
      out.a = static_cast<float>(d * id);
      out.b = static_cast<float>(-b * id);
      out.c = static_cast<float>(-c * id);
      out.d = static_cast<float>(a * id);
      out.e = static_cast<float>((static_cast<double>(c) * f - static_cast<double>(d) * e) * id);
      out.f = static_cast<float>((static_cast<double>(b) * e - static_cast<double>(a) * f) * id);
      return true;
    }
  };

  struct PathVerb { int32_t verb; float p[6]; };

  // ---- Contexts -------------------------------------------------------------------

  struct HwCtx
  {
    jobject  target = nullptr;     // window: NeuiSurfaceTarget (the platform's global ref)
    jobject  bitmap = nullptr;     // off-screen: our own global ref to its Bitmap
    bool     offscreen = false;
    uint32_t w_px = 0, h_px = 0;
    float    scale = 1.0f;
    bool     in_frame = false;

    std::vector<int32_t> ops;
    std::vector<jchar>   text;

    std::vector<float>     alpha_stack;
    std::vector<FontState> font_stack;
    Mat                    cur;
    std::vector<Mat>       saved;   // one per open push_clip / push_transform

    std::vector<PathVerb> path;      // in base space (see the file comment)
    bool  has_point = false;
    float pt_x = 0, pt_y = 0;        // current point, base space
    float start_x = 0, start_y = 0;  // the subpath's start, base space
    bool  eo_fill = false;

    PresentStatus status = present_ok;
    bool          hardware = false;

    jintArray  j_ops = nullptr;  jsize j_ops_cap = 0;
    jcharArray j_text = nullptr; jsize j_text_cap = 0;

    // Partial repaint (window contexts; see set_frame_damage). The pool says
    // which patch node of the Java side's tree a partial frame records into;
    // it is ready only after a full frame presented at the current size and
    // scale (base_*). pending_* is what set_frame_damage accepted for the next
    // frame, frame_* what the frame being recorded does with it. gen is the
    // Java side's retained-content generation the plan was made against.
    neui_detail::PatchPool       pool;
    uint32_t                     base_w = 0, base_h = 0;
    float                        base_scale = 0.0f;
    bool                         pending_partial = false;
    neui_detail::PatchPool::Plan pending_plan;
    int32_t                      pending_gen = -1;
    bool                         pending_software = false;   // the partial frame goes to the software path
    bool                         frame_partial = false;
    bool                         frame_software = false;
    neui_detail::PatchPool::Plan frame_plan;
    int32_t                      frame_gen = -1;
    std::vector<int32_t>         patch;   // the plan as presentPatch reads it
    jintArray  j_patch = nullptr; jsize j_patch_cap = 0;

    // GPU shader programs (Stage 8): whether this frame's replay goes to the
    // GPU path, asked once per frame at its first shader draw.
    int8_t shader_gpu = -1;   // -1 = not asked yet this frame
    bool   frame_shaders = false;   // this frame has GPU shader draws
  };

  void begin_texture_frame();
  void take_failed_shaders(JNIEnv* e);

  // NEUI_ANDROID_PATCHES=<n>: the pool size, 0 = no partial frames (an A/B
  // switch that leaves the host's culling alone, unlike
  // NEUI_DEBUG_FULL_REPAINT). Read once.
  int patch_slots()
  {
    static const int n = [] {
      const char* v = std::getenv("NEUI_ANDROID_PATCHES");
      if (!v || !*v) return neui_detail::k_patch_slots_default;
      const int k = std::atoi(v);
      return k < 0 ? 0 : k > neui_detail::k_patch_slots_max ? neui_detail::k_patch_slots_max : k;
    }();
    return n;
  }

  // NEUI_ANDROID_PATCH_OVERDRAW=<percent>: the overdraw bound (tuning; see
  // patch_pool_android.h). Read once.
  double patch_overdraw()
  {
    static const double f = [] {
      const char* v = std::getenv("NEUI_ANDROID_PATCH_OVERDRAW");
      const int pct = v && *v ? std::atoi(v) : 0;
      return pct > 0 ? pct / 100.0 : neui_detail::k_patch_max_overdraw;
    }();
    return f;
  }

  // NEUI_ANDROID_PATCH_COST=<percent>: the op bound (tuning; see
  // patch_pool_android.h). Read once.
  double patch_cost()
  {
    static const double f = [] {
      const char* v = std::getenv("NEUI_ANDROID_PATCH_COST");
      const int pct = v && *v ? std::atoi(v) : 0;
      return pct > 0 ? pct / 100.0 : neui_detail::k_patch_max_cost;
    }();
    return f;
  }

  double per_frame(int64_t v)
  {
    const long frames = g_stats.full + g_stats.partial + g_stats.not_presented;
    return frames ? static_cast<double>(v) / static_cast<double>(frames) : 0.0;
  }
  void stats_tick()
  {
    if (!stats_on()) return;
    const int64_t now = mono_ns();
    if (g_stats.last_ns == 0) { g_stats.last_ns = now; return; }
    if (now - g_stats.last_ns < 1000000000LL) return;
    __android_log_print(ANDROID_LOG_INFO, "neui-paint",
                        "frames: %ld full, %ld partial (%ld with nothing on the surface), "
                        "%ld not presented; refused: %ld no base, %ld pool full, %ld overdraw, %ld cost, "
                        "%ld by the target, %ld off; most live patches %ld; command buffer "
                        "avg %ld B full, %ld B partial; per frame %.1f JNI calls, %.1f text measures "
                        "(%.2f missed the cache, %.3f ms in Java)",
                        g_stats.full, g_stats.partial, g_stats.partial_empty, g_stats.not_presented,
                        g_stats.no_base, g_stats.pool_full, g_stats.overdraw, g_stats.cost, g_stats.java_refused,
                        g_stats.off, g_stats.live_max,
                        g_stats.full ? (g_stats.ints_full * 4 + g_stats.text_full * 2) / g_stats.full : 0L,
                        g_stats.partial ? (g_stats.ints_partial * 4 + g_stats.text_partial * 2) / g_stats.partial : 0L,
                        per_frame(g_stats.jni), per_frame(g_stats.measures), per_frame(g_stats.measure_misses),
                        per_frame(g_stats.measure_ns) / 1e6);
    g_stats = DamageStats{};
    g_stats.last_ns = now;
  }

  int g_frames_open = 0;   // contexts between begin_frame and end_frame

  // A bitmap destroyed while some frame is still being recorded may be in
  // that frame's ops: released once no frame is open.
  std::vector<int32_t>& deferred_bitmaps()
  {
    static auto* v = new std::vector<int32_t>();
    return *v;
  }

  void release_bitmap_now(JNIEnv* e, int32_t id)
  {
    e->CallStaticVoidMethod(g_renderer, m_release_bitmap, id);
    failed(e);
  }

  // The same for a GPU shader program destroyed mid-frame (Stage 8).
  std::vector<int32_t>& deferred_shaders()
  {
    static auto* v = new std::vector<int32_t>();
    return *v;
  }

  void flush_deferred_bitmaps()
  {
    if (g_frames_open > 0) return;
    auto& v = deferred_bitmaps();
    auto& sh = deferred_shaders();
    if (v.empty() && sh.empty() && !g_prune_fonts) return;
    JNIEnv* e = env();
    if (!e) return;
    for (int32_t id : sh) {
      e->CallStaticVoidMethod(g_renderer, m_release_shader, id);
      failed(e);
    }
    sh.clear();
    if (g_prune_fonts) {
      e->CallStaticVoidMethod(g_renderer, m_drop_fonts, g_font_floor);
      failed(e);
      g_prune_fonts = false;
    }
    for (int32_t id : v) release_bitmap_now(e, id);
    v.clear();
  }

  inline float current_alpha(const HwCtx* st)
  {
    return neui_detail::alpha_stack_current(st->alpha_stack);
  }

  // The ARGB colour with the alpha stack folded into its alpha byte.
  inline int32_t color_with_alpha(uint32_t argb, float mul)
  {
    if (mul >= 1.0f) return static_cast<int32_t>(argb);
    float a = static_cast<float>((argb >> 24) & 0xFFu) * (mul > 0.0f ? mul : 0.0f);
    const uint32_t ab = static_cast<uint32_t>(std::lround(a > 255.0f ? 255.0f : a));
    return static_cast<int32_t>((ab << 24) | (argb & 0x00FFFFFFu));
  }

  inline void put_f(std::vector<int32_t>& ops, float v)
  {
    int32_t bits;
    std::memcpy(&bits, &v, sizeof bits);
    ops.push_back(bits);
  }

  // ---- Path emission ---------------------------------------------------------------

  void path_point(HwCtx* st, float x, float y, float& bx, float& by)
  {
    st->cur.map(x, y, bx, by);
  }

  void path_move(HwCtx* st, float bx, float by)
  {
    st->path.push_back({ V_MOVE, { bx, by, 0, 0, 0, 0 } });
    st->has_point = true;
    st->pt_x = st->start_x = bx;
    st->pt_y = st->start_y = by;
  }

  void path_line(HwCtx* st, float bx, float by)
  {
    if (!st->has_point) { path_move(st, bx, by); return; }
    st->path.push_back({ V_LINE, { bx, by, 0, 0, 0, 0 } });
    st->pt_x = bx; st->pt_y = by;
  }

  // The path in the CURRENT user space (base space through the inverse of the
  // current transform), as one OP_PATH. False when the transform is singular:
  // nothing can be drawn under it.
  bool emit_path(HwCtx* st)
  {
    if (st->path.empty()) return false;
    Mat inv;
    if (!st->cur.inverse(inv)) return false;
    auto& ops = st->ops;
    ops.push_back(OP_PATH);
    ops.push_back(static_cast<int32_t>(st->path.size()));
    for (const PathVerb& v : st->path) {
      ops.push_back(v.verb);
      const int n = v.verb == V_CUBIC ? 3 : v.verb == V_QUAD ? 2 : v.verb == V_CLOSE ? 0 : 1;
      for (int k = 0; k < n; ++k) {
        float x, y;
        inv.map(v.p[k * 2], v.p[k * 2 + 1], x, y);
        put_f(ops, x);
        put_f(ops, y);
      }
    }
    return true;
  }

  void emit_stroke_style(HwCtx* st, float width, const neui_stroke_style_t* style)
  {
    auto& ops = st->ops;
    ops.push_back(OP_STROKE_STYLE);
    put_f(ops, width);
    ops.push_back(style ? static_cast<int32_t>(style->cap) : 0);
    ops.push_back(style ? static_cast<int32_t>(style->join) : 0);
    put_f(ops, style && style->miter_limit > 0.0f ? style->miter_limit : 4.0f);
    // Android's DashPathEffect wants an even count of positive runs; an odd
    // list repeats once (SVG stroke-dasharray), an unusable one is solid.
    std::vector<float> dashes;
    if (style && style->dash_array && style->dash_count > 0) {
      float sum = 0.0f;
      bool ok = true;
      for (uint32_t i = 0; i < style->dash_count; ++i) {
        const float d = style->dash_array[i];
        if (!(d >= 0.0f)) ok = false;
        sum += d;
        dashes.push_back(d);
      }
      if (!ok || !(sum > 0.0f)) dashes.clear();
      else if (dashes.size() % 2) dashes.insert(dashes.end(), dashes.begin(), dashes.end());
    }
    ops.push_back(static_cast<int32_t>(dashes.size()));
    for (float d : dashes) put_f(ops, d);
    put_f(ops, style ? style->dash_offset : 0.0f);
  }

  // The gradient as the paint's shader (OP_GRADIENT); the alpha stack goes
  // into every stop. Offsets are clamped into [0, 1] and kept ascending, as
  // Android requires.
  bool emit_gradient(HwCtx* st, const neui_gradient_t* g)
  {
    if (!g || !g->stops || g->stop_count < 2) return false;
    if (g->kind == NEUI_GRADIENT_RADIAL && !(g->radius > 0.0f)) return false;
    auto& ops = st->ops;
    const float a = current_alpha(st);
    ops.push_back(OP_GRADIENT);
    ops.push_back(g->kind == NEUI_GRADIENT_RADIAL ? 1 : 0);
    put_f(ops, g->start_x); put_f(ops, g->start_y);
    put_f(ops, g->end_x);   put_f(ops, g->end_y);
    put_f(ops, g->radius);
    ops.push_back(static_cast<int32_t>(g->extend));
    ops.push_back(static_cast<int32_t>(g->stop_count));
    float prev = 0.0f;
    for (uint32_t i = 0; i < g->stop_count; ++i) {
      float o = g->stops[i].offset;
      o = o < 0.0f ? 0.0f : o > 1.0f ? 1.0f : o;
      if (o < prev) o = prev;
      prev = o;
      put_f(ops, o);
      ops.push_back(color_with_alpha(g->stops[i].argb, a));
    }
    return true;
  }

  // ---- Font metrics ------------------------------------------------------------------

  const FontState& active_font(const HwCtx* st)
  {
    static const FontState k_default;
    return (st && !st->font_stack.empty()) ? st->font_stack.back() : k_default;
  }

  Metrics font_metrics_for(int32_t id, float size)
  {
    const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(id)) << 32) |
                         neui_detail::font_size_q10(size);
    auto& cache = metrics_cache();
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    Metrics m = { size * 0.8f, size * 0.2f };
    JNIEnv* e = env();
    if (e && g_jni_ok && id) {
      LocalFrame lf(e, 2);
      jfloatArray out = e->NewFloatArray(2);
      if (out) {
        e->CallStaticVoidMethod(g_renderer, m_metrics, id, size, out);
        g_stats.jni += 3;
        if (!failed(e)) {
          float v[2] = { 0, 0 };
          e->GetFloatArrayRegion(out, 0, 2, v);
          if (v[0] > 0.0f) m.ascent = v[0];
          if (v[1] >= 0.0f) m.descent = v[1];
        }
      }
    }
    cache.emplace(key, m);
    return m;
  }

  // ---- Lifecycle -----------------------------------------------------------------------

  neui_render_ctx_t hw_create_context(void* native_handle, uint32_t width, uint32_t height)
  {
    if (!g_jni_ok || !native_handle) return nullptr;
    auto* st = new HwCtx();
    st->target = static_cast<jobject>(native_handle);
    st->pool.set_slots(patch_slots());
    st->pool.set_max_overdraw(patch_overdraw());
    st->pool.set_max_cost(patch_cost());
    st->w_px = width ? width : 1;
    st->h_px = height ? height : 1;
    return st;
  }

  void hw_destroy_context(neui_render_ctx_t raw)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    if (st->in_frame && g_frames_open > 0) --g_frames_open;
    if (JNIEnv* e = env()) {
      if (st->target) {
        // The renderer is ours; the target (and its Surface) the platform's.
        e->CallVoidMethod(st->target, m_release_render);
        failed(e);
      }
      if (st->bitmap)  e->DeleteGlobalRef(st->bitmap);
      if (st->j_ops)   e->DeleteGlobalRef(st->j_ops);
      if (st->j_text)  e->DeleteGlobalRef(st->j_text);
      if (st->j_patch) e->DeleteGlobalRef(st->j_patch);
    }
    delete st;
    flush_deferred_bitmaps();
  }

  void hw_resize(neui_render_ctx_t raw, uint32_t width, uint32_t height)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st || st->offscreen) return;   // off-screen contexts are fixed-size
    st->w_px = width ? width : 1;
    st->h_px = height ? height : 1;
  }

  void hw_begin_frame(neui_render_ctx_t raw, uint32_t clear_argb)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    if (!st->in_frame) { st->in_frame = true; ++g_frames_open; }
    // The damage set_frame_damage accepted is this frame's; a frame without
    // one is full (renderer.h).
    st->frame_partial = st->pending_partial;
    st->frame_plan = std::move(st->pending_plan);
    st->frame_gen = st->pending_gen;
    st->frame_software = st->pending_software;
    st->pending_partial = false;
    st->pending_software = false;
    st->pending_plan = neui_detail::PatchPool::Plan{};
    st->ops.clear();
    st->text.clear();
    st->shader_gpu = -1;
    st->frame_shaders = false;
    if (!st->offscreen) begin_texture_frame();
    st->alpha_stack.clear();
    st->font_stack.clear();
    st->cur = Mat();
    st->saved.clear();
    st->ops.push_back(OP_CLEAR);
    st->ops.push_back(static_cast<int32_t>(clear_argb));
    st->ops.push_back(OP_SCALE);
    put_f(st->ops, st->scale);
    put_f(st->ops, st->scale);
  }

  // Copies the frame into the context's Java arrays (grown as needed).
  bool upload(JNIEnv* e, HwCtx* st)
  {
    const jsize n_ops = static_cast<jsize>(st->ops.size());
    const jsize n_text = static_cast<jsize>(st->text.size());
    if (n_ops > st->j_ops_cap || !st->j_ops) {
      if (st->j_ops) e->DeleteGlobalRef(st->j_ops);
      const jsize cap = std::max<jsize>(n_ops + n_ops / 2, 1024);
      jintArray a = e->NewIntArray(cap);
      if (!a) { failed(e); st->j_ops = nullptr; st->j_ops_cap = 0; return false; }
      st->j_ops = static_cast<jintArray>(e->NewGlobalRef(a));
      e->DeleteLocalRef(a);
      st->j_ops_cap = cap;
    }
    if (n_text > st->j_text_cap || !st->j_text) {
      if (st->j_text) e->DeleteGlobalRef(st->j_text);
      const jsize cap = std::max<jsize>(n_text + n_text / 2, 256);
      jcharArray a = e->NewCharArray(cap);
      if (!a) { failed(e); st->j_text = nullptr; st->j_text_cap = 0; return false; }
      st->j_text = static_cast<jcharArray>(e->NewGlobalRef(a));
      e->DeleteLocalRef(a);
      st->j_text_cap = cap;
    }
    e->SetIntArrayRegion(st->j_ops, 0, n_ops, st->ops.data());
    if (n_text) e->SetCharArrayRegion(st->j_text, 0, n_text, st->text.data());
    g_stats.jni += n_text ? 2 : 1;
    return !failed(e);
  }

  // The partial frame's plan as presentPatch reads it: slot, empty mask,
  // generation, bounds (x, y, w, h), rect count, then x, y, w, h per rect -
  // all device px.
  bool upload_patch(JNIEnv* e, HwCtx* st)
  {
    const auto& p = st->frame_plan;
    auto& v = st->patch;
    v.clear();
    v.push_back(p.slot);
    v.push_back(static_cast<int32_t>(p.empty_mask));
    v.push_back(st->frame_gen);
    v.push_back(p.bounds.x); v.push_back(p.bounds.y);
    v.push_back(p.bounds.w); v.push_back(p.bounds.h);
    v.push_back(static_cast<int32_t>(p.rects.size()));
    for (const auto& r : p.rects) { v.push_back(r.x); v.push_back(r.y); v.push_back(r.w); v.push_back(r.h); }
    const jsize n = static_cast<jsize>(v.size());
    if (n > st->j_patch_cap || !st->j_patch) {
      if (st->j_patch) e->DeleteGlobalRef(st->j_patch);
      const jsize cap = std::max<jsize>(n + 16, 64);
      jintArray a = e->NewIntArray(cap);
      if (!a) { failed(e); st->j_patch = nullptr; st->j_patch_cap = 0; return false; }
      st->j_patch = static_cast<jintArray>(e->NewGlobalRef(a));
      e->DeleteLocalRef(a);
      st->j_patch_cap = cap;
    }
    e->SetIntArrayRegion(st->j_patch, 0, n, v.data());
    ++g_stats.jni;
    return !failed(e);
  }

  void hw_end_frame(neui_render_ctx_t raw)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    // Without a begin_frame there is no frame (and no clear / scale) to send.
    if (!st->in_frame) { st->status = present_failed; return; }
    st->in_frame = false;
    if (g_frames_open > 0) --g_frames_open;
    const bool partial = st->frame_partial;
    st->frame_partial = false;
    JNIEnv* e = env();
    st->status = present_failed;
    if (partial && st->frame_plan.slot < 0) {
      // Every damage rect was off the surface: nothing visible changed, and
      // nothing is recorded or drawn.
      st->status = present_ok;
      ++g_stats.partial_empty;
      ++g_stats.partial;
    } else if (e && g_jni_ok && upload(e, st)) {
      const jint n = static_cast<jint>(st->ops.size());
      if (st->offscreen) {
        const jboolean ok = e->CallStaticBooleanMethod(g_renderer, m_replay_bitmap, st->bitmap,
                                                       st->j_ops, n, st->j_text);
        if (!failed(e) && ok) st->status = present_ok;
      } else if (!partial || upload_patch(e, st)) {
        const jint r = partial
          ? e->CallIntMethod(st->target, m_present_patch, st->j_ops, n, st->j_text,
                             static_cast<jlong>(g_vsync_ns), st->j_patch,
                             static_cast<jint>(st->patch.size()))
          : e->CallIntMethod(st->target, m_present, st->j_ops, n, st->j_text,
                             static_cast<jlong>(g_vsync_ns));
        ++g_stats.jni;
        if (!failed(e)) {
          st->status = static_cast<PresentStatus>(r);
          if (r == present_ok) {
            st->hardware = e->CallBooleanMethod(st->target, m_last_hw) == JNI_TRUE;
            ++g_stats.jni;
            failed(e);
          }
        }
      }
    }
    if (st->frame_shaders && e) take_failed_shaders(e);
    if (!st->offscreen) {
      // What the Java side's tree holds now. Only a presented frame moves the
      // pool on; any other outcome - dropped after it was recorded, no
      // surface, a failure - leaves the surface's content unknown, so the
      // next frame is full (the platform repaints in full after a frame that
      // was not shown, and this refuses whatever it asks until then).
      if (st->status == present_ok) {
        if (partial) {
          // Its cost: the ops, replayed once per rect (presentPatch). On the
          // software path no node holds it: the pool is not involved.
          if (!st->frame_software)
            st->pool.commit(st->frame_plan, static_cast<int64_t>(st->ops.size()) *
                                            static_cast<int64_t>(st->frame_plan.rects.size()));
          if (st->frame_plan.slot >= 0) {
            ++g_stats.partial;
            g_stats.ints_partial += static_cast<long>(st->ops.size());
            g_stats.text_partial += static_cast<long>(st->text.size());
          }
        } else {
          st->pool.base_recorded(static_cast<int64_t>(st->ops.size()));
          st->base_w = st->w_px;
          st->base_h = st->h_px;
          st->base_scale = st->scale;
          ++g_stats.full;
          g_stats.ints_full += static_cast<long>(st->ops.size());
          g_stats.text_full += static_cast<long>(st->text.size());
        }
        const long live = st->pool.live_count();
        if (live > g_stats.live_max) g_stats.live_max = live;
      } else {
        st->pool.lost();
        ++g_stats.not_presented;
      }
      st->frame_plan = neui_detail::PatchPool::Plan{};
      stats_tick();
    }
    // The vsync time belongs to the window frame it was set for; an
    // off-screen frame ended inside that window's paint must not consume it.
    if (!st->offscreen) g_vsync_ns = 0;
    flush_deferred_bitmaps();
  }

  // ---- Primitives ---------------------------------------------------------------------

  void hw_fill_rect(neui_render_ctx_t raw, float x, float y, float w, float h, uint32_t argb)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    auto& ops = st->ops;
    ops.push_back(OP_FILL_RECT);
    put_f(ops, x); put_f(ops, y); put_f(ops, w); put_f(ops, h);
    ops.push_back(color_with_alpha(argb, current_alpha(st)));
  }

  // Strokes the exact rect, centred on the edge (as d2d / cg / cairo / canvas2d).
  void hw_draw_rect(neui_render_ctx_t raw, float x, float y, float w, float h,
                    float stroke_width, uint32_t argb)
  {
    auto* st = static_cast<HwCtx*>(raw);
    // Width 0 is Android's hairline and a negative one is ignored by Paint;
    // Cairo draws nothing for either, and so does this backend.
    if (!st || !(stroke_width > 0.0f)) return;
    auto& ops = st->ops;
    ops.push_back(OP_STROKE_RECT);
    put_f(ops, x); put_f(ops, y); put_f(ops, w); put_f(ops, h);
    put_f(ops, stroke_width);
    ops.push_back(color_with_alpha(argb, current_alpha(st)));
  }

  float hw_get_scale_factor(neui_render_ctx_t raw)
  {
    auto* st = static_cast<HwCtx*>(raw);
    return st ? st->scale : 1.0f;
  }

  void hw_update_dpi(neui_render_ctx_t raw, uint32_t dpi)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st || dpi == 0 || st->offscreen) return;
    st->scale = static_cast<float>(dpi) / 96.0f;
  }

  void hw_draw_text(neui_render_ctx_t raw, float x, float y, float w, float h,
                    const char* text, float font_size, uint32_t argb)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st || !text || !*text || font_size <= 0.0f) return;
    const int32_t id = font_id(active_font(st));
    if (!id) return;
    const Metrics m = font_metrics_for(id, font_size);
    const float lh = m.ascent + m.descent;
    // Lines split on '\n' (a trailing '\r' is dropped), the block centred.
    std::vector<std::pair<const char*, size_t>> lines;
    for (const char* p = text;;) {
      const char* nl = std::strchr(p, '\n');
      size_t n = nl ? static_cast<size_t>(nl - p) : std::strlen(p);
      if (n && p[n - 1] == '\r') --n;
      lines.emplace_back(p, n);
      if (!nl) break;
      p = nl + 1;
    }
    float top = y + (h - lh * static_cast<float>(lines.size())) * 0.5f;
    if (top < y) top = y;
    float base = top + m.ascent;
    auto& ops = st->ops;
    const int32_t color = color_with_alpha(argb, current_alpha(st));
    ops.push_back(OP_SAVE);
    ops.push_back(OP_CLIP_RECT);
    put_f(ops, x); put_f(ops, y); put_f(ops, w); put_f(ops, h);
    for (const auto& ln : lines) {
      if (ln.second) {
        const size_t off = st->text.size();
        append_utf16(st->text, ln.first, ln.second);
        ops.push_back(OP_TEXT);
        put_f(ops, x); put_f(ops, base);
        ops.push_back(id);
        put_f(ops, font_size);
        ops.push_back(color);
        ops.push_back(static_cast<int32_t>(off));
        ops.push_back(static_cast<int32_t>(st->text.size() - off));
      }
      base += lh;
    }
    ops.push_back(OP_RESTORE);
  }

  float hw_measure_text(neui_render_ctx_t raw, const char* text, int text_len, float font_size)
  {
    if (!text || font_size <= 0.0f || !g_jni_ok) return 0.0f;
    const size_t len = text_len < 0 ? std::strlen(text) : static_cast<size_t>(text_len);
    if (len == 0) return 0.0f;
    // A context only contributes its font stack; without one the default applies.
    const int32_t id = font_id(active_font(static_cast<HwCtx*>(raw)));
    if (!id) return 0.0f;
    std::string key;
    key.reserve(16 + len);
    key.append(std::to_string(id)).append(1, '\x1f')
       .append(std::to_string(neui_detail::font_size_q10(font_size))).append(1, '\x1f')
       .append(text, len);
    auto& cache = measure_cache();
    ++g_stats.measures;
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    JNIEnv* e = env();
    if (!e) return 0.0f;
    ++g_stats.measure_misses;
    g_stats.jni += 3;   // NewCharArray, SetCharArrayRegion, measure
    const int64_t t0 = stats_on() ? mono_ns() : 0;
    std::vector<jchar> u16;
    u16.reserve(len);
    append_utf16(u16, text, len);
    float w = 0.0f;
    {
      LocalFrame lf(e, 2);
      jcharArray a = e->NewCharArray(static_cast<jsize>(u16.size()));
      if (!a) { failed(e); return 0.0f; }
      e->SetCharArrayRegion(a, 0, static_cast<jsize>(u16.size()), u16.data());
      w = e->CallStaticFloatMethod(g_renderer, m_measure, id, font_size, a,
                                   static_cast<jint>(u16.size()));
      if (failed(e)) return 0.0f;
    }
    if (t0) g_stats.measure_ns += mono_ns() - t0;
    if (cache.size() > 20000) cache.clear();
    cache.emplace(std::move(key), w);
    return w;
  }

  // line_height is what draw_text advances per line - ascent + descent, as in
  // the Cairo and Canvas 2D backends.
  void hw_font_metrics(neui_render_ctx_t raw, float font_size, float* out_ascent,
                       float* out_descent, float* out_line_height)
  {
    if (out_ascent)      *out_ascent      = 0.0f;
    if (out_descent)     *out_descent     = 0.0f;
    if (out_line_height) *out_line_height = 0.0f;
    if (font_size <= 0.0f || !g_jni_ok) return;
    const int32_t id = font_id(active_font(static_cast<HwCtx*>(raw)));
    if (!id) return;
    const Metrics m = font_metrics_for(id, font_size);
    if (out_ascent)      *out_ascent      = m.ascent;
    if (out_descent)     *out_descent     = m.descent;
    if (out_line_height) *out_line_height = m.ascent + m.descent;
  }

  // ---- Clip + transform stacks (one canvas save stack, as Cairo / Canvas 2D) ----

  void push_state(HwCtx* st)
  {
    st->saved.push_back(st->cur);
    st->ops.push_back(OP_SAVE);
  }

  // An unbalanced pop never reaches below the frame's own state.
  void pop_state(HwCtx* st)
  {
    if (st->saved.empty()) return;
    st->cur = st->saved.back();
    st->saved.pop_back();
    st->ops.push_back(OP_RESTORE);
  }

  void hw_push_clip(neui_render_ctx_t raw, float x, float y, float w, float h)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    push_state(st);
    st->ops.push_back(OP_CLIP_RECT);
    put_f(st->ops, x); put_f(st->ops, y); put_f(st->ops, w); put_f(st->ops, h);
  }

  void hw_pop_clip(neui_render_ctx_t raw)
  {
    if (auto* st = static_cast<HwCtx*>(raw)) pop_state(st);
  }

  void hw_push_transform(neui_render_ctx_t raw)
  {
    if (auto* st = static_cast<HwCtx*>(raw)) push_state(st);
  }

  void hw_pop_transform(neui_render_ctx_t raw)
  {
    if (auto* st = static_cast<HwCtx*>(raw)) pop_state(st);
  }

  void hw_translate(neui_render_ctx_t raw, float dx, float dy)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    Mat& m = st->cur;
    m.e += m.a * dx + m.c * dy;
    m.f += m.b * dx + m.d * dy;
    st->ops.push_back(OP_TRANSLATE);
    put_f(st->ops, dx); put_f(st->ops, dy);
  }

  // Y-down: a positive angle turns clockwise on screen, as Canvas.rotate does.
  void hw_rotate(neui_render_ctx_t raw, float radians)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    Mat& m = st->cur;
    const float cs = std::cos(radians), sn = std::sin(radians);
    const Mat o = m;
    m.a = o.a * cs + o.c * sn;
    m.b = o.b * cs + o.d * sn;
    m.c = o.c * cs - o.a * sn;
    m.d = o.d * cs - o.b * sn;
    st->ops.push_back(OP_ROTATE);
    put_f(st->ops, radians * (180.0f / k_pi));
  }

  void hw_scale(neui_render_ctx_t raw, float sx, float sy)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    Mat& m = st->cur;
    m.a *= sx; m.b *= sx;
    m.c *= sy; m.d *= sy;
    st->ops.push_back(OP_SCALE);
    put_f(st->ops, sx); put_f(st->ops, sy);
  }

  void hw_get_device_transform(neui_render_ctx_t raw, float m[6])
  {
    auto* st = static_cast<HwCtx*>(raw);
    const float s = st ? st->scale : 1.0f;
    const Mat c = st ? st->cur : Mat();
    m[0] = c.a * s; m[1] = c.b * s; m[2] = c.c * s;
    m[3] = c.d * s; m[4] = c.e * s; m[5] = c.f * s;
  }

  uint32_t hw_get_context_generation(neui_render_ctx_t)
  {
    // HWUI re-creates its GPU resources itself (a lost context, a trimmed
    // cache); the Bitmap objects behind our handles never become invalid.
    return 0;
  }

  void hw_push_alpha(neui_render_ctx_t raw, float factor)
  {
    if (auto* st = static_cast<HwCtx*>(raw)) neui_detail::alpha_stack_push(st->alpha_stack, factor);
  }

  void hw_pop_alpha(neui_render_ctx_t raw)
  {
    if (auto* st = static_cast<HwCtx*>(raw)) neui_detail::alpha_stack_pop(st->alpha_stack);
  }

  // Italic asks Android for the family's italic face (Typeface.create with
  // italic = true). Unlike the desktop backends it cannot be told to keep the
  // upright font where there is none: Android synthesises a slant then.
  void hw_push_font_styled(neui_render_ctx_t raw, const char* family_utf8, int weight, bool italic)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    FontState fs;
    if (family_utf8 && *family_utf8) fs.family = family_utf8;
    fs.weight = weight;
    fs.italic = italic;
    st->font_stack.push_back(std::move(fs));
  }

  void hw_push_font(neui_render_ctx_t raw, const char* family_utf8, int weight)
  {
    hw_push_font_styled(raw, family_utf8, weight, false);
  }

  void hw_pop_font(neui_render_ctx_t raw)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (st && !st->font_stack.empty()) st->font_stack.pop_back();
  }

  // ---- Bitmaps ------------------------------------------------------------------------

  struct HwBitmap
  {
    int32_t  id = 0;
    uint32_t width_px = 0, height_px = 0;
    float    scale = 1.0f;
  };

  // Premultiplied BGRA <-> the RGBA bytes of an ARGB_8888 Bitmap (also
  // premultiplied): the same bytes with R and B swapped.
  void swap_rb_rows(const uint8_t* src, size_t src_stride, uint8_t* dst, size_t dst_stride,
                    uint32_t w, uint32_t h)
  {
    for (uint32_t y = 0; y < h; ++y) {
      const uint8_t* s = src + y * src_stride;
      uint8_t* d = dst + y * dst_stride;
      for (uint32_t x = 0; x < w; ++x, s += 4, d += 4) {
        d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3];
      }
    }
  }

  // A new ARGB_8888 Bitmap (local reference), optionally filled from BGRA.
  jobject new_java_bitmap(JNIEnv* e, uint32_t w, uint32_t h, const uint8_t* bgra, size_t src_stride = 0)
  {
    jobject bmp = e->CallStaticObjectMethod(g_renderer, m_create_bitmap,
                                            static_cast<jint>(w), static_cast<jint>(h));
    if (failed(e) || !bmp) return nullptr;
    if (bgra) {
      AndroidBitmapInfo info;
      void* px = nullptr;
      if (AndroidBitmap_getInfo(e, bmp, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
          info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
          AndroidBitmap_lockPixels(e, bmp, &px) != ANDROID_BITMAP_RESULT_SUCCESS || !px) {
        e->DeleteLocalRef(bmp);
        return nullptr;
      }
      swap_rb_rows(bgra, src_stride ? src_stride : static_cast<size_t>(w) * 4u, static_cast<uint8_t*>(px),
                   info.stride, w, h);
      AndroidBitmap_unlockPixels(e, bmp);
    }
    return bmp;
  }

  void* hw_create_bitmap(neui_render_ctx_t /*raw*/, uint32_t width_px, uint32_t height_px,
                         const uint8_t* bgra, float scale)
  {
    if (!g_jni_ok || !bgra || width_px == 0 || height_px == 0) return nullptr;
    JNIEnv* e = env();
    if (!e) return nullptr;
    LocalFrame lf(e, 4);
    jobject bmp = new_java_bitmap(e, width_px, height_px, bgra);
    if (!bmp) return nullptr;
    const jint id = e->CallStaticIntMethod(g_renderer, m_register_bitmap, bmp);
    if (failed(e) || id <= 0) return nullptr;
    auto* b = new HwBitmap();
    b->id = id;
    b->width_px = width_px;
    b->height_px = height_px;
    b->scale = scale > 0.0f ? scale : 1.0f;
    return b;
  }

  void hw_destroy_bitmap(neui_render_ctx_t /*raw*/, void* bitmap)
  {
    auto* b = static_cast<HwBitmap*>(bitmap);
    if (!b) return;
    if (g_frames_open > 0) {
      deferred_bitmaps().push_back(b->id);
    } else if (JNIEnv* e = env()) {
      release_bitmap_now(e, b->id);
    }
    delete b;
  }

  void hw_draw_bitmap(neui_render_ctx_t raw, void* bitmap,
                      float src_x, float src_y, float src_w, float src_h,
                      float dst_x, float dst_y, float dst_w, float dst_h, uint32_t tint)
  {
    auto* st = static_cast<HwCtx*>(raw);
    auto* b = static_cast<HwBitmap*>(bitmap);
    if (!st || !b || !(dst_w > 0.0f) || !(dst_h > 0.0f)) return;
    // Source region in bitmap pixels; src_w/h <= 0 => the whole bitmap. It
    // arrives in the bitmap's logical units, hence the scale.
    const bool whole = !(src_w > 0.0f) || !(src_h > 0.0f);
    const float sx = whole ? 0.0f : src_x * b->scale;
    const float sy = whole ? 0.0f : src_y * b->scale;
    const float sw = whole ? static_cast<float>(b->width_px)  : src_w * b->scale;
    const float sh = whole ? static_cast<float>(b->height_px) : src_h * b->scale;
    if (!(sw > 0.0f) || !(sh > 0.0f)) return;
    float a = current_alpha(st);
    const bool tinted = tint != 0xFFFFFFFFu;
    if (tinted) a *= static_cast<float>((tint >> 24) & 0xFFu) / 255.0f;
    auto& ops = st->ops;
    ops.push_back(OP_BITMAP);
    ops.push_back(b->id);
    put_f(ops, sx); put_f(ops, sy); put_f(ops, sw); put_f(ops, sh);
    put_f(ops, dst_x); put_f(ops, dst_y); put_f(ops, dst_w); put_f(ops, dst_h);
    put_f(ops, a);
    ops.push_back(tinted ? 1 : 0);
    ops.push_back(static_cast<int32_t>(tint | 0xFF000000u));
  }

  // ---- Paths --------------------------------------------------------------------------

  void hw_begin_path(neui_render_ctx_t raw)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    st->path.clear();
    st->has_point = false;
    st->eo_fill = false;
  }

  void hw_move_to(neui_render_ctx_t raw, float x, float y)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    float bx, by;
    path_point(st, x, y, bx, by);
    path_move(st, bx, by);
  }

  void hw_line_to(neui_render_ctx_t raw, float x, float y)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    float bx, by;
    path_point(st, x, y, bx, by);
    path_line(st, bx, by);
  }

  // An arc as cubic Béziers of at most a quarter turn each. As in Cairo and
  // Canvas 2D a line joins the current point to the arc's start (a move when
  // there is none). Y-down: a positive sweep runs clockwise on screen. A
  // sweep of a full turn or more draws the full circle once.
  void hw_arc(neui_render_ctx_t raw, float cx, float cy, float radius,
              float start_rad, float end_rad)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    const float r = radius > 0.0f ? radius : 0.0f;
    float sweep = end_rad - start_rad;
    if (!(std::fabs(sweep) < 2.0f * k_pi)) sweep = sweep < 0.0f ? -2.0f * k_pi : 2.0f * k_pi;
    float bx, by;
    path_point(st, cx + r * std::cos(start_rad), cy + r * std::sin(start_rad), bx, by);
    path_line(st, bx, by);
    if (r == 0.0f || sweep == 0.0f) return;
    const int n = std::max(1, static_cast<int>(std::ceil(std::fabs(sweep) / (k_pi * 0.5f) - 1e-4f)));
    const float step = sweep / static_cast<float>(n);
    const float k = 4.0f / 3.0f * std::tan(step / 4.0f);
    float a0 = start_rad;
    for (int i = 0; i < n; ++i) {
      const float a1 = (i == n - 1) ? start_rad + sweep : a0 + step;
      const float c0 = std::cos(a0), s0 = std::sin(a0), c1 = std::cos(a1), s1 = std::sin(a1);
      float p[6];
      path_point(st, cx + r * (c0 - k * s0), cy + r * (s0 + k * c0), p[0], p[1]);
      path_point(st, cx + r * (c1 + k * s1), cy + r * (s1 - k * c1), p[2], p[3]);
      path_point(st, cx + r * c1, cy + r * s1, p[4], p[5]);
      st->path.push_back({ V_CUBIC, { p[0], p[1], p[2], p[3], p[4], p[5] } });
      st->pt_x = p[4]; st->pt_y = p[5];
      a0 = a1;
    }
  }

  void hw_close_path(neui_render_ctx_t raw)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st || !st->has_point) return;
    st->path.push_back({ V_CLOSE, { 0, 0, 0, 0, 0, 0 } });
    st->pt_x = st->start_x;
    st->pt_y = st->start_y;
  }

  void hw_quad_to(neui_render_ctx_t raw, float cx, float cy, float x, float y)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    float c[2], p[2];
    path_point(st, cx, cy, c[0], c[1]);
    path_point(st, x, y, p[0], p[1]);
    if (!st->has_point) path_move(st, c[0], c[1]);   // as Canvas 2D
    st->path.push_back({ V_QUAD, { c[0], c[1], p[0], p[1], 0, 0 } });
    st->pt_x = p[0]; st->pt_y = p[1];
  }

  void hw_cubic_to(neui_render_ctx_t raw, float c1x, float c1y, float c2x, float c2y,
                   float x, float y)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return;
    float p[6];
    path_point(st, c1x, c1y, p[0], p[1]);
    path_point(st, c2x, c2y, p[2], p[3]);
    path_point(st, x, y, p[4], p[5]);
    if (!st->has_point) path_move(st, p[0], p[1]);
    st->path.push_back({ V_CUBIC, { p[0], p[1], p[2], p[3], p[4], p[5] } });
    st->pt_x = p[4]; st->pt_y = p[5];
  }

  void hw_set_fill_rule(neui_render_ctx_t raw, neui_fill_rule_t rule)
  {
    if (auto* st = static_cast<HwCtx*>(raw)) st->eo_fill = (rule == NEUI_FILL_RULE_EVENODD);
  }

  void hw_fill_path(neui_render_ctx_t raw, uint32_t argb)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st || !emit_path(st)) return;
    st->ops.push_back(OP_FILL_PATH);
    st->ops.push_back(color_with_alpha(argb, current_alpha(st)));
    st->ops.push_back(st->eo_fill ? 1 : 0);
  }

  void hw_stroke_path_styled(neui_render_ctx_t raw, float stroke_width, uint32_t argb,
                             const neui_stroke_style_t* style)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st || !(stroke_width > 0.0f) || !emit_path(st)) return;   // as hw_draw_rect
    emit_stroke_style(st, stroke_width, style);
    st->ops.push_back(OP_STROKE_PATH);
    st->ops.push_back(color_with_alpha(argb, current_alpha(st)));
  }

  void hw_stroke_path(neui_render_ctx_t raw, float stroke_width, uint32_t argb)
  {
    hw_stroke_path_styled(raw, stroke_width, argb, nullptr);
  }

  // ---- Gradients (Android shaders do all three extend modes natively) -----------

  void hw_fill_rect_gradient(neui_render_ctx_t raw, float x, float y, float w, float h,
                             const neui_gradient_t* g)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st || !emit_gradient(st, g)) return;
    st->ops.push_back(OP_FILL_RECT_SHADER);
    put_f(st->ops, x); put_f(st->ops, y); put_f(st->ops, w); put_f(st->ops, h);
  }

  void hw_fill_path_gradient(neui_render_ctx_t raw, const neui_gradient_t* g)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st || !g || !g->stops || g->stop_count < 2 || !emit_path(st)) return;
    if (!emit_gradient(st, g)) return;
    st->ops.push_back(OP_FILL_PATH_SHADER);
    st->ops.push_back(st->eo_fill ? 1 : 0);
  }

  void hw_stroke_path_gradient(neui_render_ctx_t raw, float stroke_width,
                               const neui_gradient_t* g, const neui_stroke_style_t* style)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st || !(stroke_width > 0.0f) || !g || !g->stops || g->stop_count < 2 ||
        !emit_path(st))
      return;
    if (!emit_gradient(st, g)) return;
    emit_stroke_style(st, stroke_width, style);
    st->ops.push_back(OP_STROKE_PATH_SHADER);
  }

  // ---- Client fonts -------------------------------------------------------------------
  // Android builds a Typeface from bytes but cannot say what family it is, so
  // the name comes from the font's own `name` table (as on Canvas 2D).

  void copy_family(const std::string& fam, char* out, uint32_t cap)
  {
    if (!out || cap == 0) return;
    size_t n = fam.size();
    if (n > cap - 1) n = cap - 1;
    std::memcpy(out, fam.data(), n);
    out[n] = '\0';
  }

  bool hw_register_font(const uint8_t* data, uint32_t len, char* out_family, uint32_t cap,
                        uint64_t* out_token)
  {
    if (out_family && cap) out_family[0] = '\0';
    if (out_token) *out_token = 0;
    std::string family;
    int weight = 400;
    if (!g_jni_ok || !neui_detail::sfnt_family(data, len, family, weight)) return false;
    JNIEnv* e = env();
    if (!e) return false;
    LocalFrame lf(e, 4);
    jbyteArray bytes = e->NewByteArray(static_cast<jsize>(len));
    if (!bytes) { failed(e); return false; }
    e->SetByteArrayRegion(bytes, 0, static_cast<jsize>(len), reinterpret_cast<const jbyte*>(data));
    jstring fam = new_jstring(e, family.c_str());
    if (!fam) return false;
    const jint tok = e->CallStaticIntMethod(g_renderer, m_register_font, bytes, fam);
    if (failed(e) || tok <= 0) return false;
    fonts_changed();
    copy_family(family, out_family, cap);
    if (out_token) *out_token = static_cast<uint64_t>(tok);
    return true;
  }

  bool hw_register_font_file(const char* path, char* out_family, uint32_t cap, uint64_t* out_token)
  {
    if (out_family && cap) out_family[0] = '\0';
    if (out_token) *out_token = 0;
    if (!path || !*path) return false;
    // The APK's assets for a relative name (bundled_bytes_reader), then the
    // file system.
    std::string bytes;
    if (!neui_detail::read_file_bytes(path, bytes)) return false;
    return hw_register_font(reinterpret_cast<const uint8_t*>(bytes.data()),
                            static_cast<uint32_t>(bytes.size()), out_family, cap, out_token);
  }

  void hw_unregister_font(uint64_t token)
  {
    if (!token || !g_jni_ok) return;
    if (JNIEnv* e = env()) {
      e->CallStaticVoidMethod(g_renderer, m_unregister_font, static_cast<jint>(token));
      failed(e);
    }
    fonts_changed();
  }

  // ---- Off-screen contexts (NEUI_ASSET_KIND_SURFACE): a software Canvas(Bitmap)

  neui_render_ctx_t hw_create_offscreen_context(uint32_t width_px, uint32_t height_px, float scale)
  {
    if (!g_jni_ok || width_px == 0 || height_px == 0) return nullptr;
    JNIEnv* e = env();
    if (!e) return nullptr;
    LocalFrame lf(e, 4);
    jobject bmp = new_java_bitmap(e, width_px, height_px, nullptr);
    if (!bmp) return nullptr;
    auto* st = new HwCtx();
    st->bitmap = e->NewGlobalRef(bmp);
    st->offscreen = true;
    st->w_px = width_px;
    st->h_px = height_px;
    st->scale = scale > 0.0f ? scale : 1.0f;
    return st;
  }

  bool hw_read_pixels_bgra(neui_render_ctx_t raw, uint8_t* out_bgra)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st || !st->offscreen || !st->bitmap || !out_bgra) return false;
    JNIEnv* e = env();
    if (!e) return false;
    AndroidBitmapInfo info;
    void* px = nullptr;
    if (AndroidBitmap_getInfo(e, st->bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
        info.width != st->w_px || info.height != st->h_px ||
        AndroidBitmap_lockPixels(e, st->bitmap, &px) != ANDROID_BITMAP_RESULT_SUCCESS || !px)
      return false;
    swap_rb_rows(static_cast<const uint8_t*>(px), info.stride, out_bgra,
                 static_cast<size_t>(st->w_px) * 4u, st->w_px, st->h_px);
    AndroidBitmap_unlockPixels(e, st->bitmap);
    return true;
  }

  // ---- Partial repaint (plans/android-host.md decision 3, Stage 6) ---------------
  //
  // A partial frame is recorded into one patch node of the target's tree
  // (root = { base, patch[0..K-1] }, org.neui.NeuiSurfaceTarget) instead of
  // re-recording base, so a frame replays only the host's culled ops and HWUI
  // sees only that node change. Accepted only while the target says its
  // retained content is what this context last presented (canPatch: same
  // surface, size and renderer path) and the pool has a slot for it
  // (hosts/shared/android/patch_pool_android.h). Off-screen contexts are
  // always full.
  constexpr int32_t k_patch_software = 1 << 30;   // NeuiSurfaceTarget.PATCH_SOFTWARE

  bool hw_set_frame_damage(neui_render_ctx_t raw, const float* rects_xywh, int count)
  {
    auto* st = static_cast<HwCtx*>(raw);
    if (!st) return false;
    st->pending_partial = false;
    st->pending_plan = neui_detail::PatchPool::Plan{};
    st->pending_gen = -1;
    st->pending_software = false;
    if (!rects_xywh || count <= 0 || st->offscreen || !st->target) return false;
    if (st->pool.slots() == 0) { ++g_stats.off; return false; }
    if (!st->pool.ready() || st->base_w != st->w_px || st->base_h != st->h_px ||
        st->base_scale != st->scale) {
      ++g_stats.no_base;
      return false;
    }
    JNIEnv* e = env();
    if (!e || !g_jni_ok) return false;
    const jint gen = e->CallIntMethod(st->target, m_can_patch, static_cast<jint>(st->w_px),
                                      static_cast<jint>(st->h_px));
    ++g_stats.jni;
    if (failed(e) || gen < 0) {
      st->pool.lost();
      ++g_stats.java_refused;
      return false;
    }
    const auto rects = neui_detail::patch_device_rects(rects_xywh, count, st->scale,
                                                       static_cast<int>(st->w_px),
                                                       static_cast<int>(st->h_px));
    neui_detail::PatchPool::Plan plan;
    if (gen & k_patch_software) {
      // The software path copies the damage from a scratch bitmap into the
      // frame it keeps: no nodes, no overdraw, no slot. Every partial frame
      // is accepted (the pool's bookkeeping is for the GPU tree only).
      plan.rects = rects;
      for (const auto& r : rects) plan.bounds = neui_detail::damage_rect_union(plan.bounds, r);
      plan.slot = rects.empty() ? -1 : 0;
      st->pending_partial = true;
      st->pending_software = true;
      st->pending_plan = std::move(plan);
      st->pending_gen = gen & ~k_patch_software;
      return true;
    }
    switch (st->pool.plan(rects, static_cast<int>(st->w_px), static_cast<int>(st->h_px), plan)) {
      case neui_detail::PatchPool::plan_ok: break;
      case neui_detail::PatchPool::refuse_no_base:   ++g_stats.no_base;   return false;
      case neui_detail::PatchPool::refuse_pool_full: ++g_stats.pool_full; return false;
      case neui_detail::PatchPool::refuse_overdraw:  ++g_stats.overdraw;  return false;
      case neui_detail::PatchPool::refuse_cost:      ++g_stats.cost;      return false;
    }
    st->pending_partial = true;
    st->pending_plan = std::move(plan);
    st->pending_gen = gen;
    return true;
  }

  // ---- GPU shader programs (Stage 8: AGSL through RuntimeShader, API 33+) ----
  //
  // The host emits each .nsl program as AGSL (src/shader/nsl.h, emit_agsl);
  // the Java side makes one RuntimeShader per program (org.neui.NeuiShaders)
  // and a draw is one op in the command buffer: the program, the device rect,
  // the constant buffer and the bitmaps of its samplers. The replay sets the
  // uniforms and draws the rect in device px on the hardware canvas, so a
  // full frame records it into base and a partial one into its patch node
  // like any other op. A display list keeps HWUI's own reference to the
  // shader it recorded (Skia's immutable shader object, with the uniforms of
  // that draw), so destroying a program - or its Java object being dropped -
  // never pulls it from under a retained node, as with bitmaps.
  //
  // GPU only where the result is exact enough to be used: never into an
  // off-screen context (a software Canvas), never while the target draws in
  // software (the fallback, NEUI_ANDROID_RENDER=software), never below API 33,
  // and not with NEUI_ANDROID_SHADERS=cpu (an A/B switch, read once). Each of
  // these declines the program or the draw, and the host draws the CPU
  // executor's image instead, as before.

  struct HwProgram
  {
    int32_t id = 0;
  };

  bool shaders_allowed()
  {
    static const bool ok = [] {
      if (android_get_device_api_level() < 33) return false;
      const char* v = std::getenv("NEUI_ANDROID_SHADERS");
      if (v && (std::strcmp(v, "cpu") == 0 || std::strcmp(v, "0") == 0)) {
        __android_log_print(ANDROID_LOG_INFO, k_tag, "GPU shaders off (NEUI_ANDROID_SHADERS=%s)", v);
        return false;
      }
      return true;
    }();
    return ok;
  }

  void* hw_create_shader_program(int lang, const char* src, size_t len)
  {
    if (lang != NEUI_SHADER_LANG_AGSL || !src || !len || !g_jni_ok || !shaders_allowed()) return nullptr;
    JNIEnv* e = env();
    if (!e) return nullptr;
    LocalFrame lf(e, 4);
    const std::string text(src, len);
    jstring js = new_jstring(e, text.c_str());
    if (!js) return nullptr;
    const jint id = e->CallStaticIntMethod(g_renderer, m_create_shader, js);
    if (failed(e) || id <= 0) return nullptr;
    auto* p = new HwProgram();
    p->id = id;
    return p;
  }

  std::unordered_map<int32_t, bool>& broken_shaders();

  void hw_destroy_shader_program(void* program)
  {
    auto* p = static_cast<HwProgram*>(program);
    if (!p) return;
    broken_shaders().erase(p->id);
    if (g_frames_open > 0) {
      deferred_shaders().push_back(p->id);
    } else if (JNIEnv* e = env()) {
      e->CallStaticVoidMethod(g_renderer, m_release_shader, p->id);
      failed(e);
    }
    delete p;
  }

  int hw_shader_program_language(void) { return NEUI_SHADER_LANG_AGSL; }

  // Bitmaps for samplers, one per content id, kept within a byte budget
  // (least recently used go first, never one a frame being recorded uses:
  // g_tex_frame_start is the stamp of the newest window frame's start, so a
  // frame whose bitmaps together pass the budget keeps them all and the
  // cache shrinks back afterwards). A bitmap with content id 0 is made for one
  // draw and released after the frame (deferred_bitmaps). Dropping a bitmap
  // never pulls it from under a display list (Stage 0, item 5). The backend
  // is not told when an asset goes, so a released bitmap's upload stays until
  // the budget evicts it: at most 32 MiB of stale bitmaps.
  struct TexEntry { int32_t id; size_t bytes; uint64_t stamp; };
  std::unordered_map<uint64_t, TexEntry>& tex_cache()
  {
    static auto* m = new std::unordered_map<uint64_t, TexEntry>();
    return *m;
  }
  size_t   g_tex_bytes = 0;
  uint64_t g_tex_stamp = 0;
  uint64_t g_tex_frame_start = 0;
  constexpr size_t k_tex_budget = size_t(32) << 20;

  void begin_texture_frame() { g_tex_frame_start = ++g_tex_stamp; }

  void release_bitmap_id(int32_t id)
  {
    if (g_frames_open > 0) deferred_bitmaps().push_back(id);
    else if (JNIEnv* e = env()) release_bitmap_now(e, id);
  }

  void tex_evict()
  {
    auto& m = tex_cache();
    while (g_tex_bytes > k_tex_budget) {
      auto victim = m.end();
      for (auto it = m.begin(); it != m.end(); ++it)
        if (it->second.stamp < g_tex_frame_start && (victim == m.end() || it->second.stamp < victim->second.stamp))
          victim = it;
      if (victim == m.end()) return;
      g_tex_bytes -= victim->second.bytes;
      release_bitmap_id(victim->second.id);
      m.erase(victim);
    }
  }

  // The largest sampler bitmap side the hardware canvas takes (asked once).
  int max_tex_side(JNIEnv* e)
  {
    static int side = -1;
    if (side < 0) {
      side = e->CallStaticIntMethod(g_renderer, m_max_tex_side);
      if (failed(e)) side = 0;
    }
    return side;
  }

  // The Java bitmap id for a sampler's bitmap; 0 = unbound. `failed_out`
  // when it could not be made (or is larger than the GPU takes): the draw is
  // then refused and the CPU draws the shader.
  int32_t tex_bitmap(JNIEnv* e, const neui_shader_texture_desc_t& d, bool& failed_out)
  {
    if (!d.bgra || d.width_px == 0 || d.height_px == 0 || d.stride < static_cast<size_t>(d.width_px) * 4u) return 0;
    const int side = max_tex_side(e);
    if (side <= 0 || d.width_px > static_cast<uint32_t>(side) || d.height_px > static_cast<uint32_t>(side)) {
      failed_out = true;
      return 0;
    }
    auto& m = tex_cache();
    if (d.content_id) {
      auto it = m.find(d.content_id);
      if (it != m.end()) {
        it->second.stamp = ++g_tex_stamp;
        return it->second.id;
      }
    }
    LocalFrame lf(e, 4);
    jobject bmp = new_java_bitmap(e, d.width_px, d.height_px, d.bgra, d.stride);
    if (!bmp) { failed_out = true; return 0; }
    const jint id = e->CallStaticIntMethod(g_renderer, m_register_bitmap, bmp);
    if (failed(e) || id <= 0) { failed_out = true; return 0; }
    if (!d.content_id) {
      deferred_bitmaps().push_back(id);   // this frame only
      return id;
    }
    const size_t bytes = static_cast<size_t>(d.width_px) * d.height_px * 4u;
    m.emplace(d.content_id, TexEntry{ id, bytes, ++g_tex_stamp });
    g_tex_bytes += bytes;
    tex_evict();
    return id;
  }

  // Programs whose draw the Java side could not record (NeuiShaders.draw):
  // kept on the CPU while they live. The frame that met them was not
  // presented (the target reported it dropped), so the platform repaints it -
  // with the CPU executor's image for these. An entry goes with its program
  // (hw_destroy_shader_program), so the set holds at most one entry per live
  // program.
  std::unordered_map<int32_t, bool>& broken_shaders()
  {
    static auto* m = new std::unordered_map<int32_t, bool>();
    return *m;
  }

  void take_failed_shaders(JNIEnv* e)
  {
    LocalFrame lf(e, 2);
    auto arr = static_cast<jintArray>(e->CallStaticObjectMethod(g_renderer, m_take_failed));
    ++g_stats.jni;
    if (failed(e) || !arr) return;
    const jsize n = e->GetArrayLength(arr);
    std::vector<jint> ids(static_cast<size_t>(n));
    if (n) e->GetIntArrayRegion(arr, 0, n, ids.data());
    for (jint id : ids) {
      if (id < 0) {
        // A sampler bitmap that was gone at the replay: forget its upload
        // (the next frame makes it again); the program is not to blame.
        auto& m = tex_cache();
        for (auto it = m.begin(); it != m.end(); ++it)
          if (it->second.id == -id) {
            g_tex_bytes -= it->second.bytes;
            m.erase(it);
            break;
          }
        continue;
      }
      if (!broken_shaders()[id])
        __android_log_print(ANDROID_LOG_WARN, k_tag, "GPU shader program %d failed to draw: on the CPU from now on",
                            static_cast<int>(id));
      broken_shaders()[id] = true;
    }
  }

  // Whether this frame's shader draws may go to the GPU (asked once a frame).
  bool shader_frame_gpu(HwCtx* st)
  {
    if (st->offscreen || !st->target || !st->in_frame) return false;
    if (st->shader_gpu < 0) {
      JNIEnv* e = env();
      bool gpu = false;
      if (e) {
        gpu = e->CallBooleanMethod(st->target, m_shaders_on_gpu) == JNI_TRUE;
        ++g_stats.jni;
        if (failed(e)) gpu = false;
      }
      st->shader_gpu = gpu ? 1 : 0;
    }
    return st->shader_gpu == 1;
  }

  // OP_RUNTIME_SHADER: program id, device x, y, w, h, constant count, the
  // constants (opacity folded in), sampler count, then per sampler its
  // bitmap id (0 = unbound) and size in texels.
  bool emit_shader_draw(neui_render_ctx_t raw, void* program, int32_t x, int32_t y, uint32_t w, uint32_t h,
                        const float* constants, uint32_t count, const neui_shader_texture_desc_t* tex,
                        uint32_t tex_count)
  {
    auto* st = static_cast<HwCtx*>(raw);
    auto* p = static_cast<HwProgram*>(program);
    if (!st || !p || !constants || count <= NEUI_SHADER_OPACITY_INDEX || w == 0 || h == 0 ||
        w > 16384 || h > 16384 || tex_count > 4 || (tex_count && !tex))
      return false;
    if (!shader_frame_gpu(st)) return false;
    if (!broken_shaders().empty()) {
      auto it = broken_shaders().find(p->id);
      if (it != broken_shaders().end() && it->second) return false;
    }
    JNIEnv* e = env();
    if (!e) return false;
    int32_t ids[4] = { 0, 0, 0, 0 };
    bool bad = false;
    for (uint32_t i = 0; i < tex_count; ++i) ids[i] = tex_bitmap(e, tex[i], bad);
    if (bad) return false;
    st->frame_shaders = true;
    auto& ops = st->ops;
    ops.push_back(OP_RUNTIME_SHADER);
    ops.push_back(p->id);
    ops.push_back(x); ops.push_back(y);
    ops.push_back(static_cast<int32_t>(w)); ops.push_back(static_cast<int32_t>(h));
    ops.push_back(static_cast<int32_t>(count));
    const float a = current_alpha(st);
    for (uint32_t i = 0; i < count; ++i)
      put_f(ops, i == NEUI_SHADER_OPACITY_INDEX ? constants[i] * a : constants[i]);
    ops.push_back(static_cast<int32_t>(tex_count));
    for (uint32_t i = 0; i < tex_count; ++i) {
      ops.push_back(ids[i]);
      ops.push_back(ids[i] ? static_cast<int32_t>(tex[i].width_px) : 0);
      ops.push_back(ids[i] ? static_cast<int32_t>(tex[i].height_px) : 0);
    }
    return true;
  }

  bool hw_draw_shader_program(neui_render_ctx_t raw, void* program, int32_t x, int32_t y, uint32_t w,
                              uint32_t h, const float* constants, uint32_t count)
  {
    return emit_shader_draw(raw, program, x, y, w, h, constants, count, nullptr, 0);
  }

  bool hw_draw_shader_program_textured(neui_render_ctx_t raw, void* program, int32_t x, int32_t y, uint32_t w,
                                       uint32_t h, const float* constants, uint32_t count,
                                       const neui_shader_texture_desc_t* tex, uint32_t tex_count)
  {
    return emit_shader_draw(raw, program, x, y, w, h, constants, count, tex, tex_count);
  }

  neui_render_backend_t g_backend = {
    NEUI_VERSION,
    hw_create_context,
    hw_destroy_context,
    hw_resize,
    hw_begin_frame,
    hw_end_frame,
    hw_fill_rect,
    hw_draw_rect,
    hw_get_scale_factor,
    hw_update_dpi,
    hw_draw_text,
    hw_measure_text,
    hw_push_clip,
    hw_pop_clip,
    hw_create_bitmap,
    hw_destroy_bitmap,
    hw_draw_bitmap,
    hw_begin_path,
    hw_move_to,
    hw_line_to,
    hw_arc,
    hw_close_path,
    hw_fill_path,
    hw_stroke_path,
    hw_push_transform,
    hw_pop_transform,
    hw_translate,
    hw_rotate,
    hw_scale,
    hw_get_context_generation,
    hw_push_alpha,
    hw_pop_alpha,
    hw_push_font,
    hw_pop_font,
    hw_create_offscreen_context,
    hw_read_pixels_bgra,
    hw_register_font,
    hw_register_font_file,
    hw_unregister_font,
    hw_fill_rect_gradient,
    hw_fill_path_gradient,
    hw_cubic_to,
    hw_quad_to,
    hw_set_fill_rule,
    hw_stroke_path_styled,
    hw_stroke_path_gradient,
    hw_font_metrics,
    hw_push_font_styled,
    hw_set_frame_damage,
    hw_get_device_transform,
    hw_create_shader_program,
    hw_destroy_shader_program,
    hw_draw_shader_program,
    hw_draw_shader_program_textured,
    hw_shader_program_language,
  };

  jclass global_class(JNIEnv* e, const char* name)
  {
    jclass local = e->FindClass(name);
    if (!local) { failed(e); return nullptr; }
    auto* g = static_cast<jclass>(e->NewGlobalRef(local));
    e->DeleteLocalRef(local);
    return g;
  }

  jmethodID static_method(JNIEnv* e, jclass c, const char* name, const char* sig)
  {
    jmethodID m = c ? e->GetStaticMethodID(c, name, sig) : nullptr;
    if (!m) failed(e);
    return m;
  }

  jmethodID method(JNIEnv* e, jclass c, const char* name, const char* sig)
  {
    jmethodID m = c ? e->GetMethodID(c, name, sig) : nullptr;
    if (!m) failed(e);
    return m;
  }
} // namespace

  bool jni_init(JNIEnv* e)
  {
    if (g_jni_ok) return true;
    if (!e || e->GetJavaVM(&g_vm) != JNI_OK) return false;
    g_renderer = global_class(e, "org/neui/NeuiRenderer");
    g_target   = global_class(e, "org/neui/NeuiSurfaceTarget");
    m_create_bitmap   = static_method(e, g_renderer, "createBitmap", "(II)Landroid/graphics/Bitmap;");
    m_register_bitmap = static_method(e, g_renderer, "registerBitmap", "(Landroid/graphics/Bitmap;)I");
    m_release_bitmap  = static_method(e, g_renderer, "releaseBitmap", "(I)V");
    m_define_font     = static_method(e, g_renderer, "defineFont", "(ILjava/lang/String;IZ)V");
    m_measure         = static_method(e, g_renderer, "measure", "(IF[CI)F");
    m_metrics         = static_method(e, g_renderer, "metrics", "(IF[F)V");
    m_register_font   = static_method(e, g_renderer, "registerFont", "([BLjava/lang/String;)I");
    m_unregister_font = static_method(e, g_renderer, "unregisterFont", "(I)V");
    m_drop_fonts      = static_method(e, g_renderer, "dropFontsBelow", "(I)V");
    m_replay_bitmap   = static_method(e, g_renderer, "replayToBitmap",
                                      "(Landroid/graphics/Bitmap;[II[C)Z");
    m_present         = method(e, g_target, "present", "([II[CJ)I");
    m_last_hw         = method(e, g_target, "lastFrameHardware", "()Z");
    m_release_render  = method(e, g_target, "releaseRenderer", "()V");
    m_can_patch       = method(e, g_target, "canPatch", "(II)I");
    m_present_patch   = method(e, g_target, "presentPatch", "([II[CJ[II)I");
    m_create_shader   = static_method(e, g_renderer, "createShader", "(Ljava/lang/String;)I");
    m_release_shader  = static_method(e, g_renderer, "releaseShader", "(I)V");
    m_shaders_on_gpu  = method(e, g_target, "shadersOnGpu", "()Z");
    m_take_failed     = static_method(e, g_renderer, "takeFailedShaders", "()[I");
    m_max_tex_side    = static_method(e, g_renderer, "maxShaderBitmapSide", "()I");
    g_jni_ok = m_create_bitmap && m_register_bitmap && m_release_bitmap && m_define_font &&
               m_measure && m_metrics && m_register_font && m_unregister_font && m_drop_fonts &&
               m_replay_bitmap && m_present && m_last_hw && m_release_render &&
               m_can_patch && m_present_patch && m_create_shader && m_release_shader && m_shaders_on_gpu &&
               m_take_failed && m_max_tex_side;
    if (!g_jni_ok)
      __android_log_print(ANDROID_LOG_ERROR, k_tag,
                          "HWUI backend: the org.neui Java glue is missing from the APK");
    return g_jni_ok;
  }

  neui_render_backend_t* get_backend() { return &g_backend; }

  jstring new_jstring(JNIEnv* e, const char* utf8)
  {
    if (!e) return nullptr;
    std::vector<jchar> u16;
    if (utf8) append_utf16(u16, utf8, std::strlen(utf8));
    static const jchar k_empty = 0;
    jstring s = e->NewString(u16.empty() ? &k_empty : u16.data(), static_cast<jsize>(u16.size()));
    if (failed(e)) return nullptr;
    return s;
  }

  void set_scale(neui_render_ctx_t ctx, float scale)
  {
    auto* st = static_cast<HwCtx*>(ctx);
    if (st && scale > 0.0f) st->scale = scale;
  }

  void set_vsync_time(int64_t vsync_ns) { g_vsync_ns = vsync_ns; }

  PresentStatus last_present_status(neui_render_ctx_t ctx)
  {
    auto* st = static_cast<HwCtx*>(ctx);
    return st ? st->status : present_failed;
  }

  bool last_frame_hardware(neui_render_ctx_t ctx)
  {
    auto* st = static_cast<HwCtx*>(ctx);
    return st && st->hardware;
  }

} // namespace neui_hwui_backend
