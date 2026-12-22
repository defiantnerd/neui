// A test-only client for the Android input harness (tests/android/java/org/neui/
// test/InputHarness.java, plans/android-host.md Stage 3). One frame with one
// widget of each kind the harness drives - a button, a checkbox, a knob, a
// slider, a text field, a CUSTOMDRAW reading the session's animation clock, a
// scrolling SECTION, a GRID, an IMAGE loaded from the APK's assets and a
// MENUBAR with a Ctrl+S shortcut - at fixed logical positions the harness
// knows.
//
// It logs to logcat (tag neui-ev) every event neui DELIVERED, one line each,
// so the harness asserts on what arrived rather than on what it injected:
//   EV <type> <widget> <x> <y> <buttonmap>        mouse / wheel (wheel: delta horizontal)
//   KEY <type> <widget> <code> <mods>              KEYDOWN / KEYUP / KEYCHAR
//   GESTURE <begin|end> <widget>, VALUE <widget> <v>, SCROLL <widget> <x> <y>
//   CLIENT <x> <y> <w> <h> / INSETS <l> <t> <r> <b> / METRICS <scale>
//   TICK <n> (client timer) / ANIM <n> (every 10th clock-driven paint)
//   QUIT <veto|allow>, MENU <item>, FOCUS <widget> <0|1>, RESIZE <w> <h>
// It vetoes the first APP_QUIT (Back) and allows the second.

#include <neui/neui.h>
#include <neui/d/metrics.h>
#include <neui/d/shader.h>
#include <neui/d/timer.h>
#include <neui/d/tree.h>

#include <android/log.h>
#include <cstdio>
#include <cstring>
#include <unistd.h>

namespace
{
  const char* k_tag = "neui-ev";

  struct App
  {
    neui_api_t*          host     = nullptr;
    neui_widget_api_t*   widgets  = nullptr;
    neui_attr_api_t*     attrs    = nullptr;
    neui_tree_api_t*     tree     = nullptr;
    neui_grid_api_t*     grid     = nullptr;
    neui_metrics_api_t*  metrics  = nullptr;
    neui_shader_api_t*   shader   = nullptr;
    neui_session_t       sess{};
    neui_widget_t        win{}, menubar{}, btn{}, btn2{}, chk{}, knob{}, slider{}, input{},
                         anim{}, sec{}, grid_w{}, img{}, combo{};
    neui_item_t          save_item{};
    uint32_t             timer = 0;
    int                  ticks = 0;
    int                  anim_paints = 0;
    int                  quits = 0;
    // `close_click` / `close_menu` (argv): the client closes its own window
    // from the button's CLICK / the Save item - the frame goes away inside
    // the dispatch that delivered it (tests/android/close_from_handler.sh).
    bool                 close_click = false, close_menu = false;
    char                 last_text[128] = { 0 };   // the text field's, as last logged
  };
  App g;

  const char* name_of(uint32_t id)
  {
    struct { const neui_widget_t* w; const char* n; } t[] = {
      { &g.win, "win" }, { &g.menubar, "menubar" }, { &g.btn, "btn" }, { &g.btn2, "btn2" },
      { &g.chk, "chk" }, { &g.knob, "knob" }, { &g.slider, "slider" }, { &g.input, "input" },
      { &g.anim, "anim" }, { &g.sec, "sec" }, { &g.grid_w, "grid" }, { &g.img, "img" },
      { &g.combo, "combo" },
    };
    for (auto& e : t) if (e.w->id == id && id != 0) return e.n;
    return "other";
  }

