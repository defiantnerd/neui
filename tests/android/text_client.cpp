// A test-only client for the Android text-input harness (tests/android/java/
// org/neui/test/TextHarness.java, plans/android-host.md Stage 5): one frame
// with an INPUTBOX "in", a MULTILINE "ml", a read-only INPUTBOX "ro", an
// editable GRID "grid" (cell focus, column 1 editable), a button "btn" (no
// text), a button "dlgbtn" that opens a modal DIALOG with an INPUTBOX "din"
// and an OK button "dok", and an INPUTBOX "low" far down the frame (the soft
// keyboard covers it). Positions are logical px below the client origin; the
// harness has the same numbers.
//
// It logs to logcat (tag neui-ev) what neui delivered and what the text
// widgets hold:
//   TEXT <name> [text]   whenever a text widget's text changed (a 40 ms
//                        watcher, and at every key and focus event - client
//                        timers do not fire while a dialog opened from a
//                        timer is up; it reads widgets->get_text / the grid cell)
//   KEY <DOWN|UP|CHAR> <name> <code> <mods>, FOCUS <name> <0|1>, EV CLICK <name>
//   INSETS <l> <t> <r> <b> (on METRICS_CHANGED), CLIENT <x> <y> <w> <h>
//   DIALOG open / DIALOG shown returned, CLIP <n> [text] <when> has=<has_text>, CLIPSET <ok>,
//   ITEM <has text> <has html> <has custom> [custom bytes], PROG done, WATCH <0|1>
// Commands come as function keys (the harness injects them as hardware keys):
//   F1 read the clipboard now, F2 write "neui-copy" to it, F3 read it 2 s
//   later (from a timer), F4 set_text "prog" on "in", F5 toggle the watcher,
//   F6 write and read back an item with text, HTML and a custom MIME, F7 open
//   the dialog 1.5 s later (from a timer), F8 set_text "" on every field, F9
//   a message box (MSGBOX <result>), F10 a tall modal dialog "tall" whose
//   INPUTBOX "tin" sits low enough for the soft keyboard to cover it (OK
//   "tok" at its top). A '~' typed into "in" opens the dialog from inside its
//   KEYCHAR handler (then lets the character in).

#include <neui/neui.h>
#include <neui/d/clipboard.h>
#include <neui/d/grid.h>
#include <neui/d/metrics.h>
#include <neui/d/notify.h>
#include <neui/d/timer.h>

#include <android/log.h>
#include <cstdio>
#include <cstring>
#include <string>

namespace
{
  const char* k_tag = "neui-ev";

  struct App
  {
    neui_api_t*            host    = nullptr;
    neui_widget_api_t*     widgets = nullptr;
    neui_attr_api_t*       attrs   = nullptr;
    neui_grid_api_t*       grid    = nullptr;
    neui_metrics_api_t*    metrics = nullptr;
    neui_clipboard_api_t*  clip    = nullptr;
    neui_timer_api_t*      timers  = nullptr;
    neui_notify_api_t*     notify  = nullptr;
    neui_session_t         sess{};
    neui_widget_t win{}, in{}, ml{}, ro{}, grid_w{}, btn{}, dlgbtn{}, low{};
    neui_widget_t dlg{}, din{}, dok{};
    neui_widget_t tall{}, tin{}, tok{};
    bool tall_open = false;
    uint32_t watch = 0, clip_timer = 0, dlg_timer = 0;
    std::string last[6];   // in, ml, grid cell (0,1), din, low, tin
    bool dlg_open = false;
  };
  App g;

  const char* name_of(uint32_t id)
  {
    struct { const neui_widget_t* w; const char* n; } t[] = {
      { &g.win, "win" }, { &g.in, "in" }, { &g.ml, "ml" }, { &g.ro, "ro" }, { &g.grid_w, "grid" },
      { &g.btn, "btn" }, { &g.dlgbtn, "dlgbtn" }, { &g.low, "low" }, { &g.dlg, "dlg" },
      { &g.din, "din" }, { &g.dok, "dok" }, { &g.tall, "tall" }, { &g.tin, "tin" }, { &g.tok, "tok" },
    };
    for (auto& e : t) if (e.w->id == id && id != 0) return e.n;
    return "other";
  }

  std::string text_of(neui_widget_t w)
  {
    const int n = g.widgets->get_text(g.sess, w, nullptr, 0);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    g.widgets->get_text(g.sess, w, &s[0], n);
    s.resize(std::strlen(s.c_str()));
    return s;
  }

  std::string cell_text()
  {
    char buf[256] = { 0 };
    g.grid->get_cell_text(g.sess, g.grid_w, 0, 1, buf, sizeof buf);
    return buf;
  }

