// A test-only client for the Android partial-repaint harness
// (tests/android/java/org/neui/test/RepaintHarness.java, plans/android-host.md
// Stage 6). Its frame holds widgets whose look depends only on a value the
// harness sets, so a partial frame (one widget changed) can be compared pixel
// for pixel with a full repaint of the same state:
//
//   - 12 CUSTOMDRAW cells c0..c11 in a 3 x 4 grid; c0 touches the frame's
//     top-left corner, c2 / c5 / c8 / c11 its right edge. Each paints, from its
//     value: a solid fill to every edge, an antialiased stroked arc, a linear
//     gradient, text, a rotated rect, a half-transparent rect (alpha stack), a
//     bitmap drawn scaled and tinted, and a CPU shader (NEUI_API_SHADER draw).
//   - `glass`: a half-transparent CUSTOMDRAW over c4 and c5 (created after
//     them, so it paints on top of them).
//   - `edge`: a cell along the frame's bottom edge (placed at RESIZE).
//   - a LABEL and a KNOB, set from commands.
//   - a non-modal DIALOG with one cell (`dcell`), opened by a command.
//
// Commands come from a file the harness writes (argv[1]: its path), read on a
// 20 ms timer, one line "<seq> <op> <args...>":
//   set <i> <v>           cell i (0..11, 12 = edge) gets value v
//   multi <i> <v> <j> <w> ...   several cells in one frame
//   glass <v>             the glass overlay's tint
//   label <text>          the label's text
//   knob <v>              the knob's value, v / 100
//   dlg                   open the dialog
//   dset <v>              the dialog's cell
//   full                  a full repaint of the frame (and of the dialog)
// and logs (tag neui-ev) "APPLIED <seq>" once applied, "SHOWN", "RESIZE w h".

#include <neui/neui.h>
#include <neui/d/shader.h>
#include <neui/d/timer.h>

