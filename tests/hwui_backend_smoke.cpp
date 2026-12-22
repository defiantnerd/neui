// Acceptance harness for the Android HWUI backend (plans/android-host.md) -
// the Android twin of cairo_backend_smoke.cpp / canvas2d_backend_smoke.cpp,
// with the same checks over off-screen contexts and read_pixels_bgra, plus
// the semantics this backend has to reproduce by hand: path points mapped by
// the transform current when they are ADDED (android.graphics.Path is mapped
// when drawn), a full-turn arc, the alpha stack, the multiplicative tint, the
// clip stack's balance and a byte-exact premultiplied round trip.
//
// Off-screen contexts are a software Canvas(Bitmap), the same replay the GPU
// path records with, so this covers the encoder and the Java replayer. It
// needs the Android framework (android.graphics), so it runs inside a small
// test APK as an Instrumentation (tests/android/java/org/neui/test/HwuiSmoke.java):
//
//   tests/android/instrument_run.sh org.neui.tests.hwui_smoke/org.neui.test.HwuiSmoke \
//       <build>/apk/neui_hwui_smoke/neui_hwui_smoke.apk
//
// which ctest runs on Android. The report travels back as the
// instrumentation's result, and to logcat (tag neui-smoke).

#include <neui/neui.h>
#include "../backends/hwui/hwui_backend.h"

#include <android/api-level.h>
#include <android/log.h>
#include <dirent.h>
#include <jni.h>

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
int g_failures = 0;
std::string g_report;

void say(const char* fmt, ...)
{
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  __android_log_print(ANDROID_LOG_INFO, "neui-smoke", "%s", buf);
  g_report += buf;
  g_report += '\n';
}

void check(bool cond, const char* what)
{
  if (!cond) { say("FAIL: %s", what); ++g_failures; }
  else       { say("ok:   %s", what); }
}

// BGRA8 (premultiplied, top-down) pixel accessors on the read-back buffer.
inline const uint8_t* px(const std::vector<uint8_t>& buf, int w, int x, int y)
{
  return buf.data() + (static_cast<size_t>(y) * w + x) * 4;
}

bool near(int a, int b, int tol) { return a - b <= tol && b - a <= tol; }