  // Newlines as "\n" so a line stays one log line.
  std::string esc(const std::string& s)
  {
    std::string o;
    for (char c : s) {
      if (c == '\n') o += "\\n";
      else o.push_back(c);
    }
    return o;
  }

  void watch_texts()
  {
    const std::string now[6] = { text_of(g.in), text_of(g.ml), cell_text(),
                                 g.dlg_open ? text_of(g.din) : std::string(), text_of(g.low),
                                 g.tall_open ? text_of(g.tin) : std::string() };
    const char* names[6] = { "in", "ml", "cell", "din", "low", "tin" };
    for (int k = 0; k < 6; ++k) {
      if (now[k] == g.last[k]) continue;
      g.last[k] = now[k];
      __android_log_print(ANDROID_LOG_INFO, k_tag, "TEXT %s [%s]", names[k], esc(now[k]).c_str());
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

  void read_clip(const char* when)
  {
    char buf[256] = { 0 };
    const bool has = g.clip->has_text(g.sess);
    const int n = g.clip->get_text(g.sess, buf, sizeof buf);
    __android_log_print(ANDROID_LOG_INFO, k_tag, "CLIP %d [%s] %s has=%d", n, buf, when, has ? 1 : 0);
  }

  void item_round_trip()
  {
    neui_data_item_t it = g.clip->create_item(g.sess);
    g.clip->item_set_format(g.sess, it, NEUI_MIME_TEXT, "item-text", 9);
    g.clip->item_set_format(g.sess, it, NEUI_MIME_HTML, "<b>item</b>", 11);
    g.clip->item_set_format(g.sess, it, "application/x-neui-test", "\x01\x02\x03", 3);
    const int ok = g.clip->write(g.sess, it);
    g.clip->release(g.sess, it);
    neui_data_item_t back = g.clip->read(g.sess);
    const bool t = g.clip->item_has_format(g.sess, back, NEUI_MIME_TEXT);
    const bool h = g.clip->item_has_format(g.sess, back, NEUI_MIME_HTML);
    const bool c = g.clip->item_has_format(g.sess, back, "application/x-neui-test");
    unsigned char bytes[8] = { 0 };
    const int nb = c ? g.clip->item_get_format(g.sess, back, "application/x-neui-test", bytes, sizeof bytes) : 0;
    g.clip->release(g.sess, back);
    __android_log_print(ANDROID_LOG_INFO, k_tag, "ITEM write=%d %d %d %d [%d %02x%02x%02x]", ok, t ? 1 : 0,
                        h ? 1 : 0, c ? 1 : 0, nb, bytes[0], bytes[1], bytes[2]);
  }

  void open_dialog()
  {
    g.dlg = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_DIALOG, 0, 0, 300, 120, nullptr);
    g.widgets->set_text(g.sess, g.dlg, "neui-text-dlg");
    g.widgets->set_owner(g.sess, g.dlg, g.win);
    g.din = g.widgets->create(g.sess, g.dlg, NEUI_W_INPUTBOX, 10, 10, 280, 40, nullptr);
    g.dok = g.widgets->create(g.sess, g.dlg, NEUI_W_BUTTON, 10, 60, 100, 40, nullptr);
    g.widgets->set_text(g.sess, g.dok, "OK");
    g.dlg_open = true;
    __android_log_print(ANDROID_LOG_INFO, k_tag, "DIALOG open");
    g.widgets->show(g.sess, g.dlg);   // modal: blocks until OK destroys it
    __android_log_print(ANDROID_LOG_INFO, k_tag, "DIALOG shown returned");
  }

  void open_tall()
  {
    g.tall = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_DIALOG, 0, 0, 320, 700, nullptr);
    g.widgets->set_text(g.sess, g.tall, "neui-text-tall");
    g.widgets->set_owner(g.sess, g.tall, g.win);
    g.tok = g.widgets->create(g.sess, g.tall, NEUI_W_BUTTON, 10, 10, 100, 40, nullptr);
    g.widgets->set_text(g.sess, g.tok, "OK");
    g.tin = g.widgets->create(g.sess, g.tall, NEUI_W_INPUTBOX, 10, 620, 280, 40, nullptr);
    g.tall_open = true;
    __android_log_print(ANDROID_LOG_INFO, k_tag, "TALL open");
    g.widgets->show(g.sess, g.tall);
    __android_log_print(ANDROID_LOG_INFO, k_tag, "TALL shown returned");
  }