#include <android/log.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
  const char* k_tag = "neui-ev";

  struct App
  {
    neui_api_t*         host    = nullptr;
    neui_widget_api_t*  widgets = nullptr;
    neui_attr_api_t*    attrs   = nullptr;
    neui_asset_api_t*   assets  = nullptr;
    neui_shader_api_t*  shader  = nullptr;
    neui_timer_api_t*   timers  = nullptr;
    neui_session_t      sess{};
    neui_widget_t       win{}, glass{}, edge{}, label{}, knob{}, dlg{}, dcell{};
    neui_widget_t       cells[12]{};
    int                 value[13] = {};   // cells 0..11, 12 = edge
    int                 glass_v = 0, dvalue = 0;
    neui_asset_t        bitmap{}, nsl{};
    std::string         cmd_path;
    long                last_seq = 0;
    uint32_t            timer = 0;
    int                 win_w = 0, win_h = 0;
  };
  App g;

  constexpr int CELL = 120, GAP = 14, X0 = 0, Y0 = 0;

  uint32_t hue(int v, uint32_t alpha = 0xFF)
  {
    const uint32_t r = static_cast<uint32_t>((v * 53 + 40) % 256);
    const uint32_t gg = static_cast<uint32_t>((v * 97 + 90) % 256);
    const uint32_t b = static_cast<uint32_t>((v * 31 + 170) % 256);
    return (alpha << 24) | (r << 16) | (gg << 8) | b;
  }

  void paint_cell(neui_event_paint_t* p, int v)
  {
    auto* pa = p->painter_api;
    auto* pp = p->p;
    const float w = p->width, h = p->height;
    pa->fill_rect(pp, 0, 0, w, h, hue(v));
    // Antialiased stroked arc.
    pa->begin_path(pp);
    pa->arc(pp, w * 0.5f, h * 0.5f, w * 0.33f, -2.3f, -2.3f + 0.4f + (v % 10) * 0.45f);
    pa->stroke_path(pp, 7.0f, hue(v + 3));
    // Linear gradient.
    neui_gradient_stop_t stops[2] = { { 0.0f, hue(v + 1) }, { 1.0f, 0x00FFFFFFu } };
    neui_gradient_t gr{};
    gr.kind = NEUI_GRADIENT_LINEAR;
    gr.stops = stops;
    gr.stop_count = 2;
    gr.start_x = 0; gr.start_y = 0; gr.end_x = w; gr.end_y = 0;
    pa->fill_rect_gradient(pp, 4, h - 22, w - 8, 18, &gr);
    // Text.
    char t[32];
    std::snprintf(t, sizeof t, "v=%d", v);
    pa->draw_text(pp, 6, 4, w - 12, 20, t, 14.0f + (v % 3), 0xFF101010u);
    // Rotated rect.
    pa->push_transform(pp);
    pa->translate(pp, w * 0.75f, h * 0.3f);
    pa->rotate(pp, 0.2f + v * 0.37f);
    pa->fill_rect(pp, -12, -6, 24, 12, hue(v + 5));
    pa->pop_transform(pp);
    // Alpha stack.
    pa->push_alpha(pp, 0.5f);
    pa->fill_rect(pp, w * 0.15f, h * 0.55f, w * 0.3f, h * 0.2f, hue(v + 7));
    pa->pop_alpha(pp);
    // A bitmap, scaled and tinted.
    if (g.bitmap.id) pa->draw_asset(pp, g.bitmap, w * 0.55f, h * 0.55f, 28.0f + (v % 4) * 3.0f, 20.0f);
    // A CPU shader.
    if (g.shader && g.nsl.id) {
      neui_shader_draw_t d{};
      d.shader = g.nsl;
      d.x = 6; d.y = h * 0.35f; d.width = 34; d.height = 26;
      d.resolution = 1.0f;
      neui_shader_uniform_t u = { "k", { static_cast<float>(v % 7) / 7.0f, 0, 0, 0 } };
      d.uniforms = &u;
      d.uniform_count = 1;
      g.shader->draw(pp, &d);
    }
  }

  void layout_edge()
  {
    int x = 0, y = 0, w = 0, h = 0;
    g.widgets->get_client_rect(g.sess, g.win, &x, &y, &w, &h);
    if (w <= 0 || h <= 0) return;
    // Along the bottom edge, its right end past the frame's right edge.
    g.widgets->set_pos(g.sess, g.edge, 150, h - 60, w - 150 + 30, 60);
  }

  int cell_index(uint32_t id)
  {
    for (int i = 0; i < 12; ++i) if (g.cells[i].id == id) return i;
    if (g.edge.id == id) return 12;
    return -1;
  }

  bool NEUI_ABI on_event(void*, neui_event_t* ev)
  {
    switch (ev->type) {
      case NEUI_EVENT_WIDGET_PAINT: {
        auto* p = &ev->data.paint;
        const int i = cell_index(p->widget.id);
        if (i >= 0) { paint_cell(p, g.value[i]); return true; }
        if (p->widget.id == g.dcell.id) { paint_cell(p, g.dvalue); return true; }
        if (p->widget.id == g.glass.id) {
          p->painter_api->fill_rect(p->p, 0, 0, p->width, p->height, hue(g.glass_v, 0x80));
          p->painter_api->draw_rect(p->p, 1, 1, p->width - 2, p->height - 2, 2.0f, 0xC0000000u);
          return true;
        }
        return false;
      }
      case NEUI_EVENT_RESIZE:
        if (ev->data.resize.widget.id == g.win.id) {
          g.win_w = ev->data.resize.width;
          g.win_h = ev->data.resize.height;
          layout_edge();
          __android_log_print(ANDROID_LOG_INFO, k_tag, "RESIZE %d %d", g.win_w, g.win_h);
        }
        return false;
      case NEUI_EVENT_TIMER: {
        if (ev->data.timer.timer_id != g.timer || g.cmd_path.empty()) return false;
        FILE* f = std::fopen(g.cmd_path.c_str(), "r");
        if (!f) return true;
        char line[512] = {};
        const bool got = std::fgets(line, sizeof line, f) != nullptr;
        std::fclose(f);
        if (!got) return true;
        long seq = std::strtol(line, nullptr, 10);
        if (seq <= g.last_seq) return true;
        g.last_seq = seq;
        char op[32] = {};
        int off = 0;
        if (std::sscanf(line, "%*ld %31s %n", op, &off) < 1) return true;
        const char* rest = line + off;
        if (!std::strcmp(op, "set") || !std::strcmp(op, "multi")) {
          const char* q = rest;
          int i = 0, v = 0, n = 0;
          while (std::sscanf(q, "%d %d%n", &i, &v, &n) == 2) {
            q += n;
            if (i >= 0 && i <= 12) {
              g.value[i] = v;
              g.widgets->invalidate(g.sess, i == 12 ? g.edge : g.cells[i]);
            }
          }
        } else if (!std::strcmp(op, "glass")) {
          g.glass_v = std::atoi(rest);
          g.widgets->invalidate(g.sess, g.glass);
        } else if (!std::strcmp(op, "label")) {
          std::string t(rest);
          while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back();
          g.widgets->set_text(g.sess, g.label, t.c_str());
        } else if (!std::strcmp(op, "knob")) {
          g.attrs->set_float(g.sess, g.knob, NEUI_PARAM_VALUE, static_cast<float>(std::atoi(rest)) / 100.0f);
        } else if (!std::strcmp(op, "dlg")) {
          if (!g.dlg.id) {
            g.dlg = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_DIALOG, 0, 0, 300, 220, nullptr);
            g.widgets->set_text(g.sess, g.dlg, "neui-repaint-dlg");
            g.widgets->set_owner(g.sess, g.dlg, g.win);
            g.attrs->set_int(g.sess, g.dlg, NEUI_ATTR_MODAL, 0);
            g.dcell = g.widgets->create(g.sess, g.dlg, NEUI_W_CUSTOMDRAW, 20, 20, 160, 140, nullptr);
            g.widgets->show(g.sess, g.dlg);
          }
        } else if (!std::strcmp(op, "dset")) {
          g.dvalue = std::atoi(rest);
          if (g.dcell.id) g.widgets->invalidate(g.sess, g.dcell);
        } else if (!std::strcmp(op, "full")) {
          g.widgets->invalidate(g.sess, g.win);
          if (g.dlg.id) g.widgets->invalidate(g.sess, g.dlg);
        }
        __android_log_print(ANDROID_LOG_INFO, k_tag, "APPLIED %ld %s", seq, op);
        return true;
      }
      default:
        return false;
    }
  }

  void* NEUI_ABI get_interface(void*, const char* iface)
  {
    static neui_widget_client_t wc = { NEUI_VERSION, nullptr, on_event };
    if (!std::strcmp(iface, NEUI_API_WIDGETS)) return &wc;
    return nullptr;
  }

  neui_widget_t make(neui_widget_t parent, const char* type, int x, int y, int w, int h)
  {
    return g.widgets->create(g.sess, parent, type, x, y, w, h, nullptr);
  }

  const char k_nsl[] =
    "uniform float k;\n"
    "vec4 main(vec2 p) {\n"
    "  vec2 uv = p / neui_size;\n"
    "  float d = length(uv - vec2(0.5, 0.5));\n"
    "  return vec4(uv.x, k, 1.0 - uv.y, 1.0) * smoothstep(0.55, 0.35, d);\n"
    "}\n";
}

