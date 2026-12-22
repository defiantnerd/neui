// A test-only client for the Android blocking-UI harness (tests/android/java/
// org/neui/test/DialogHarness.java and tests/android/dialog_close.sh,
// plans/android-host.md Stage 4). Main frame: buttons that open a modal
// DIALOG, a non-modal one, three message boxes, a popup_menu and a
// popup_tree_menu; a knob (long press: the reset menu); a probe button for
// the owner-input check; a MENUBAR with File > Save (Ctrl+S). The modal
// dialog "d1" has OK (destroys it from its own CLICK), Nested (a modal dialog
// "d2" owned by d1), Kill owner (destroys the main window), a "Keep" checkbox
// (its APP_QUIT is vetoed while checked), a message box, a combo box and a
// MENUBAR with File > Ping (Ctrl+P). d2 has OK and "Kill d1" (destroys its
// own owner). Positions are logical px below each frame's client origin; the
// harness has the same numbers.
//
// It logs to logcat (tag neui-ev) every event neui DELIVERED, one line each:
//   EV <type> <widget> <x> <y> <buttonmap>, KEY ..., VALUE <widget> <v>, GESTURE <begin|end> <widget>
//   OPEN <dlg>, SHOWN <dlg> returned, CLOSING <what>, QUIT <frame> <veto|allow>
//   MSGBOX <result>, POPUP <picked>, TREEPOP <0|1>, ITEM <widget> <index>
//   MENU <item>, FOCUS <widget> <0|1>, RESIZE <frame> <w> <h>, CLIENT <frame> ...
//   DELAYED (the timer that opens d1 fired), QUITBOX asking
// `pump` (argv): the client runs a pump_once loop of its own. `quit_box`: the
// main window's APP_QUIT asks a Yes / No message box first
// (tests/android/dialog_close.sh removes the task then).