  bool NEUI_ABI on_event(void*, neui_event_t* ev)
  {
    const neui_event_type_t t = ev->type;
    switch (t) {
      case NEUI_EVENT_MOUSE_BUTTON_CLICK: {
        const uint32_t w = ev->data.mouse.widget.id;
        __android_log_print(ANDROID_LOG_INFO, k_tag, "EV CLICK %s", name_of(w));
        if (w == g.dlgbtn.id) { open_dialog(); return true; }
        if (w == g.dok.id) {
          // Ids are forgotten once destroyed: a later dialog's widgets may
          // reuse the slots (and the ids).
          g.dlg_open = false;
          g.widgets->destroy(g.sess, g.dlg);
          g.dlg = g.din = g.dok = neui_widget_t{};
          __android_log_print(ANDROID_LOG_INFO, k_tag, "DIALOG closed");
          return true;
        }
        if (w == g.tok.id) {
          g.tall_open = false;
          g.widgets->destroy(g.sess, g.tall);
          g.tall = g.tin = g.tok = neui_widget_t{};
          return true;
        }
        return false;
      }
      case NEUI_EVENT_KEYDOWN:
      case NEUI_EVENT_KEYUP:
      case NEUI_EVENT_KEYCHAR: {
        __android_log_print(ANDROID_LOG_INFO, k_tag, "KEY %s %s %u %u",
                            t == NEUI_EVENT_KEYDOWN ? "DOWN" : t == NEUI_EVENT_KEYUP ? "UP" : "CHAR",
                            name_of(ev->data.key.widget.id), ev->data.key.keycode, ev->data.key.modifiers);
        watch_texts();   // also while a dialog opened from a timer blocks the watcher
        if (t == NEUI_EVENT_KEYCHAR && ev->data.key.keycode == '~' && ev->data.key.widget.id == g.in.id) {
          open_dialog();   // a nested loop inside the KEYCHAR; the '~' goes in afterwards
          return false;
        }
        if (t != NEUI_EVENT_KEYDOWN) return false;
        switch (ev->data.key.keycode) {
          case NEUI_KEY_F1: read_clip("now"); return true;
          case NEUI_KEY_F2:
            __android_log_print(ANDROID_LOG_INFO, k_tag, "CLIPSET %d", g.clip->set_text(g.sess, "neui-copy"));
            return true;
          case NEUI_KEY_F3:
            if (g.clip_timer) g.timers->remove_timer(g.sess, g.clip_timer);
            g.clip_timer = g.timers->add_timer(g.sess, 2000);
            return true;
          case NEUI_KEY_F4:
            g.widgets->set_text(g.sess, g.in, "prog");
            __android_log_print(ANDROID_LOG_INFO, k_tag, "PROG done");
            return true;
          case NEUI_KEY_F5:
            if (g.watch) { g.timers->remove_timer(g.sess, g.watch); g.watch = 0; }
            else g.watch = g.timers->add_timer(g.sess, 40);
            __android_log_print(ANDROID_LOG_INFO, k_tag, "WATCH %d", g.watch ? 1 : 0);
            return true;
          case NEUI_KEY_F6: item_round_trip(); return true;
          case NEUI_KEY_F7:
            if (g.dlg_timer) g.timers->remove_timer(g.sess, g.dlg_timer);
            g.dlg_timer = g.timers->add_timer(g.sess, 1500);
            return true;
          case NEUI_KEY_F9:
            if (g.notify && g.notify->message_box)
              __android_log_print(ANDROID_LOG_INFO, k_tag, "MSGBOX %d",
                                  g.notify->message_box(g.sess, g.win, "Box over the field", "neui-text-box", 0));
            return true;
          case NEUI_KEY_F10:
            open_tall();
            return true;
          case NEUI_KEY_F8:
            g.widgets->set_text(g.sess, g.in, "");
            g.widgets->set_text(g.sess, g.ml, "");
            g.widgets->set_text(g.sess, g.low, "");
            g.grid->set_cell_text(g.sess, g.grid_w, 0, 1, "Item 0");
            __android_log_print(ANDROID_LOG_INFO, k_tag, "CLEARED");
            return true;
          default:
            return false;
        }
      }
      case NEUI_EVENT_WIDGET_FOCUS:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "FOCUS %s %d", name_of(ev->data.focus.widget.id),
                            ev->data.focus.focused ? 1 : 0);
        watch_texts();
        return false;
      case NEUI_EVENT_GRID_CELL_EDIT_BEGIN:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "CELLEDIT begin %d %d", ev->data.grid_cell.row,
                            ev->data.grid_cell.col);
        return false;
      case NEUI_EVENT_GRID_CELL_CHANGED:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "CELLEDIT changed %d %d", ev->data.grid_cell.row,
                            ev->data.grid_cell.col);
        return false;
      case NEUI_EVENT_RESIZE:
        if (ev->data.resize.widget.id == g.win.id) {
          __android_log_print(ANDROID_LOG_INFO, k_tag, "RESIZE %d %d", ev->data.resize.width,
                              ev->data.resize.height);
          log_insets();
        }
        return false;
      case NEUI_EVENT_METRICS_CHANGED:
        if (ev->data.metrics.widget.id == g.win.id) log_insets();
        return false;
      case NEUI_EVENT_TIMER:
        if (ev->data.timer.timer_id == g.watch) { watch_texts(); return true; }
        if (ev->data.timer.timer_id == g.clip_timer) {
          g.timers->remove_timer(g.sess, g.clip_timer);
          g.clip_timer = 0;
          read_clip("later");
          return true;
        }
        if (ev->data.timer.timer_id == g.dlg_timer) {
          g.timers->remove_timer(g.sess, g.dlg_timer);
          g.dlg_timer = 0;
          open_dialog();
          return true;
        }
        return true;
      case NEUI_EVENT_APP_QUIT:
        return true;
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