int main(int argc, char** argv)
{
  if (argc > 1) g.cmd_path = argv[1];
  __android_log_print(ANDROID_LOG_INFO, k_tag, "START %s", g.cmd_path.c_str());
  neui_init();
  g.host = neui_get_api(nullptr);
  if (!g.host) return 1;
  neui_client_t client = { NEUI_VERSION, get_interface };
  g.sess    = g.host->create_session(&client, &g);
  g.widgets = static_cast<neui_widget_api_t*>(g.host->get_interface(g.sess, NEUI_API_WIDGETS));
  g.attrs   = static_cast<neui_attr_api_t*>(g.host->get_interface(g.sess, NEUI_API_ATTRS));
  g.assets  = static_cast<neui_asset_api_t*>(g.host->get_interface(g.sess, NEUI_API_ASSETS));
  g.shader  = static_cast<neui_shader_api_t*>(g.host->get_interface(g.sess, NEUI_API_SHADER));
  g.timers  = static_cast<neui_timer_api_t*>(g.host->get_interface(g.sess, NEUI_API_TIMER));
  if (!g.widgets || !g.attrs || !g.assets || !g.timers) return 1;

  // A 16 x 12 bitmap: a checker with a soft alpha edge (premultiplied BGRA).
  std::vector<uint8_t> px(16 * 12 * 4);
  for (int y = 0; y < 12; ++y)
    for (int x = 0; x < 16; ++x) {
      uint8_t* o = &px[static_cast<size_t>((y * 16 + x) * 4)];
      const uint8_t a = static_cast<uint8_t>(x == 0 || x == 15 ? 128 : 255);
      const bool on = ((x / 4) + (y / 4)) % 2 == 0;
      const uint8_t c = on ? 230 : 40;
      o[0] = static_cast<uint8_t>(c * a / 255); o[1] = static_cast<uint8_t>((255 - c) * a / 255);
      o[2] = static_cast<uint8_t>(c * a / 255); o[3] = a;
    }
  g.bitmap = g.assets->create_bitmap(g.sess, 16, 12, px.data(), 1.0f);
  if (g.shader) {
    char err[256] = {};
    g.nsl = g.shader->create(g.sess, k_nsl, static_cast<uint32_t>(sizeof k_nsl - 1), "cell", err, sizeof err);
    if (!g.nsl.id) __android_log_print(ANDROID_LOG_ERROR, k_tag, "shader: %s", err);
  }

  g.win = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_APPWINDOW, 0, 0, 400, 800, nullptr);
  for (int i = 0; i < 12; ++i) {
    const int col = i % 3, row = i / 3;
    // Columns at 0, 134, 268 (+ 120 = 388; the last one is widened to the
    // frame's right edge and past it).
    const int w = col == 2 ? 200 : CELL;
    g.cells[i] = make(g.win, NEUI_W_CUSTOMDRAW, X0 + col * (CELL + GAP), Y0 + row * (CELL + GAP), w, CELL);
    g.value[i] = i;
  }
  // Over c4 and c5 (row 1), half-transparent.
  g.glass = make(g.win, NEUI_W_CUSTOMDRAW, 90, 160, 130, 70);
  g.label = make(g.win, NEUI_W_LABEL, 10, 545, 250, 24);
  g.widgets->set_text(g.sess, g.label, "label 0");
  g.knob = make(g.win, NEUI_W_KNOB, 280, 540, 90, 90);
  g.attrs->set_float(g.sess, g.knob, NEUI_PARAM_VALUE, 0.3f);
  g.edge = make(g.win, NEUI_W_CUSTOMDRAW, 150, 700, 280, 60);
  g.value[12] = 12;
  layout_edge();
  g.widgets->show(g.sess, g.win);
  g.timer = g.timers->add_timer(g.sess, 20);
  __android_log_print(ANDROID_LOG_INFO, k_tag, "SHOWN");
  g.host->run(g.sess);
  __android_log_print(ANDROID_LOG_INFO, k_tag, "main() returning");
  g.host->destroy(g.sess);
  return 0;
}