#include <neui/neui.h>
#include <neui/d/notify.h>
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
    neui_api_t*         host    = nullptr;
    neui_widget_api_t*  widgets = nullptr;
    neui_attr_api_t*    attrs   = nullptr;
    neui_tree_api_t*    tree    = nullptr;
    neui_items_api_t*   items   = nullptr;
    neui_notify_api_t*  notify  = nullptr;
    neui_timer_api_t*   timers  = nullptr;
    uint32_t            delay_timer = 0;   // "Delayed": opens d1 from a timer
    bool                quit_box = false;  // argv quit_box: APP_QUIT of win asks a message box
    neui_session_t      sess{};
    neui_widget_t win{}, menubar{}, btn_modal{}, btn_modeless{}, btn_msg_ync{}, btn_msg_yn{},
                  btn_msg_ok{}, btn_popup{}, btn_tree{}, knob{}, probe{}, popmenu{};
    neui_widget_t d1{}, d1_ok{}, d1_nested{}, d1_kill{}, d1_keep{}, d1_msg{}, d1_combo{}, d1_menubar{};
    neui_widget_t d2{}, d2_ok{}, d2_kill{};
    neui_widget_t d3{}, d3_close{};
    neui_widget_t btn_big{}, big{}, big_ok{};   // a dialog larger than the display
    neui_widget_t btn_delayed{};                // opens d1 300 ms later, from a timer
    neui_item_t   save_item{}, ping_item{}, pop_a{}, pop_b{}, pop_b1{}, pop_c{};
    bool          keep = false;   // d1's "Keep" checkbox
  };
  App g;

  const char* name_of(uint32_t id)
  {
    struct { const neui_widget_t* w; const char* n; } t[] = {
      { &g.win, "win" }, { &g.menubar, "menubar" }, { &g.btn_modal, "btn_modal" },
      { &g.btn_modeless, "btn_modeless" }, { &g.btn_msg_ync, "btn_msg_ync" },
      { &g.btn_msg_yn, "btn_msg_yn" }, { &g.btn_msg_ok, "btn_msg_ok" }, { &g.btn_popup, "btn_popup" },
      { &g.btn_tree, "btn_tree" }, { &g.knob, "knob" }, { &g.probe, "probe" }, { &g.popmenu, "popmenu" },
      { &g.d1, "d1" }, { &g.d1_ok, "d1_ok" }, { &g.d1_nested, "d1_nested" }, { &g.d1_kill, "d1_kill" },
      { &g.d1_keep, "d1_keep" }, { &g.d1_msg, "d1_msg" }, { &g.d1_combo, "d1_combo" },
      { &g.d1_menubar, "d1_menubar" }, { &g.d2, "d2" }, { &g.d2_ok, "d2_ok" }, { &g.d2_kill, "d2_kill" },
      { &g.d3, "d3" }, { &g.d3_close, "d3_close" }, { &g.btn_big, "btn_big" }, { &g.big, "big" },
      { &g.big_ok, "big_ok" }, { &g.btn_delayed, "btn_delayed" },
    };
    for (auto& e : t) if (e.w->id == id && id != 0) return e.n;
    return "other";
  }

  const char* mouse_name(neui_event_type_t t)
  {
    switch (t) {
      case NEUI_EVENT_MOUSE_BUTTON_DOWN:     return "DOWN";
      case NEUI_EVENT_MOUSE_BUTTON_UP:       return "UP";
      case NEUI_EVENT_MOUSE_BUTTON_CLICK:    return "CLICK";
      case NEUI_EVENT_MOUSE_BUTTON_DBLCLICK: return "DBLCLICK";
      case NEUI_EVENT_MOUSE_RBUTTON_DOWN:    return "RDOWN";
      case NEUI_EVENT_MOUSE_RBUTTON_UP:      return "RUP";
      default:                               return nullptr;
    }
  }

  neui_widget_t make(neui_widget_t parent, const char* type, int x, int y, int w, int h,
                     const char* text)
  {
    neui_widget_t wd = g.widgets->create(g.sess, parent, type, x, y, w, h, nullptr);
    if (text) g.widgets->set_text(g.sess, wd, text);
    return wd;
  }

  void log_client(neui_widget_t frame)
  {
    int x = 0, y = 0, w = 0, h = 0;
    g.widgets->get_client_rect(g.sess, frame, &x, &y, &w, &h);
    __android_log_print(ANDROID_LOG_INFO, k_tag, "CLIENT %s %d %d %d %d", name_of(frame.id), x, y, w, h);
  }

  // Shows a modal / non-modal dialog and logs when its show returns. A dialog
  // closed through its close request (Back) loses only its window: the
  // widgets are destroyed here.
  void show_dialog(neui_widget_t& dlg, const char* name)
  {
    __android_log_print(ANDROID_LOG_INFO, k_tag, "OPEN %s", name);
    g.widgets->show(g.sess, dlg);
    __android_log_print(ANDROID_LOG_INFO, k_tag, "SHOWN %s returned", name);
  }

  void destroy_if(neui_widget_t& w, const char* name)
  {
    if (w.id == 0) return;
    __android_log_print(ANDROID_LOG_INFO, k_tag, "DESTROY %s", name);
    neui_widget_t copy = w;
    w = neui_widget_t{};
    g.widgets->destroy(g.sess, copy);
  }

  void open_d2()
  {
    g.d2    = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_DIALOG, 0, 0, 240, 150, nullptr);
    g.widgets->set_text(g.sess, g.d2, "neui-d2");
    g.widgets->set_owner(g.sess, g.d2, g.d1);
    g.d2_ok   = make(g.d2, NEUI_W_BUTTON, 10, 10, 100, 44, "OK");
    g.d2_kill = make(g.d2, NEUI_W_BUTTON, 120, 10, 110, 44, "Kill d1");
    show_dialog(g.d2, "d2");
    if (g.d2.id) {   // closed by Back: the widgets are still there
      g.d2_ok = g.d2_kill = neui_widget_t{};
      destroy_if(g.d2, "d2");
    }
  }

  void open_d1()
  {
    if (g.d1.id) return;
    g.keep = false;
    g.d1 = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_DIALOG, 0, 0, 320, 300, nullptr);
    g.widgets->set_text(g.sess, g.d1, "neui-d1");
    g.widgets->set_owner(g.sess, g.d1, g.win);
    g.d1_menubar = g.widgets->create(g.sess, g.d1, NEUI_W_MENUBAR, 0, 0, 0, 0, nullptr);
    neui_item_t file = g.tree->add(g.sess, g.d1_menubar, tree_item_root, "File", nullptr);
    g.ping_item = g.tree->add(g.sess, g.d1_menubar, file, "Ping", nullptr);
    g.tree->set_shortcut(g.sess, g.d1_menubar, g.ping_item, NEUI_KMOD_CTRL, NEUI_KEY_P);
    g.d1_ok     = make(g.d1, NEUI_W_BUTTON,   10,  10, 140, 44, "OK");
    g.d1_nested = make(g.d1, NEUI_W_BUTTON,  170,  10, 140, 44, "Nested");
    g.d1_kill   = make(g.d1, NEUI_W_BUTTON,   10,  64, 140, 44, "Kill owner");
    g.d1_keep   = make(g.d1, NEUI_W_CHECKBOX, 170, 64, 140, 44, "Keep");
    g.d1_msg    = make(g.d1, NEUI_W_BUTTON,   10, 118, 140, 44, "Message");
    g.d1_combo  = make(g.d1, NEUI_W_COMBOBOX, 170, 118, 140, 30, nullptr);
    if (g.items)
      for (int i = 0; i < 4; ++i) {   // short: the list opens below the bar
        char t[16];
        std::snprintf(t, sizeof t, "Opt %d", i);
        g.items->add(g.sess, g.d1_combo, t, nullptr);
      }
    show_dialog(g.d1, "d1");
    if (g.d1.id) {   // closed by Back (or the owner went): the widgets are still there
      g.d1_ok = g.d1_nested = g.d1_kill = g.d1_keep = g.d1_msg = g.d1_combo = g.d1_menubar =
          neui_widget_t{};
      destroy_if(g.d1, "d1");
    }
  }

  void open_d3()
  {
    if (g.d3.id) return;
    g.d3 = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_DIALOG, 0, 0, 260, 120, nullptr);
    g.widgets->set_text(g.sess, g.d3, "neui-d3");
    g.widgets->set_owner(g.sess, g.d3, g.win);
    g.attrs->set_int(g.sess, g.d3, NEUI_ATTR_MODAL, 0);
    g.d3_close = make(g.d3, NEUI_W_BUTTON, 10, 10, 140, 44, "Close");
    show_dialog(g.d3, "d3");
  }

  // 600 x 1200 dp: larger than a phone's display either way round, so the
  // window is clamped and the frame gets a RESIZE with the size it has.
  void open_big()
  {
    if (g.big.id) return;
    g.big = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_DIALOG, 0, 0, 600, 1200, nullptr);
    g.widgets->set_text(g.sess, g.big, "neui-big");
    g.widgets->set_owner(g.sess, g.big, g.win);
    g.big_ok = make(g.big, NEUI_W_BUTTON, 10, 10, 140, 44, "OK");
    show_dialog(g.big, "big");
    g.big_ok = neui_widget_t{};
    destroy_if(g.big, "big");
  }

  void message_box(neui_widget_t owner, uint32_t flags)
  {
    if (!g.notify || !g.notify->message_box) return;
    const int r = g.notify->message_box(g.sess, owner, "Save the changes?", "neui-box", flags);
    __android_log_print(ANDROID_LOG_INFO, k_tag, "MSGBOX %d", r);
  }

  bool on_click(uint32_t id)
  {
    if (id == g.btn_modal.id)    { open_d1(); return true; }
    if (id == g.btn_modeless.id) { open_d3(); return true; }
    if (id == g.btn_big.id)      { open_big(); return true; }
    if (id == g.btn_delayed.id && g.timers && !g.delay_timer) {
      g.delay_timer = g.timers->add_timer(g.sess, 300);
      return true;
    }
    if (g.big.id && id == g.big_ok.id) {
      __android_log_print(ANDROID_LOG_INFO, k_tag, "CLOSING big from OK");
      g.big_ok = neui_widget_t{};
      destroy_if(g.big, "big");
      return true;
    }
    if (id == g.btn_msg_ync.id)  { message_box(g.win, NEUI_MB_YESNOCANCEL | NEUI_MB_ICONWARNING); return true; }
    if (id == g.btn_msg_yn.id)   { message_box(g.win, NEUI_MB_YESNO | NEUI_MB_ICONQUESTION); return true; }
    if (id == g.btn_msg_ok.id)   { message_box(g.win, NEUI_MB_OK); return true; }
    if (id == g.btn_popup.id) {
      static const char* const items[] = { "One", "-", "Two", "Three", nullptr };
      const int r = g.widgets->popup_menu(g.sess, g.btn_popup, 20, 40, items);
      __android_log_print(ANDROID_LOG_INFO, k_tag, "POPUP %d", r);
      return true;
    }
    if (id == g.btn_tree.id) {
      const bool ok = g.widgets->popup_tree_menu &&
                      g.widgets->popup_tree_menu(g.sess, g.btn_tree, 20, 40, g.popmenu);
      __android_log_print(ANDROID_LOG_INFO, k_tag, "TREEPOP %d", ok ? 1 : 0);
      return true;
    }
    if (g.d1.id && id == g.d1_ok.id) {
      // Close from its own CLICK: the frame goes inside this dispatch.
      __android_log_print(ANDROID_LOG_INFO, k_tag, "CLOSING d1 from OK");
      g.d1_ok = g.d1_nested = g.d1_kill = g.d1_keep = g.d1_msg = g.d1_combo = g.d1_menubar =
          neui_widget_t{};
      destroy_if(g.d1, "d1");
      return true;
    }
    if (g.d1.id && id == g.d1_nested.id) { open_d2(); return true; }
    if (g.d1.id && id == g.d1_kill.id) {
      __android_log_print(ANDROID_LOG_INFO, k_tag, "CLOSING win from d1");
      destroy_if(g.win, "win");
      return true;
    }
    if (g.d1.id && id == g.d1_msg.id) { message_box(g.d1, NEUI_MB_OKCANCEL); return true; }
    if (g.d2.id && id == g.d2_ok.id) {
      __android_log_print(ANDROID_LOG_INFO, k_tag, "CLOSING d2 from OK");
      g.d2_ok = g.d2_kill = neui_widget_t{};
      destroy_if(g.d2, "d2");
      return true;
    }
    if (g.d2.id && id == g.d2_kill.id) {
      // d2's own owner goes while d2's modal show is running.
      __android_log_print(ANDROID_LOG_INFO, k_tag, "CLOSING d1 from d2");
      g.d1_ok = g.d1_nested = g.d1_kill = g.d1_keep = g.d1_msg = g.d1_combo = g.d1_menubar =
          neui_widget_t{};
      destroy_if(g.d1, "d1");
      return true;
    }
    if (g.d3.id && id == g.d3_close.id) {
      __android_log_print(ANDROID_LOG_INFO, k_tag, "CLOSING d3 from Close");
      g.d3_close = neui_widget_t{};
      destroy_if(g.d3, "d3");
      return true;
    }
    return false;
  }

  bool NEUI_ABI on_event(void*, neui_event_t* ev)
  {
    const neui_event_type_t t = ev->type;
    if (const char* m = mouse_name(t)) {
      const uint32_t id = ev->data.mouse.widget.id;
      __android_log_print(ANDROID_LOG_INFO, k_tag, "EV %s %s %d %d %u", m, name_of(id),
                          ev->data.mouse.x, ev->data.mouse.y, ev->data.mouse.buttonmap);
      if (t == NEUI_EVENT_MOUSE_BUTTON_CLICK) return on_click(id);
      return false;
    }
    switch (t) {
      case NEUI_EVENT_KEYDOWN:
      case NEUI_EVENT_KEYCHAR:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "KEY %s %s %u %u",
                            t == NEUI_EVENT_KEYDOWN ? "DOWN" : "CHAR", name_of(ev->data.key.widget.id),
                            ev->data.key.keycode, ev->data.key.modifiers);
        return false;
      case NEUI_EVENT_GESTURE_BEGIN:
      case NEUI_EVENT_GESTURE_END:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "GESTURE %s %s",
                            t == NEUI_EVENT_GESTURE_BEGIN ? "begin" : "end",
                            name_of(ev->data.gesture.widget.id));
        return false;
      case NEUI_EVENT_VALUE_CHANGED:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "VALUE %s %.3f",
                            name_of(ev->data.value.widget.id), ev->data.value.value);
        return false;
      case NEUI_EVENT_CHECKBOX_CHANGED:
        if (ev->data.checkbox.widget.id == g.d1_keep.id && g.d1_keep.id)
          g.keep = ev->data.checkbox.state != 0;
        __android_log_print(ANDROID_LOG_INFO, k_tag, "CHECK %s %d",
                            name_of(ev->data.checkbox.widget.id), (int)ev->data.checkbox.state);
        return false;
      case NEUI_EVENT_WIDGET_FOCUS:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "FOCUS %s %d",
                            name_of(ev->data.focus.widget.id), ev->data.focus.focused ? 1 : 0);
        return false;
      case NEUI_EVENT_TREE_ITEM_ACTIVATED: {
        const uint32_t it = ev->data.tree.item.id;
        __android_log_print(ANDROID_LOG_INFO, k_tag, "MENU %s",
                            it == g.save_item.id && ev->data.tree.widget.id == g.menubar.id ? "save"
                            : it == g.ping_item.id && ev->data.tree.widget.id == g.d1_menubar.id ? "ping"
                                                                                                : "other");
        return true;
      }
      case NEUI_EVENT_ITEM_SELECTED:
        __android_log_print(ANDROID_LOG_INFO, k_tag, "ITEM %s %d",
                            name_of(ev->data.item.widget.id), (int)ev->data.item.index);
        return false;
      case NEUI_EVENT_RESIZE: {
        const neui_widget_t w = ev->data.resize.widget;
        __android_log_print(ANDROID_LOG_INFO, k_tag, "RESIZE %s %d %d", name_of(w.id),
                            ev->data.resize.width, ev->data.resize.height);
        log_client(w);
        return false;
      }
      case NEUI_EVENT_TIMER:
        if (g.delay_timer && ev->data.timer.timer_id == g.delay_timer) {
          g.timers->remove_timer(g.sess, g.delay_timer);
          g.delay_timer = 0;
          __android_log_print(ANDROID_LOG_INFO, k_tag, "DELAYED");
          open_d1();   // a modal show from a timer, while the user may be pressing
        }
        return true;
      case NEUI_EVENT_APP_QUIT: {
        const uint32_t id = ev->data.mouse.widget.id;
        if (g.quit_box && id == g.win.id) {
          // Asked while the last Activity finishes (task removed): nothing can
          // show or answer it, message_box must return at once.
          __android_log_print(ANDROID_LOG_INFO, k_tag, "QUITBOX asking");
          message_box(g.win, NEUI_MB_YESNO | NEUI_MB_ICONQUESTION);
        }
        // The main window always vetoes (Back on it is checked as a veto);
        // d1 vetoes while "Keep" is checked; every other dialog allows.
        const bool allow = id != g.win.id && !(id == g.d1.id && g.keep);
        __android_log_print(ANDROID_LOG_INFO, k_tag, "QUIT %s %s", name_of(id), allow ? "allow" : "veto");
        return allow;
      }
      default:
        return false;
    }
  }

  void* NEUI_ABI get_interface(void*, const char* iface)
  {
    static neui_widget_client_t wc = { NEUI_VERSION, nullptr, on_event };
    return std::strcmp(iface, NEUI_API_WIDGETS) == 0 ? &wc : nullptr;
  }
}