  const char* mouse_name(neui_event_type_t t)
  {
    switch (t) {
      case NEUI_EVENT_MOUSE_MOVE:            return "MOVE";
      case NEUI_EVENT_MOUSE_ENTER:           return "ENTER";
      case NEUI_EVENT_MOUSE_LEAVE:           return "LEAVE";
      case NEUI_EVENT_MOUSE_BUTTON_DOWN:     return "DOWN";
      case NEUI_EVENT_MOUSE_BUTTON_UP:       return "UP";
      case NEUI_EVENT_MOUSE_BUTTON_CLICK:    return "CLICK";
      case NEUI_EVENT_MOUSE_BUTTON_DBLCLICK: return "DBLCLICK";
      case NEUI_EVENT_MOUSE_RBUTTON_DOWN:    return "RDOWN";
      case NEUI_EVENT_MOUSE_RBUTTON_UP:      return "RUP";
      default:                               return nullptr;
    }
  }

  void log_insets()
  {
    int x = 0, y = 0, w = 0, h = 0;
    g.widgets->get_client_rect(g.sess, g.win, &x, &y, &w, &h);
    __android_log_print(ANDROID_LOG_INFO, k_tag, "CLIENT %d %d %d %d", x, y, w, h);
    if (g.metrics && g.metrics->safe_area_insets) {
      int l = 0, t = 0, r = 0, b = 0;
      g.metrics->safe_area_insets(g.sess, g.win, &l, &t, &r, &b);
      __android_log_print(ANDROID_LOG_INFO, k_tag, "INSETS %d %d %d %d", l, t, r, b);
    }
  }