void run_smoke()
{
  neui_render_backend_t* be = neui_hwui_backend::get_backend();
  check(be != nullptr, "get_backend() non-null");
  if (!be) return;

  const uint32_t W = 64, H = 64;
  neui_render_ctx_t ctx = be->create_offscreen_context(W, H, 1.0f);
  check(ctx != nullptr, "create_offscreen_context");
  if (!ctx) return;
  std::vector<uint8_t> out(static_cast<size_t>(W) * H * 4, 0xAB);

  // --- Draw a frame: black clear, centred red square, an arc, a bitmap. -----
  be->begin_frame(ctx, 0xFF000000u);                  // opaque black
  be->fill_rect(ctx, 16, 16, 32, 32, 0xFFFF0000u);    // opaque red square
  be->begin_path(ctx);
  be->move_to(ctx, 4, 4);
  be->arc(ctx, 4, 4, 6, 0.0f, 1.5707963f);            // 0..pi/2 (clockwise, Y-down)
  be->close_path(ctx);
  be->fill_path(ctx, 0xFF00FF00u);                    // green
  std::vector<uint8_t> tile(4 * 4 * 4);
  for (int i = 0; i < 4 * 4; ++i) {
    tile[i*4+0] = 255; tile[i*4+1] = 0; tile[i*4+2] = 0; tile[i*4+3] = 255;   // blue
  }
  void* bmp = be->create_bitmap(ctx, 4, 4, tile.data(), 1.0f);
  check(bmp != nullptr, "create_bitmap");
  if (bmp) be->draw_bitmap(ctx, bmp, 0, 0, 0, 0, 52, 52, 8, 8, 0xFFFFFFFFu);
  be->draw_text(ctx, 2, 40, 40, 16, "Ag", 12.0f, 0xFFFFFFFFu);
  be->end_frame(ctx);

  check(be->read_pixels_bgra(ctx, out.data()), "read_pixels_bgra");
  const uint8_t* c = px(out, W, 32, 32);
  check(c[0] == 0 && c[1] == 0 && c[2] == 255 && c[3] == 255, "centre pixel is opaque red");
  const uint8_t* k = px(out, W, 60, 30);
  check(k[0] == 0 && k[1] == 0 && k[2] == 0 && k[3] == 255, "background pixel is opaque black");
  const uint8_t* b = px(out, W, 55, 55);
  check(b[2] == 0 && b[0] == 255, "bitmap pixel is blue");
  check(px(out, W, 6, 6)[1] > 200, "arc wedge is green");
  {
    int lit = 0;   // the text box [2,40)x[40,56): some glyph pixels, all inside the box
    for (int y = 40; y < 56; ++y)
      for (int x = 2; x < 42; ++x) if (px(out, W, x, y)[1] > 128) ++lit;
    say("text pixels lit: %d", lit);
    check(lit > 10, "draw_text draws glyphs");
  }

  float adv = be->measure_text(ctx, "Hello", -1, 14.0f);
  say("measure_text(\"Hello\",14) = %.2f", static_cast<double>(adv));
  check(adv > 0.0f && adv < 200.0f, "measure_text plausible (>0, <200)");
  check(be->measure_text(nullptr, "Hello", -1, 14.0f) == adv, "measure_text without a ctx = default font");
  check(be->measure_text(ctx, "Hello world", 5, 14.0f) == adv, "measure_text honours text_len");

  float asc = 0.0f, desc = -1.0f, lh = 0.0f;
  check(be->font_metrics != nullptr, "font_metrics slot filled");
  if (be->font_metrics) {
    be->font_metrics(ctx, 20.0f, &asc, &desc, &lh);
    say("font_metrics(20) = %.2f / %.2f / %.2f", static_cast<double>(asc),
        static_cast<double>(desc), static_cast<double>(lh));
    check(asc > 0.0f && desc >= 0.0f && asc < 40.0f, "font_metrics plausible");
    check(lh == asc + desc, "font_metrics line_height = ascent + descent");
  }
  check(be->push_font_styled != nullptr, "push_font_styled slot filled");
  if (be->push_font_styled) {
    be->push_font_styled(ctx, "", 700, false);
    const float bold = be->measure_text(ctx, "Hello", -1, 14.0f);
    be->pop_font(ctx);
    be->push_font_styled(ctx, "", 400, true);
    const float iadv = be->measure_text(ctx, "Hello", -1, 14.0f);
    be->pop_font(ctx);
    say("bold %.2f, italic %.2f", static_cast<double>(bold), static_cast<double>(iadv));
    check(bold > adv, "a bold face measures wider");
    check(iadv > 0.0f && iadv < 200.0f, "italic measure_text plausible");
    check(be->measure_text(ctx, "Hello", -1, 14.0f) == adv, "pop_font restores the upright font");
  }
  if (bmp) be->destroy_bitmap(ctx, bmp);

  // --- Client fonts (register_font from bytes; the family from its name table).
  // The font is a system font file that is NOT the default family, so it
  // must measure differently: a short list of known files first, then any
  // readable .ttf in /system/fonts. Finding none is a failure, not a skip.
  {
    char family[128] = { 0 };
    uint64_t token = 0;
    std::string path;
    float client = 0.0f;
    auto try_font = [&](const std::string& p) {
      char fam[128] = { 0 };
      uint64_t tok = 0;
      if (!be->register_font_file(p.c_str(), fam, sizeof fam, &tok)) return false;
      be->push_font(ctx, fam, 400);
      const float w = be->measure_text(ctx, "Hello", -1, 14.0f);
      be->pop_font(ctx);
      if (w > 0.0f && w != adv) {
        std::memcpy(family, fam, sizeof family);
        token = tok;
        path = p;
        client = w;
        return true;
      }
      be->unregister_font(tok);
      return false;
    };
    const char* known[] = { "NotoSerif-Regular.ttf", "DroidSerif-Regular.ttf", "CutiveMono.ttf",
                            "DroidSansMono.ttf", "ComingSoon.ttf", "DancingScript-Regular.ttf" };
    bool found = false;
    for (const char* k : known)
      if (!found) found = try_font(std::string("/system/fonts/") + k);
    if (!found) {
      if (DIR* d = opendir("/system/fonts")) {
        while (dirent* ent = readdir(d)) {
          const std::string n = ent->d_name;
          if (n.size() > 4 && n.compare(n.size() - 4, 4, ".ttf") == 0 && try_font("/system/fonts/" + n)) {
            found = true;
            break;
          }
        }
        closedir(d);
      }
    }
    check(found, "a system font other than the default registers (register_font_file)");
    if (found) {
      say("registered '%s' from %s: Hello = %.2f", family, path.c_str(), static_cast<double>(client));
      check(family[0] != '\0' && token != 0, "register_font_file: family + token");

      // The same face registered twice: one family, the newest wins, and
      // dropping either registration leaves the other in force.
      char fam2[128] = { 0 };
      uint64_t token2 = 0;
      check(be->register_font_file(path.c_str(), fam2, sizeof fam2, &token2) && token2 != 0,
            "the same font registers a second time");
      be->push_font(ctx, family, 400);
      check(be->measure_text(ctx, "Hello", -1, 14.0f) == client,
            "a duplicate registration keeps the family (no fallback to the default)");
      be->pop_font(ctx);
      be->unregister_font(token);
      be->push_font(ctx, family, 400);
      check(be->measure_text(ctx, "Hello", -1, 14.0f) == client,
            "unregistering one of two registrations keeps the client font");
      be->pop_font(ctx);
      be->unregister_font(token2);
      be->push_font(ctx, family, 400);
      const float after = be->measure_text(ctx, "Hello", -1, 14.0f);
      be->pop_font(ctx);
      check(after == adv, "unregister_font: the family no longer resolves");
    }
    check(!be->register_font(reinterpret_cast<const uint8_t*>("not a font at all"), 17, family,
                             sizeof family, &token) && token == 0,
          "register_font refuses bytes that are not a font");
  }

  // --- Path-API extensions: fill-rule, Bézier curves, styled strokes. -------
  const float TWO_PI = 6.28318530717958647692f;

  be->begin_frame(ctx, 0xFF000000u);
  be->begin_path(ctx);
  be->set_fill_rule(ctx, NEUI_FILL_RULE_EVENODD);
  be->arc(ctx, 32, 32, 20, 0.0f, TWO_PI);
  be->arc(ctx, 32, 32, 10, 0.0f, TWO_PI);
  be->fill_path(ctx, 0xFF00FF00u);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 32, 32)[1] == 0, "even-odd: ring centre is a hole (not green)");
  check(px(out, W, 32, 17)[1] > 200, "even-odd: ring band is green");

  // Non-zero: the same two circles fill solid.
  be->begin_frame(ctx, 0xFF000000u);
  be->begin_path(ctx);
  be->arc(ctx, 32, 32, 20, 0.0f, TWO_PI);
  be->arc(ctx, 32, 32, 10, 0.0f, TWO_PI);
  be->fill_path(ctx, 0xFF00FF00u);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 32, 32)[1] > 200, "nonzero: the same circles fill the centre");

  // An arc of more than a full turn is one full circle: even-odd still fills.
  be->begin_frame(ctx, 0xFF000000u);
  be->begin_path(ctx);
  be->set_fill_rule(ctx, NEUI_FILL_RULE_EVENODD);
  be->arc(ctx, 32, 32, 12, 0.0f, 3.0f * TWO_PI);
  be->fill_path(ctx, 0xFF00FF00u);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 32, 32)[1] > 200 && px(out, W, 22, 32)[1] > 200 &&
        px(out, W, 42, 32)[1] > 200 && px(out, W, 32, 42)[1] > 200,
        "arc over 360 degrees: one full disc");
  check(px(out, W, 32, 50)[1] == 0, "arc over 360 degrees: nothing outside the radius");

  be->begin_frame(ctx, 0xFF000000u);
  be->begin_path(ctx);
  be->move_to(ctx, 10, 32);
  be->cubic_to(ctx, 10, 8, 54, 8, 54, 32);
  be->quad_to (ctx, 32, 56, 10, 32);
  be->close_path(ctx);
  be->fill_path(ctx, 0xFF00FF00u);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 32, 32)[1] > 200, "cubic+quad: filled shape covers its interior");

  be->begin_frame(ctx, 0xFF000000u);
  be->begin_path(ctx);
  be->move_to(ctx, 4, 40);
  be->line_to(ctx, 60, 40);
  {
    const float dashes[2] = { 6.0f, 12.0f };
    neui_stroke_style_t style;
    std::memset(&style, 0, sizeof(style));
    style.cap = NEUI_LINE_CAP_BUTT; style.join = NEUI_LINE_JOIN_ROUND;
    style.miter_limit = 4.0f; style.dash_array = dashes; style.dash_count = 2;
    be->stroke_path_styled(ctx, 4.0f, 0xFF0000FFu, &style);
  }
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 6, 40)[0] > 200, "dash: pixel on a dash run is blue");
  check(px(out, W, 15, 40)[0] == 0, "dash: pixel in a gap is background");

  // An odd dash list repeats (SVG): [4] is 4 on, 4 off.
  be->begin_frame(ctx, 0xFF000000u);
  be->begin_path(ctx);
  be->move_to(ctx, 0, 20);
  be->line_to(ctx, 64, 20);
  {
    const float dashes[1] = { 4.0f };
    neui_stroke_style_t style;
    std::memset(&style, 0, sizeof(style));
    style.miter_limit = 4.0f; style.dash_array = dashes; style.dash_count = 1;
    be->stroke_path_styled(ctx, 2.0f, 0xFF0000FFu, &style);
  }
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 2, 20)[0] > 200 && px(out, W, 6, 20)[0] == 0 && px(out, W, 10, 20)[0] > 200,
        "dash: an odd list repeats (4 on, 4 off)");

  // --- A stroke width of 0 or less draws nothing (as Cairo; Android would
  // draw a hairline for 0 and keep the previous width for a negative one).
  {
    const neui_gradient_stop_t gs[2] = { { 0.0f, 0xFFFFFFFFu }, { 1.0f, 0xFFFFFFFFu } };
    neui_gradient_t g;
    std::memset(&g, 0, sizeof(g));
    g.kind = NEUI_GRADIENT_LINEAR; g.stops = gs; g.stop_count = 2; g.end_x = 64;
    be->begin_frame(ctx, 0xFF000000u);
    be->begin_path(ctx);
    be->move_to(ctx, 4, 10); be->line_to(ctx, 60, 10);
    be->stroke_path(ctx, 8.0f, 0xFF0000FFu);             // sets a wide stroke first
    be->begin_path(ctx);
    be->move_to(ctx, 4, 30); be->line_to(ctx, 60, 30);
    be->stroke_path(ctx, 0.0f, 0xFFFFFFFFu);
    be->stroke_path(ctx, -3.0f, 0xFFFFFFFFu);
    be->stroke_path_gradient(ctx, 0.0f, &g, nullptr);
    be->draw_rect(ctx, 8, 40, 40, 16, 0.0f, 0xFFFFFFFFu);
    be->draw_rect(ctx, 8, 40, 40, 16, -2.0f, 0xFFFFFFFFu);
    be->end_frame(ctx);
    be->read_pixels_bgra(ctx, out.data());
    check(px(out, W, 32, 10)[0] > 200, "stroke width: a positive width draws");
    int lit = 0;
    for (int y = 20; y < 64; ++y)
      for (int x = 0; x < 64; ++x) if (px(out, W, x, y)[1] > 0) ++lit;
    say("stroke width <= 0: %d pixels lit", lit);
    check(lit == 0, "stroke width: 0 and negative widths draw nothing (paths, gradients, rects)");
  }

  // --- end_frame without begin_frame is refused, and the ctx still works. ----
  {
    neui_render_ctx_t fresh = be->create_offscreen_context(8, 8, 1.0f);
    if (fresh) {
      be->end_frame(fresh);
      be->begin_frame(fresh, 0xFF00FF00u);
      be->end_frame(fresh);
      std::vector<uint8_t> small(8 * 8 * 4, 0);
      check(be->read_pixels_bgra(fresh, small.data()) && small[1] == 255,
            "end_frame without begin_frame does nothing; the next frame draws");
      be->destroy_context(fresh);
    }
  }

  // --- Partial repaint (Stage 6) is for window contexts only: an off-screen
  // context refuses it and keeps drawing full frames. (Window contexts are
  // checked on the device by tests/android/java/org/neui/test/RepaintHarness.)
  check(be->set_frame_damage != nullptr, "set_frame_damage is offered");
  if (be->set_frame_damage) {
    neui_render_ctx_t off = be->create_offscreen_context(8, 8, 1.0f);
    if (off) {
      be->begin_frame(off, 0xFF0000FFu);
      be->end_frame(off);
      const float r[4] = { 0, 0, 2, 2 };
      check(!be->set_frame_damage(off, r, 1), "an off-screen context refuses partial frames");
      be->begin_frame(off, 0xFF00FF00u);   // a full frame: all of it green
      be->end_frame(off);
      std::vector<uint8_t> small(8 * 8 * 4, 0);
      check(be->read_pixels_bgra(off, small.data()) && px(small, 8, 7, 7)[1] == 255 &&
            px(small, 8, 7, 7)[0] == 0, "after the refusal the frame is full");
      be->destroy_context(off);
    }
  }
  // GPU shader programs (Stage 8): AGSL, and never into an off-screen
  // context (a software Canvas) - the host draws the CPU executor's image
  // there. The GPU path itself is tests/shader_gpu_smoke_android.cpp.
  check(be->create_shader_program && be->destroy_shader_program && be->draw_shader_program &&
            be->draw_shader_program_textured && be->shader_program_language &&
            be->shader_program_language() == NEUI_SHADER_LANG_AGSL,
        "GPU shader program slots, language AGSL");
  check(be->create_shader_program(NEUI_SHADER_LANG_HLSL_D2D, "x", 1) == nullptr, "another language is refused");
  {
    const float k[8] = { 0, 0, 4, 4, 1, 0, 1, 0 };
    be->begin_frame(ctx, 0xFF000000u);
    // Any non-null program: the context is refused before the program is looked at.
    int dummy = 0;
    check(!be->draw_shader_program(ctx, &dummy, 0, 0, 4, 4, k, 8), "an off-screen context declines a GPU draw");
    be->end_frame(ctx);
  }

  // --- The path survives other draws (renderer.h: valid until begin_path). --
  be->begin_frame(ctx, 0xFF000000u);
  be->begin_path(ctx);
  be->move_to(ctx, 8, 8);
  be->line_to(ctx, 40, 8);
  be->line_to(ctx, 8, 40);
  be->stroke_path(ctx, 2.0f, 0xFF0000FFu);
  be->fill_rect(ctx, 48, 48, 8, 8, 0xFF00FF00u);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 16, 16)[1] == 0, "path: a later fill_rect does not fill the path");
  check(px(out, W, 52, 52)[1] > 200, "path: the fill_rect itself draws");

  be->begin_frame(ctx, 0xFF000000u);
  be->begin_path(ctx);
  be->move_to(ctx, 8, 8);
  be->line_to(ctx, 40, 8);
  be->line_to(ctx, 8, 40);
  be->stroke_path(ctx, 2.0f, 0xFF0000FFu);
  be->push_clip(ctx, 48, 48, 8, 8);
  be->fill_rect(ctx, 0, 0, 64, 64, 0xFF00FF00u);
  be->pop_clip(ctx);
  be->fill_path(ctx, 0xFFFF0000u);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 16, 16)[2] > 200 && px(out, W, 16, 16)[1] == 0, "path: kept across push_clip, then filled");
  check(px(out, W, 52, 52)[1] > 200, "path: the clip is the rect");
  check(px(out, W, 30, 30)[1] == 0 && px(out, W, 30, 30)[2] == 0, "path: the clip does not take in the path");

  // --- Path points are mapped by the transform current when ADDED. ----------
  // The last point is added under a translation: the shape is the rect
  // (4..28) x (4..60), not a sliver.
  be->begin_frame(ctx, 0xFF000000u);
  be->begin_path(ctx);
  be->move_to(ctx, 4, 4);
  be->line_to(ctx, 28, 4);
  be->push_transform(ctx);
  be->translate(ctx, 32, 32);
  be->line_to(ctx, -4, 28);          // -> (28, 60)
  be->pop_transform(ctx);
  be->line_to(ctx, 4, 60);
  be->close_path(ctx);
  be->fill_path(ctx, 0xFF00FF00u);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 24, 50)[1] > 200, "transform: a point takes the transform current when added");
  check(px(out, W, 40, 30)[1] == 0, "transform: no point is re-mapped at fill time");

  // A path built under identity and filled under a translation stays put.
  be->begin_frame(ctx, 0xFF000000u);
  be->begin_path(ctx);
  be->move_to(ctx, 4, 4); be->line_to(ctx, 12, 4); be->line_to(ctx, 12, 12); be->line_to(ctx, 4, 12);
  be->close_path(ctx);
  be->push_transform(ctx);
  be->translate(ctx, 40, 0);
  be->fill_path(ctx, 0xFF00FF00u);
  be->fill_rect(ctx, 0, 40, 8, 8, 0xFF0000FFu);       // a rect DOES take the transform
  be->pop_transform(ctx);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 8, 8)[1] > 200 && px(out, W, 48, 8)[1] == 0, "transform: a built path is not moved by a later translate");
  check(px(out, W, 44, 44)[0] > 200 && px(out, W, 4, 44)[0] == 0, "transform: fill_rect follows the current transform");

  // The stroke width follows the transform current at stroke time.
  be->begin_frame(ctx, 0xFF000000u);
  be->push_transform(ctx);
  be->scale(ctx, 4, 4);
  be->begin_path(ctx);
  be->move_to(ctx, 2, 8); be->line_to(ctx, 14, 8);    // device y = 32
  be->stroke_path(ctx, 2.0f, 0xFF0000FFu);            // 8 device px wide
  be->pop_transform(ctx);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 32, 29)[0] > 200 && px(out, W, 32, 35)[0] > 200 && px(out, W, 32, 38)[0] == 0,
        "transform: the stroke width scales with the transform");

  // Rotation: a rect rotated 90 degrees about the origin lands left of it.
  be->begin_frame(ctx, 0xFF000000u);
  be->push_transform(ctx);
  be->translate(ctx, 32, 32);
  be->rotate(ctx, 1.5707963f);                        // clockwise on screen
  be->fill_rect(ctx, 4, -2, 20, 4, 0xFF00FF00u);      // along +x -> along +y
  float m[6] = { 0, 0, 0, 0, 0, 0 };
  be->get_device_transform(ctx, m);
  be->pop_transform(ctx);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 32, 44)[1] > 200 && px(out, W, 44, 32)[1] == 0, "rotate: positive angles turn clockwise");
  check(near(static_cast<int>(std::lround(m[0] * 1000)), 0, 2) &&
        near(static_cast<int>(std::lround(m[1] * 1000)), 1000, 2) &&
        near(static_cast<int>(std::lround(m[2] * 1000)), -1000, 2) &&
        m[4] == 32.0f && m[5] == 32.0f, "get_device_transform mirrors translate + rotate");

  // --- Clip stack balance: extra pops never undo the frame's own state. ------
  be->begin_frame(ctx, 0xFF000000u);
  be->push_clip(ctx, 0, 0, 8, 8);
  be->pop_clip(ctx);
  be->pop_clip(ctx);                                 // unbalanced
  be->pop_transform(ctx);                            // unbalanced
  be->fill_rect(ctx, 0, 0, 64, 64, 0xFF00FF00u);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 60, 60)[1] > 200, "clip: unbalanced pops are ignored");
  be->begin_frame(ctx, 0xFF000000u);
  be->push_clip(ctx, 0, 0, 32, 64);
  be->push_clip(ctx, 16, 0, 48, 64);                 // intersection: x in [16, 32)
  be->fill_rect(ctx, 0, 0, 64, 64, 0xFF00FF00u);
  be->pop_clip(ctx);
  be->pop_clip(ctx);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  check(px(out, W, 20, 20)[1] > 200 && px(out, W, 8, 20)[1] == 0 && px(out, W, 40, 20)[1] == 0,
        "clip: nested clips intersect");

  // --- Alpha stack. -----------------------------------------------------------
  be->begin_frame(ctx, 0xFF000000u);
  be->push_alpha(ctx, 0.5f);
  be->fill_rect(ctx, 0, 0, 32, 64, 0xFFFFFFFFu);
  be->push_alpha(ctx, 0.5f);
  be->fill_rect(ctx, 32, 0, 32, 64, 0xFFFFFFFFu);
  be->pop_alpha(ctx);
  be->pop_alpha(ctx);
  be->fill_rect(ctx, 0, 60, 4, 4, 0xFFFFFFFFu);
  be->end_frame(ctx);
  be->read_pixels_bgra(ctx, out.data());
  say("alpha 0.5 -> %d, 0.25 -> %d", px(out, W, 10, 10)[1], px(out, W, 40, 10)[1]);
  check(near(px(out, W, 10, 10)[1], 128, 2), "alpha: one push of 0.5 halves");
  check(near(px(out, W, 40, 10)[1], 64, 2), "alpha: pushes multiply (0.25)");
  check(px(out, W, 2, 62)[1] == 255, "alpha: pops restore opacity");

  // --- Bitmaps: byte-exact round trip, tint, sub-rects, scale. ----------------
  {
    std::vector<uint8_t> half(4 * 4 * 4);
    for (int i = 0; i < 16; ++i) {
      half[i*4+0] = 64; half[i*4+1] = 32; half[i*4+2] = 7; half[i*4+3] = 128;   // premult
    }
    void* hb = be->create_bitmap(ctx, 4, 4, half.data(), 1.0f);
    be->begin_frame(ctx, 0x00000000u);
    if (hb) be->draw_bitmap(ctx, hb, 0, 0, 0, 0, 8, 8, 4, 4, 0xFFFFFFFFu);   // 1:1
    be->end_frame(ctx);
    be->read_pixels_bgra(ctx, out.data());
    const uint8_t* q = px(out, W, 9, 9);
    say("round trip: %d %d %d %d", q[0], q[1], q[2], q[3]);
    check(q[0] == 64 && q[1] == 32 && q[2] == 7 && q[3] == 128,
          "premultiplied BGRA round trip is byte-exact");
    check(px(out, W, 40, 40)[3] == 0, "transparent clear stays transparent");

    std::vector<uint8_t> white(4 * 4 * 4, 255);
    void* wb = be->create_bitmap(ctx, 4, 4, white.data(), 1.0f);
    be->begin_frame(ctx, 0xFF000000u);
    if (wb) be->draw_bitmap(ctx, wb, 0, 0, 0, 0, 0, 0, 16, 16, 0xFFFF0000u);
    if (wb) be->draw_bitmap(ctx, wb, 0, 0, 0, 0, 32, 0, 16, 16, 0x80FFFFFFu);   // half alpha
    be->end_frame(ctx);
    be->read_pixels_bgra(ctx, out.data());
    const uint8_t* t = px(out, W, 8, 8);
    check(t[2] > 240 && t[1] < 16 && t[0] < 16, "tint multiplies the bitmap (white -> red)");
    check(near(px(out, W, 40, 8)[1], 128, 2), "tint alpha fades the bitmap");

    // A 2x bitmap of four coloured quadrants; draw only its top-right
    // quadrant (logical 2..4 x 0..2) into 16x16.
    std::vector<uint8_t> quad(8 * 8 * 4);
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x) {
        uint8_t* p = &quad[(static_cast<size_t>(y) * 8 + x) * 4];
        const bool right = x >= 4, bottom = y >= 4;
        p[0] = (!right && !bottom) ? 255 : 0;       // top-left blue
        p[1] = (right && !bottom) ? 255 : 0;        // top-right green
        p[2] = bottom ? 255 : 0;                    // bottom red
        p[3] = 255;
      }
    void* qb = be->create_bitmap(ctx, 8, 8, quad.data(), 2.0f);
    be->begin_frame(ctx, 0xFF000000u);
    if (qb) be->draw_bitmap(ctx, qb, 2, 0, 2, 2, 0, 0, 16, 16, 0xFFFFFFFFu);
    be->end_frame(ctx);
    be->read_pixels_bgra(ctx, out.data());
    check(px(out, W, 8, 8)[1] > 200 && px(out, W, 8, 8)[0] < 40 && px(out, W, 8, 8)[2] < 40,
          "draw_bitmap: the source rect is in the bitmap's logical units");

    if (hb) be->destroy_bitmap(ctx, hb);
    if (wb) be->destroy_bitmap(ctx, wb);
    if (qb) be->destroy_bitmap(ctx, qb);

    // Destroyed while a frame that drew it is still being recorded: the
    // frame still draws it.
    void* lb = be->create_bitmap(ctx, 4, 4, tile.data(), 1.0f);
    be->begin_frame(ctx, 0xFF000000u);
    if (lb) be->draw_bitmap(ctx, lb, 0, 0, 0, 0, 0, 0, 16, 16, 0xFFFFFFFFu);
    if (lb) be->destroy_bitmap(ctx, lb);
    be->end_frame(ctx);
    be->read_pixels_bgra(ctx, out.data());
    check(px(out, W, 8, 8)[0] == 255, "a bitmap destroyed mid-frame still draws in that frame");
  }

  // --- Gradients, all extend modes. -------------------------------------------
  {
    const neui_gradient_stop_t stops[2] = { { 0.0f, 0xFF000000u }, { 1.0f, 0xFFFFFFFFu } };
    neui_gradient_t g;
    std::memset(&g, 0, sizeof(g));
    g.kind = NEUI_GRADIENT_LINEAR; g.stops = stops; g.stop_count = 2;
    g.start_x = 0; g.start_y = 0; g.end_x = 64; g.end_y = 0;
    be->begin_frame(ctx, 0xFF000000u);
    be->fill_rect_gradient(ctx, 0, 0, 64, 64, &g);
    be->end_frame(ctx);
    be->read_pixels_bgra(ctx, out.data());
    check(px(out, W, 4, 32)[1] < 40 && px(out, W, 60, 32)[1] > 215, "linear gradient runs dark -> light");

    g.end_x = 16;
    g.extend = NEUI_GRADIENT_EXTEND_REPEAT;
    be->begin_frame(ctx, 0xFF000000u);
    be->fill_rect_gradient(ctx, 0, 0, 64, 64, &g);
    be->end_frame(ctx);
    be->read_pixels_bgra(ctx, out.data());
    check(px(out, W, 2, 32)[1] < 50 && px(out, W, 14, 32)[1] > 200 &&
          px(out, W, 18, 32)[1] < 50 && px(out, W, 62, 32)[1] > 200, "linear REPEAT tiles the axis");
    g.extend = NEUI_GRADIENT_EXTEND_MIRROR;
    be->begin_frame(ctx, 0xFF000000u);
    be->fill_rect_gradient(ctx, 0, 0, 64, 64, &g);
    be->end_frame(ctx);
    be->read_pixels_bgra(ctx, out.data());
    check(px(out, W, 2, 32)[1] < 50 && px(out, W, 18, 32)[1] > 200 &&
          px(out, W, 30, 32)[1] < 50 && px(out, W, 34, 32)[1] < 50, "linear MIRROR reflects every other tile");
    g.start_x = 32; g.end_x = 48; g.extend = NEUI_GRADIENT_EXTEND_REPEAT;
    be->begin_frame(ctx, 0xFF000000u);
    be->begin_path(ctx);
    be->move_to(ctx, 0, 0); be->line_to(ctx, 64, 0); be->line_to(ctx, 64, 64);
    be->line_to(ctx, 0, 64); be->close_path(ctx);
    be->fill_path_gradient(ctx, &g);
    be->end_frame(ctx);
    be->read_pixels_bgra(ctx, out.data());
    check(px(out, W, 2, 32)[1] < 50 && px(out, W, 14, 32)[1] > 200 &&
          px(out, W, 62, 32)[1] > 200, "path REPEAT covers the canvas both ways");

    // A gradient stroke and the alpha stack in a gradient.
    be->begin_frame(ctx, 0xFF000000u);
    be->begin_path(ctx);
    be->move_to(ctx, 0, 10); be->line_to(ctx, 64, 10);
    g.start_x = 0; g.end_x = 64; g.extend = NEUI_GRADIENT_EXTEND_CLAMP;
    be->stroke_path_gradient(ctx, 6.0f, &g, nullptr);
    be->push_alpha(ctx, 0.5f);
    be->fill_rect_gradient(ctx, 0, 40, 64, 24, &g);
    be->pop_alpha(ctx);
    be->end_frame(ctx);
    be->read_pixels_bgra(ctx, out.data());
    check(px(out, W, 60, 10)[1] > 200 && px(out, W, 60, 20)[1] == 0, "stroke_path_gradient strokes the path");
    check(near(px(out, W, 63, 50)[1], 126, 6), "gradient stops take the alpha stack");

    g.kind = NEUI_GRADIENT_RADIAL;
    g.start_x = 32; g.start_y = 32; g.end_x = 32; g.end_y = 32; g.radius = 8;
    const int kinds[3] = { NEUI_GRADIENT_EXTEND_CLAMP, NEUI_GRADIENT_EXTEND_REPEAT,
                           NEUI_GRADIENT_EXTEND_MIRROR };
    int at[3] = { 0, 0, 0 };
    for (int i = 0; i < 3; ++i) {
      g.extend = static_cast<neui_gradient_extend_t>(kinds[i]);
      be->begin_frame(ctx, 0xFF000000u);
      be->fill_rect_gradient(ctx, 0, 0, 64, 64, &g);
      be->end_frame(ctx);
      be->read_pixels_bgra(ctx, out.data());
      at[i] = px(out, W, 42, 32)[1];
    }
    say("radial at t=1.25: %d %d %d", at[0], at[1], at[2]);
    check(at[0] > 240 && at[1] > 40 && at[1] < 90 && at[2] > 165 && at[2] < 215,
          "radial CLAMP / REPEAT / MIRROR outside the radius");

    // An off-centre focal point: the inner stop sits at the focal point -
    // from API 31, which has the two-point form. Below it the backend drops
    // the focal point (documented), so the gradient is concentric.
    g.extend = NEUI_GRADIENT_EXTEND_CLAMP;
    g.radius = 24; g.end_x = 24; g.end_y = 32;
    be->begin_frame(ctx, 0xFF000000u);
    be->fill_rect_gradient(ctx, 0, 0, 64, 64, &g);
    be->end_frame(ctx);
    be->read_pixels_bgra(ctx, out.data());
    const int api = android_get_device_api_level();
    say("focal (API %d): at focal %d, at centre %d", api, px(out, W, 24, 32)[1], px(out, W, 32, 32)[1]);
    if (api >= 31)
      check(px(out, W, 24, 32)[1] < px(out, W, 32, 32)[1], "radial: darkest at the focal point");
    else
      check(px(out, W, 32, 32)[1] < px(out, W, 24, 32)[1], "radial below API 31: concentric, darkest at the centre");
  }
  {
    neui_render_ctx_t hi = be->create_offscreen_context(W, H, 2.0f);
    check(hi != nullptr, "create_offscreen_context at scale 2");
    if (hi) {
      be->begin_frame(hi, 0xFF000000u);
      be->fill_rect(hi, 8, 8, 8, 8, 0xFFFF0000u);
      float m[6] = {0, 0, 0, 0, 0, 0};
      be->get_device_transform(hi, m);
      be->end_frame(hi);
      check(m[0] == 2.0f && m[3] == 2.0f && m[4] == 0.0f, "device transform carries the scale");
      be->read_pixels_bgra(hi, out.data());
      check(px(out, W, 24, 24)[2] == 255 && px(out, W, 12, 12)[2] == 0,
            "scale 2: a logical rect covers twice the device pixels");
      be->destroy_context(hi);
    }
  }

  check(!be->read_pixels_bgra(nullptr, out.data()), "read_pixels_bgra refuses a null ctx");
  be->destroy_context(ctx);
}
} // namespace

// The Instrumentation (HwuiSmoke.java) loads this library; the backend's
// Java classes are found here, on the thread that loaded it.
extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*)
{
  JNIEnv* env = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
  if (!neui_hwui_backend::jni_init(env)) return JNI_ERR;
  return JNI_VERSION_1_6;
}

// Runs every check; returns the report, whose last line is SMOKE OK /
// SMOKE FAILED (n).
extern "C" JNIEXPORT jstring JNICALL Java_org_neui_test_HwuiSmoke_nativeRun(JNIEnv* env, jclass)
{
  g_failures = 0;
  g_report.clear();
  run_smoke();
  char tail[64];
  std::snprintf(tail, sizeof tail, g_failures ? "SMOKE FAILED (%d)" : "SMOKE OK", g_failures);
  say("%s", tail);
  return env->NewStringUTF(g_report.c_str());
}