int main(int argc, char** argv)
{
  bool pump = false;
  for (int i = 1; i < argc; ++i)
    if (std::strcmp(argv[i], "pump") == 0) pump = true;
    else if (std::strcmp(argv[i], "quit_box") == 0) g.quit_box = true;
  __android_log_print(ANDROID_LOG_INFO, k_tag, "START %s", pump ? "pump" : "run");
  neui_init();
  g.host = neui_get_api(nullptr);
  if (!g.host) return 1;
  neui_client_t client = { NEUI_VERSION, get_interface };
  g.sess    = g.host->create_session(&client, &g);
  g.widgets = static_cast<neui_widget_api_t*>(g.host->get_interface(g.sess, NEUI_API_WIDGETS));
  g.attrs   = static_cast<neui_attr_api_t*>(g.host->get_interface(g.sess, NEUI_API_ATTRS));
  g.tree    = static_cast<neui_tree_api_t*>(g.host->get_interface(g.sess, NEUI_API_TREE));
  g.items   = static_cast<neui_items_api_t*>(g.host->get_interface(g.sess, NEUI_API_ITEMS));
  g.notify  = static_cast<neui_notify_api_t*>(g.host->get_interface(g.sess, NEUI_API_NOTIFY));
  g.timers  = static_cast<neui_timer_api_t*>(g.host->get_interface(g.sess, NEUI_API_TIMER));
  if (!g.widgets || !g.attrs || !g.tree) return 1;

  g.win = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_APPWINDOW, 0, 0, 400, 800, nullptr);
  g.menubar = g.widgets->create(g.sess, g.win, NEUI_W_MENUBAR, 0, 0, 0, 0, nullptr);
  neui_item_t file = g.tree->add(g.sess, g.menubar, tree_item_root, "File", nullptr);
  g.save_item = g.tree->add(g.sess, g.menubar, file, "Save", nullptr);
  g.tree->set_shortcut(g.sess, g.menubar, g.save_item, NEUI_KMOD_CTRL, NEUI_KEY_S);

  g.btn_modal    = make(g.win, NEUI_W_BUTTON,  10,  10, 150, 44, "Modal");
  g.btn_modeless = make(g.win, NEUI_W_BUTTON, 170,  10, 150, 44, "Modeless");
  g.btn_msg_ync  = make(g.win, NEUI_W_BUTTON,  10,  64, 110, 44, "Y/N/C");
  g.btn_msg_yn   = make(g.win, NEUI_W_BUTTON, 130,  64, 110, 44, "Y/N");
  g.btn_msg_ok   = make(g.win, NEUI_W_BUTTON, 250,  64, 110, 44, "OK box");
  g.btn_popup    = make(g.win, NEUI_W_BUTTON,  10, 118, 150, 44, "Popup");
  g.btn_tree     = make(g.win, NEUI_W_BUTTON, 170, 118, 150, 44, "Tree popup");
  g.knob         = make(g.win, NEUI_W_KNOB,    10, 180, 100, 100, nullptr);
  g.probe        = make(g.win, NEUI_W_BUTTON, 130, 600, 200, 60, "Probe");
  g.btn_big      = make(g.win, NEUI_W_BUTTON,  10, 300, 150, 44, "Big");
  g.btn_delayed  = make(g.win, NEUI_W_BUTTON, 170, 300, 150, 44, "Delayed");
  g.attrs->set_float(g.sess, g.knob, NEUI_PARAM_DEFAULT, 0.5f);
  g.attrs->set_float(g.sess, g.knob, NEUI_PARAM_VALUE, 0.8f);

  // The popup_tree_menu model: A, B > B1, C.
  g.popmenu = g.widgets->create(g.sess, g.win, NEUI_W_POPUPMENU, 0, 0, 0, 0, nullptr);
  g.pop_a  = g.tree->add(g.sess, g.popmenu, tree_item_root, "Alpha", nullptr);
  g.pop_b  = g.tree->add(g.sess, g.popmenu, tree_item_root, "Beta", nullptr);
  g.pop_b1 = g.tree->add(g.sess, g.popmenu, g.pop_b, "Beta one", nullptr);
  g.pop_c  = g.tree->add(g.sess, g.popmenu, tree_item_root, "Gamma", nullptr);
  __android_log_print(ANDROID_LOG_INFO, k_tag, "ITEMS %u %u %u %u", g.pop_a.id, g.pop_b.id, g.pop_b1.id,
                      g.pop_c.id);

  g.widgets->show(g.sess, g.win);
  __android_log_print(ANDROID_LOG_INFO, k_tag, "SHOWN");
  if (pump) {
    while (g.host->pump_once(g.sess)) usleep(4000);
  } else {
    g.host->run(g.sess);
  }
  __android_log_print(ANDROID_LOG_INFO, k_tag, "RUN RETURNED");
  g.host->destroy(g.sess);
  return 0;
}