  bool NEUI_ABI on_event(void*, neui_event_t* ev)
  {
    const neui_event_type_t t = ev->type;
    if (const char* m = mouse_name(t)) {
      // MOVEs only while a button is held: hover moves are logged as HOVER,
      // so a hover run does not drown the rest.
      const bool hover = t == NEUI_EVENT_MOUSE_MOVE && ev->data.mouse.buttonmap == 0;
      __android_log_print(ANDROID_LOG_INFO, k_tag, "EV %s %s %d %d %u", hover ? "HOVER" : m,
                          name_of(ev->data.mouse.widget.id), ev->data.mouse.x, ev->data.mouse.y,
                          ev->data.mouse.buttonmap);
      if (t == NEUI_EVENT_MOUSE_BUTTON_CLICK && g.close_click && ev->data.mouse.widget.id == g.btn.id) {
        __android_log_print(ANDROID_LOG_INFO, k_tag, "CLOSING from CLICK");
        g.widgets->destroy(g.sess, g.win);
        return true;
      }
      return false;   // the built-in handling runs too
    }
    switch (t) {
      case NEUI_EVENT_MOUSE_WHEEL:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "EV WHEEL %s %d %d %u %d %d %d",
                            name_of(ev->data.wheel.widget.id), ev->data.wheel.x, ev->data.wheel.y,
                            ev->data.wheel.buttonmap, ev->data.wheel.delta,
                            ev->data.wheel.is_horizontal, ev->data.wheel.is_flipped);
        return false;
      case NEUI_EVENT_KEYDOWN:
      case NEUI_EVENT_KEYUP:
      case NEUI_EVENT_KEYCHAR:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "KEY %s %s %u %u",
                            t == NEUI_EVENT_KEYDOWN ? "DOWN" : t == NEUI_EVENT_KEYUP ? "UP" : "CHAR",
                            name_of(ev->data.key.widget.id), ev->data.key.keycode,
                            ev->data.key.modifiers);
        if (t == NEUI_EVENT_KEYUP && ev->data.key.widget.id == g.input.id) {
          // What the text field holds after the key (the KEYDOWN / KEYCHAR
          // were handled by then).
          char text[128] = { 0 };
          g.widgets->get_text(g.sess, g.input, text, sizeof text);
          __android_log_print(ANDROID_LOG_INFO, k_tag, "TEXT [%s]", text);
        }
        return false;
      case NEUI_EVENT_GESTURE_BEGIN:
      case NEUI_EVENT_GESTURE_END:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "GESTURE %s %s %.3f",
                            t == NEUI_EVENT_GESTURE_BEGIN ? "begin" : "end",
                            name_of(ev->data.gesture.widget.id), ev->data.gesture.value);
        return false;
      case NEUI_EVENT_VALUE_CHANGED:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "VALUE %s %.3f",
                            name_of(ev->data.value.widget.id), ev->data.value.value);
        return false;
      case NEUI_EVENT_CHECKBOX_CHANGED:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "CHECK %s %d",
                            name_of(ev->data.checkbox.widget.id), (int)ev->data.checkbox.state);
        return false;
      case NEUI_EVENT_SCROLL_CHANGED:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "SCROLL %s %d %d",
                            name_of(ev->data.scroll.widget.id), ev->data.scroll.scroll_x,
                            ev->data.scroll.scroll_y);
        return false;
      case NEUI_EVENT_GRID_ROW_SELECTED:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "GRIDROW %s %d",
                            name_of(ev->data.grid_row.widget.id), ev->data.grid_row.row);
        return false;
      case NEUI_EVENT_WIDGET_FOCUS:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "FOCUS %s %d",
                            name_of(ev->data.focus.widget.id), ev->data.focus.focused ? 1 : 0);
        return false;
      case NEUI_EVENT_TREE_ITEM_ACTIVATED:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "MENU %s",
                            ev->data.tree.item.id == g.save_item.id ? "save" : "other");
        if (g.close_menu && ev->data.tree.item.id == g.save_item.id) {
          __android_log_print(ANDROID_LOG_INFO, k_tag, "CLOSING from MENU");
          g.widgets->destroy(g.sess, g.win);
        }
        return true;
      case NEUI_EVENT_ITEM_SELECTED:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "ITEM %s %d",
                            name_of(ev->data.item.widget.id), (int)ev->data.item.index);
        return false;
      case NEUI_EVENT_RESIZE:
        if (ev->data.resize.widget.id == g.win.id) {
          __android_log_print(ANDROID_LOG_INFO, k_tag, "RESIZE %d %d", ev->data.resize.width,
                              ev->data.resize.height);
          log_insets();
        }
        return false;
      case NEUI_EVENT_METRICS_CHANGED:
        if (ev->data.metrics.widget.id == g.win.id) {
          __android_log_print(ANDROID_LOG_INFO, k_tag, "METRICS %.3f", ev->data.metrics.ui_scale);
          log_insets();
        }
        return false;
      case NEUI_EVENT_WIDGET_PAINT:
        if (ev->data.paint.widget.id == g.anim.id) {
          auto* p = &ev->data.paint;
          // Reading the clock in a paint keeps this widget repainting at the
          // animation rate (shader.h, animation_time).
          const float tm = g.shader ? g.shader->animation_time(g.sess) : 0.0f;
          const float x = (p->width - 10.0f) * (0.5f + 0.5f * __builtin_sinf(tm * 3.0f));
          p->painter_api->fill_rect(p->p, 0, 0, p->width, p->height, 0xFF203040);
          p->painter_api->fill_rect(p->p, x, 0, 10, p->height, 0xFFF0C040);
          if (++g.anim_paints % 10 == 0)
            __android_log_print(ANDROID_LOG_INFO, k_tag, "ANIM %d", g.anim_paints);
          return true;
        }
        return false;
      case NEUI_EVENT_TIMER:
        if (ev->data.timer.timer_id == g.timer) {
          __android_log_print(ANDROID_LOG_INFO, k_tag, "TICK %d", ++g.ticks);
          // The text field's text when it changed: an input method types a
          // character as a commit (Stage 5), which brings no KEYUP to log at.
          char text[128] = { 0 };
          g.widgets->get_text(g.sess, g.input, text, sizeof text);
          if (std::strcmp(text, g.last_text) != 0) {
            std::snprintf(g.last_text, sizeof g.last_text, "%s", text);
            __android_log_print(ANDROID_LOG_INFO, k_tag, "TEXT [%s]", text);
          }
        }
        return true;
      case NEUI_EVENT_APP_QUIT:
        // The first close request (Back) is vetoed, the second allowed.
        ++g.quits;
        __android_log_print(ANDROID_LOG_INFO, k_tag, "QUIT %s", g.quits == 1 ? "veto" : "allow");
        return g.quits > 1;
      default:
        return false;
    }
  }

  void* NEUI_ABI get_interface(void*, const char* iface)
  {
    static neui_widget_client_t wc = { NEUI_VERSION, nullptr, on_event };
    return std::strcmp(iface, NEUI_API_WIDGETS) == 0 ? &wc : nullptr;
  }

  neui_widget_t make(neui_widget_t parent, const char* type, int x, int y, int w, int h,
                     const char* text)
  {
    neui_widget_t wd = g.widgets->create(g.sess, parent, type, x, y, w, h, nullptr);
    if (text) g.widgets->set_text(g.sess, wd, text);
    return wd;
  }
}