int main(int, char**)
{
  __android_log_print(ANDROID_LOG_INFO, k_tag, "START");
  neui_init();
  g.host = neui_get_api(nullptr);
  if (!g.host) return 1;
  neui_client_t client = { NEUI_VERSION, get_interface };
  g.sess    = g.host->create_session(&client, &g);
  g.widgets = static_cast<neui_widget_api_t*>(g.host->get_interface(g.sess, NEUI_API_WIDGETS));
  g.attrs   = static_cast<neui_attr_api_t*>(g.host->get_interface(g.sess, NEUI_API_ATTRS));
  g.grid    = static_cast<neui_grid_api_t*>(g.host->get_interface(g.sess, NEUI_API_GRID));
  g.metrics = static_cast<neui_metrics_api_t*>(g.host->get_interface(g.sess, NEUI_API_METRICS));
  g.clip    = static_cast<neui_clipboard_api_t*>(g.host->get_interface(g.sess, NEUI_API_CLIPBOARD));
  g.timers  = static_cast<neui_timer_api_t*>(g.host->get_interface(g.sess, NEUI_API_TIMER));
  g.notify  = static_cast<neui_notify_api_t*>(g.host->get_interface(g.sess, NEUI_API_NOTIFY));
  if (!g.widgets || !g.attrs || !g.grid || !g.clip || !g.timers) return 1;

  g.win    = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_APPWINDOW, 0, 0, 400, 800, nullptr);
  g.in     = make(g.win, NEUI_W_INPUTBOX,  10,  10, 300, 40, nullptr);
  g.ml     = make(g.win, NEUI_W_MULTILINE, 10,  60, 300, 110, nullptr);
  g.btn    = make(g.win, NEUI_W_BUTTON,    10, 180, 140, 40, "Button");
  g.dlgbtn = make(g.win, NEUI_W_BUTTON,   160, 180, 150, 40, "Dialog");
  g.ro     = make(g.win, NEUI_W_INPUTBOX,  10, 230, 300, 40, "read only");
  g.attrs->set_int(g.sess, g.ro, NEUI_ATTR_READONLY, 1);
  g.grid_w = make(g.win, NEUI_W_GRID,      10, 280, 300, 150, nullptr);
  g.attrs->set_int(g.sess, g.grid_w, NEUI_ATTR_GRID_CELL_FOCUS, 1);
  g.grid->add_column(g.sess, g.grid_w, "#", 60);
  g.grid->add_column(g.sess, g.grid_w, "Name", 200);
  g.grid->set_column_editable(g.sess, g.grid_w, 1, true);
  for (int i = 0; i < 5; ++i) {
    char a[16], b[32];
    std::snprintf(a, sizeof a, "%d", i);
    std::snprintf(b, sizeof b, "Item %d", i);
    const char* row[] = { a, b, nullptr };
    g.grid->add_row(g.sess, g.grid_w, row);
  }
  g.low    = make(g.win, NEUI_W_INPUTBOX,  10, 720, 300, 40, nullptr);
  g.last[2] = cell_text();

  g.widgets->show(g.sess, g.win);
  g.watch = g.timers->add_timer(g.sess, 40);
  __android_log_print(ANDROID_LOG_INFO, k_tag, "SHOWN");
  log_insets();
  g.host->run(g.sess);
  __android_log_print(ANDROID_LOG_INFO, k_tag, "RUN RETURNED");
  g.host->destroy(g.sess);
  return 0;
}