int main(int argc, char** argv)
{
  // `pump`: run a pump_once loop of our own instead of run() (the harness
  // checks that timers and the animation clock tick the same way there).
  bool pump = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "pump") == 0) pump = true;
    if (std::strcmp(argv[i], "close_click") == 0) g.close_click = true;
    if (std::strcmp(argv[i], "close_menu") == 0) g.close_menu = true;
  }
  __android_log_print(ANDROID_LOG_INFO, k_tag, "START %s", pump ? "pump" : "run");
  neui_init();
  g.host = neui_get_api(nullptr);
  if (!g.host) return 1;
  neui_client_t client = { NEUI_VERSION, get_interface };
  g.sess    = g.host->create_session(&client, &g);
  g.widgets = static_cast<neui_widget_api_t*>(g.host->get_interface(g.sess, NEUI_API_WIDGETS));
  g.attrs   = static_cast<neui_attr_api_t*>(g.host->get_interface(g.sess, NEUI_API_ATTRS));
  g.tree    = static_cast<neui_tree_api_t*>(g.host->get_interface(g.sess, NEUI_API_TREE));
  g.grid    = static_cast<neui_grid_api_t*>(g.host->get_interface(g.sess, NEUI_API_GRID));
  g.metrics = static_cast<neui_metrics_api_t*>(g.host->get_interface(g.sess, NEUI_API_METRICS));
  g.shader  = static_cast<neui_shader_api_t*>(g.host->get_interface(g.sess, NEUI_API_SHADER));
  auto* timers = static_cast<neui_timer_api_t*>(g.host->get_interface(g.sess, NEUI_API_TIMER));
  if (!g.widgets || !g.attrs || !g.tree || !g.grid || !timers) return 1;

  // Layout in logical px below the client origin (the harness has the same
  // numbers; InputHarness.java).
  g.win     = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_APPWINDOW, 0, 0, 400, 800,
                                nullptr);
  // Follow the system's dark / light switch (the harness flips night mode).
  g.attrs->set_int(g.sess, g.win, NEUI_ATTR_FOLLOW_SYSTEM_THEME, 1);
  g.menubar = g.widgets->create(g.sess, g.win, NEUI_W_MENUBAR, 0, 0, 0, 0, nullptr);
  neui_item_t file = g.tree->add(g.sess, g.menubar, tree_item_root, "File", nullptr);
  g.save_item = g.tree->add(g.sess, g.menubar, file, "Save", nullptr);
  g.tree->set_shortcut(g.sess, g.menubar, g.save_item, NEUI_KMOD_CTRL, NEUI_KEY_S);

  g.btn    = make(g.win, NEUI_W_BUTTON,    10,  10, 150, 44, "Button");
  g.btn2   = make(g.win, NEUI_W_BUTTON,   170,  10, 100, 44, "Second");
  g.chk    = make(g.win, NEUI_W_CHECKBOX, 280,  10, 110, 44, "Check");
  g.knob   = make(g.win, NEUI_W_KNOB,      10,  70, 100, 100, nullptr);
  g.slider = make(g.win, NEUI_W_SLIDER,   130, 100, 200, 40, nullptr);
  g.input  = make(g.win, NEUI_W_INPUTBOX,  10, 180, 300, 40, nullptr);
  g.anim   = make(g.win, NEUI_W_CUSTOMDRAW, 320, 180, 70, 40, nullptr);
  g.attrs->set_string(g.sess, g.input, NEUI_ATTR_CURSOR, "ibeam");   // the mouse pointer over it
  g.attrs->set_float(g.sess, g.knob, NEUI_PARAM_DEFAULT, 0.5f);
  g.attrs->set_float(g.sess, g.knob, NEUI_PARAM_VALUE, 0.5f);

  // A scrolling SECTION with rows far taller than itself.
  g.sec = make(g.win, NEUI_W_SECTION, 10, 230, 300, 200, nullptr);
  g.attrs->set_string(g.sess, g.sec, NEUI_ATTR_ALIGN_TEXT, "none");
  g.attrs->set_string(g.sess, g.sec, NEUI_ATTR_SCROLL_MODE, "vertical");
  for (int i = 0; i < 30; ++i) {
    char t[32];
    std::snprintf(t, sizeof t, "Row %d", i);
    make(g.sec, NEUI_W_LABEL, 10, 10 + i * 40, 200, 30, t);
  }

  g.grid_w = make(g.win, NEUI_W_GRID, 10, 440, 300, 200, nullptr);
  g.grid->add_column(g.sess, g.grid_w, "#", 60);
  g.grid->add_column(g.sess, g.grid_w, "Name", 200);
  for (int i = 0; i < 200; ++i) {
    char a[16], b[32];
    std::snprintf(a, sizeof a, "%d", i);
    std::snprintf(b, sizeof b, "Item %d", i);
    const char* row[] = { a, b };
    g.grid->add_row(g.sess, g.grid_w, row);
  }

  // From the APK's assets (packed by tests/CMakeLists.txt as myimage.png).
  g.img = make(g.win, NEUI_W_IMAGE, 320, 230, 70, 70, "myimage.png");

  // A combo box: its open list takes a touch stream for itself.
  g.combo = make(g.win, NEUI_W_COMBOBOX, 320, 310, 80, 30, nullptr);
  if (auto* items = static_cast<neui_items_api_t*>(g.host->get_interface(g.sess, NEUI_API_ITEMS))) {
    for (int i = 0; i < 20; ++i) {
      char t[16];
      std::snprintf(t, sizeof t, "Opt %d", i);
      items->add(g.sess, g.combo, t, nullptr);
    }
  }

  // A font from the APK's assets by a relative path (the harness packs
  // tests/android/assets/fonts/NeuiTestFont.ttf, every glyph a 1 em square).
  if (auto* assets = static_cast<neui_asset_api_t*>(g.host->get_interface(g.sess, NEUI_API_ASSETS))) {
    neui_asset_t font = assets->create_font_from_file(g.sess, "fonts/NeuiTestFont.ttf");
    char family[128] = { 0 };
    if (font.id != asset_none.id) assets->get_font_family(g.sess, font, family, sizeof family);
    __android_log_print(ANDROID_LOG_INFO, k_tag, "FONT [%s]", family);
    if (family[0] && g.metrics)
      __android_log_print(ANDROID_LOG_INFO, k_tag, "FONTW %d %d",
                          g.metrics->measure_text(g.sess, "AAAA", family, 20.0f, 0),
                          g.metrics->measure_text(g.sess, "AAAA", nullptr, 20.0f, 0));
  }

  g.widgets->show(g.sess, g.win);
  g.timer = timers->add_timer(g.sess, 50);
  __android_log_print(ANDROID_LOG_INFO, k_tag, "SHOWN");
  if (pump) {
    // A client's own loop paces itself (a plugin host's idle callback would):
    // 4 ms between turns.
    while (g.host->pump_once(g.sess)) usleep(4000);
  } else {
    g.host->run(g.sess);
  }
  __android_log_print(ANDROID_LOG_INFO, k_tag, "RUN RETURNED");
  g.host->destroy(g.sess);
  return 0;
}
