// android_example - NEUI_API_ANDROID, the file dialogs and drag and drop
// (plans/android-host.md, Stage 7).
//
// Layout (top to bottom):
//   [Keep screen on: off]  status line - keyboard inset, orientation, SDK
//   a text field           - tap it to bring up the soft keyboard; the
//                            status line shows the keyboard's inset
//   [Open...] [Save...]    the file dialogs (the system's document picker on
//                          Android); the document's text below
//   two panes              - drag a chip from the left pane into the right
//                            one (an in-app drag); the right pane also takes
//                            text and files dragged in from another app
//
// Builds on every platform: NEUI_API_ANDROID is feature-detected (NULL off
// Android), the file dialogs and the panes work wherever the host has them.

#include "neui/neui.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#ifdef __ANDROID__
#include <android/log.h>
#endif

static void say(const char* fmt, ...)
{
  char buf[1024];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
#ifdef __ANDROID__
  __android_log_write(ANDROID_LOG_INFO, "neui-example", buf);
#else
  fprintf(stderr, "%s\n", buf);
#endif
}

struct App
{
  neui_api_t*           neui      = nullptr;
  neui_widget_api_t*    widgets   = nullptr;
  neui_clipboard_api_t* clip      = nullptr;
  neui_dnd_api_t*       dnd       = nullptr;
  neui_notify_api_t*    notify    = nullptr;
  neui_asset_api_t*     assets    = nullptr;
  neui_android_api_t*   android   = nullptr;   // NULL off Android
  neui_session_t        session   = { 0 };

  uint32_t win = 0, keep = 0, status = 0, field = 0, open = 0, save = 0, doc = 0;
  uint32_t source = 0, target = 0, result = 0;
  bool     keep_on = false;
  neui_asset_t preview = { UINT32_MAX };

  // The source pane's chips, and the press that may become a drag.
  int  pressed_chip = -1;
  int  down_x = 0, down_y = 0;
  bool dragging = false;

  // The target pane.
  bool        over = false;
  std::string dropped = "Drop a chip here\n(or text / a file\nfrom another app)";
};

static const char*    k_chip_text[3]  = { "red chip", "green chip", "blue chip" };
static const uint32_t k_chip_color[3] = { 0xffd04040, 0xff40a040, 0xff4060d0 };
static const int      CHIP_X = 12, CHIP_Y0 = 12, CHIP_W = 120, CHIP_H = 40, CHIP_GAP = 12;

static int chip_at(int x, int y)
{
  for (int i = 0; i < 3; ++i) {
    const int cy = CHIP_Y0 + i * (CHIP_H + CHIP_GAP);
    if (x >= CHIP_X && x < CHIP_X + CHIP_W && y >= cy && y < cy + CHIP_H) return i;
  }
  return -1;
}

static const char* orientation_name(neui_android_orientation_t o)
{
  switch (o) {
    case NEUI_ANDROID_ORIENTATION_PORTRAIT:          return "portrait";
    case NEUI_ANDROID_ORIENTATION_LANDSCAPE:         return "landscape";
    case NEUI_ANDROID_ORIENTATION_REVERSE_PORTRAIT:  return "reverse portrait";
    case NEUI_ANDROID_ORIENTATION_REVERSE_LANDSCAPE: return "reverse landscape";
    default:                                         return "unknown";
  }
}

static void update_status(App* a)
{
  char buf[160];
  if (a->android) {
    snprintf(buf, sizeof buf, "Keyboard %d dp, %s, SDK %d",
             a->android->keyboard_inset(a->session, { a->win }),
             orientation_name(a->android->orientation(a->session, { a->win })),
             a->android->sdk_int(a->session));
  } else {
    snprintf(buf, sizeof buf, "NEUI_API_ANDROID: not on this host");
  }
  a->widgets->set_text(a->session, { a->status }, buf);
  say("STATUS %s", buf);
}

static void set_result(App* a, const std::string& s)
{
  a->widgets->set_text(a->session, { a->result }, s.c_str());
  say("RESULT %s", s.c_str());
}

// ---- Files ---------------------------------------------------------------------

static void NEUI_ABI on_open_path(void* ud, const char* path)
{
  App* a = static_cast<App*>(ud);
  std::string text;
  if (FILE* f = fopen(path, "rb")) {
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0 && text.size() < 64 * 1024;) text.append(buf, n);
    fclose(f);
  }
  a->widgets->set_text(a->session, { a->doc }, text.c_str());
  const char* uri = a->android ? a->android->document_uri(a->session, path) : nullptr;
  set_result(a, "Opened " + std::to_string(text.size()) + " bytes" + (uri ? std::string(" from ") + uri : ""));
}

static void NEUI_ABI on_save_path(void* ud, const char* path)
{
  App* a = static_cast<App*>(ud);
  const int n = a->widgets->get_text(a->session, { a->doc }, nullptr, 0);
  std::string text(n > 0 ? static_cast<size_t>(n) : 0u, '\0');
  if (n > 0) a->widgets->get_text(a->session, { a->doc }, &text[0], n);
  if (!text.empty() && text.back() == '\0') text.pop_back();
  bool ok = false;
  if (FILE* f = fopen(path, "wb")) {
    ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    ok = fclose(f) == 0 && ok;
  }
  // On Android the path stands for the document: closing the file sends it
  // there at the next loop turn; commit_document does it now and says how
  // it went.
  std::string where;
  if (a->android) {
    const int c = a->android->commit_document(a->session, path);
    where = c == 1 ? " -> document written" : c == 0 ? " -> writing the document FAILED" : "";
  }
  set_result(a, std::string(ok ? "Saved " : "Save FAILED ") + std::to_string(text.size()) + " bytes" + where);
}

static void run_file_dialog(App* a, bool save)
{
  if (!a->notify->open_file || !a->notify->save_file) { set_result(a, "No file dialogs here"); return; }
  neui_file_filter_t filters[] = { { "Text", "*.txt;*.md" }, { "All files", "*" } };
  neui_file_dialog_t d = {};
  d.title = save ? "Save the text" : "Open a text";
  d.filters = filters;
  d.filter_count = 2;
  d.initial_name = "notes.txt";
  const int n = save ? a->notify->save_file(a->session, { a->win }, &d, on_save_path, a)
                     : a->notify->open_file(a->session, { a->win }, &d, on_open_path, a);
  say("%s -> %d", save ? "SAVE" : "OPEN", n);
  if (n == 0) set_result(a, "Cancelled");
  if (n < 0) set_result(a, "No file dialog on this host");
}

// ---- Drag and drop -----------------------------------------------------------------

static void start_drag(App* a, int chip)
{
  a->dragging = true;
  a->widgets->invalidate(a->session, { a->source });
  neui_data_item_t item = a->clip->create_item(a->session);
  const char* t = k_chip_text[chip];
  a->clip->item_set_format(a->session, item, NEUI_MIME_TEXT, t, static_cast<int>(strlen(t)));
  neui_drag_preview_t pv = { a->preview, -1, -1 };
  const neui_dnd_action_t r = a->dnd->begin_drag_with_preview(
      a->session, { a->source }, item, NEUI_DND_ACTION_COPY | NEUI_DND_ACTION_MOVE, &pv);
  a->clip->release(a->session, item);
  say("DRAG -> %d", static_cast<int>(r));
  a->dragging = false;
  a->pressed_chip = -1;
  a->widgets->invalidate(a->session, { a->source });
}

static std::string item_text(App* a, neui_data_item_t it, const char* mime)
{
  const int n = a->clip->item_get_format(a->session, it, mime, nullptr, 0);
  if (n <= 0) return std::string();
  std::string s(static_cast<size_t>(n), '\0');
  a->clip->item_get_format(a->session, it, mime, &s[0], n);
  while (!s.empty() && s.back() == '\0') s.pop_back();
  return s;
}

static void paint_source(App* a, neui_event_paint_t* p)
{
  auto* px = p->painter_api;
  px->fill_rect(p->p, 0, 0, p->width, p->height, 0xff283038);
  for (int i = 0; i < 3; ++i) {
    const float y = static_cast<float>(CHIP_Y0 + i * (CHIP_H + CHIP_GAP));
    const uint32_t c = (a->dragging && a->pressed_chip == i) ? 0xff808080 : k_chip_color[i];
    px->fill_rect(p->p, CHIP_X, y, CHIP_W, CHIP_H, c);
    px->draw_text(p->p, CHIP_X + 8, y + 11, CHIP_W - 16, 18, k_chip_text[i], 13.0f, 0xffffffff);
  }
}

static void paint_target(App* a, neui_event_paint_t* p)
{
  auto* px = p->painter_api;
  px->fill_rect(p->p, 0, 0, p->width, p->height, a->over ? 0xff20486a : 0xff203040);
  px->draw_rect(p->p, 0.5f, 0.5f, p->width - 1.0f, p->height - 1.0f, 2.0f, a->over ? 0xff60a0ff : 0xff8090a0);
  // One line per '\n' (draw_text draws one line).
  float y = 8.0f;
  size_t i = 0;
  while (i <= a->dropped.size() && y < p->height - 16) {
    size_t e = a->dropped.find('\n', i);
    if (e == std::string::npos) e = a->dropped.size();
    const std::string line = a->dropped.substr(i, e - i);
    px->draw_text(p->p, 8, y, p->width - 16, 16, line.c_str(), 12.0f, 0xffe0e8f0);
    y += 16.0f;
    i = e + 1;
  }
}

static bool NEUI_ABI on_event(void* token, neui_event_t* e)
{
  App* a = static_cast<App*>(token);
  switch (e->type) {
    case NEUI_EVENT_WIDGET_PAINT:
      if (e->data.paint.widget.id == a->source) { paint_source(a, &e->data.paint); return true; }
      if (e->data.paint.widget.id == a->target) { paint_target(a, &e->data.paint); return true; }
      return false;
    case NEUI_EVENT_APP_QUIT:
      return true;
    case NEUI_EVENT_MOUSE_BUTTON_CLICK:
      if (e->data.mouse.widget.id == a->keep && a->android) {
        a->keep_on = !a->keep_on;
        a->android->set_keep_screen_on(a->session, a->keep_on ? 1 : 0);
        a->widgets->set_text(a->session, { a->keep }, a->keep_on ? "Keep screen on: on" : "Keep screen on: off");
        say("KEEP %d", a->android->keep_screen_on(a->session));
        return true;
      }
      if (e->data.mouse.widget.id == a->open) { run_file_dialog(a, false); return true; }
      if (e->data.mouse.widget.id == a->save) { run_file_dialog(a, true); return true; }
      break;
    case NEUI_EVENT_MOUSE_BUTTON_DOWN:
      if (e->data.mouse.widget.id == a->source) {
        a->pressed_chip = chip_at(e->data.mouse.x, e->data.mouse.y);
        a->down_x = e->data.mouse.x;
        a->down_y = e->data.mouse.y;
        return true;
      }
      break;
    case NEUI_EVENT_MOUSE_MOVE:
      if (e->data.mouse.widget.id == a->source && a->pressed_chip >= 0 && !a->dragging &&
          (e->data.mouse.buttonmap & NEUI_MK_LBUTTON)) {
        const int dx = e->data.mouse.x - a->down_x, dy = e->data.mouse.y - a->down_y;
        if (dx * dx + dy * dy >= 25) start_drag(a, a->pressed_chip);   // 5 px
        return true;
      }
      break;
    case NEUI_EVENT_MOUSE_BUTTON_UP:
      if (e->data.mouse.widget.id == a->source) { a->pressed_chip = -1; return true; }
      break;
    case NEUI_EVENT_DND_ENTER:
    case NEUI_EVENT_DND_MOVE:
      if (e->data.dnd.widget.id == a->target) {
        if (!a->over) { a->over = true; a->widgets->invalidate(a->session, { a->target }); }
        a->dnd->accept(a->session, static_cast<neui_dnd_action_t>(e->data.dnd.suggested_action));
        return true;
      }
      break;
    case NEUI_EVENT_DND_LEAVE:
      if (e->data.dnd.widget.id == a->target) {
        a->over = false;
        a->widgets->invalidate(a->session, { a->target });
        return true;
      }
      break;
    case NEUI_EVENT_DND_DROP:
      if (e->data.dnd.widget.id == a->target) {
        a->over = false;
        std::string uris = item_text(a, e->data.dnd.data, NEUI_MIME_URI_LIST);
        std::string text = item_text(a, e->data.dnd.data, NEUI_MIME_TEXT);
        a->dropped = "Dropped: " + (text.empty() ? std::string() : text) +
                     (uris.empty() ? std::string() : (text.empty() ? "" : "\n") + uris);
        say("DROPPED %s", a->dropped.c_str());
        a->dnd->accept(a->session, static_cast<neui_dnd_action_t>(e->data.dnd.suggested_action));
        a->widgets->invalidate(a->session, { a->target });
        return true;
      }
      break;
    case NEUI_EVENT_ANDROID_ENVIRONMENT_CHANGED:
      if (e->data.android_env.widget.id == a->win) { update_status(a); return true; }
      break;
    case NEUI_EVENT_RESIZE:
      if (e->data.resize.widget.id == a->win) update_status(a);
      break;
    default:
      break;
  }
  return false;
}

static void* NEUI_ABI get_interface(void*, const char* iface)
{
  static neui_widget_client_t wc;
  if (!strcmp(iface, NEUI_API_WIDGETS)) {
    wc.neui_version = NEUI_VERSION;
    wc.ondestroy    = nullptr;
    wc.onevent      = on_event;
    return &wc;
  }
  return nullptr;
}

int main(int, char**)
{
  neui_init();
  neui_api_t* host = neui_get_api(nullptr);
  if (!host) return 1;
  App app;
  app.neui = host;
  neui_client_t client = { NEUI_VERSION, get_interface };
  app.session = host->create_session(&client, &app);
  app.widgets = (neui_widget_api_t*)host->get_interface(app.session, NEUI_API_WIDGETS);
  app.clip    = (neui_clipboard_api_t*)host->get_interface(app.session, NEUI_API_CLIPBOARD);
  app.dnd     = (neui_dnd_api_t*)host->get_interface(app.session, NEUI_API_DND);
  app.notify  = (neui_notify_api_t*)host->get_interface(app.session, NEUI_API_NOTIFY);
  app.assets  = (neui_asset_api_t*)host->get_interface(app.session, NEUI_API_ASSETS);
  app.android = (neui_android_api_t*)host->get_interface(app.session, NEUI_API_ANDROID);
  if (!app.widgets || !app.clip || !app.dnd || !app.notify || !app.assets) return 1;

  // The drag preview: a 48 x 32 stripe pattern.
  {
    const int W = 48, H = 32;
    std::vector<uint8_t> px(static_cast<size_t>(W) * H * 4);
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        uint8_t* p = &px[(static_cast<size_t>(y) * W + x) * 4];
        const bool dark = ((x + y) / 6) % 2 == 0;
        p[0] = dark ? 0x30 : 0x90; p[1] = dark ? 0x60 : 0xc0; p[2] = 0xf0; p[3] = 0xff;   // BGRA
      }
    app.preview = app.assets->create_bitmap(app.session, W, H, px.data(), 1.0f);
  }

  // 380 x 520 holds every row below with a 10 px margin.
  neui_widget_t win = app.widgets->create(app.session, neui_widget_t{ UINT32_MAX }, NEUI_W_APPWINDOW,
                                          100, 100, 380, 520, nullptr);
  app.win = win.id;
  app.widgets->set_text(app.session, win, "neui Android example");
  // Children are placed below the frame's client origin (below the status bar
  // on Android, below a menubar band where there is one).
  const int x = 10, y0 = 10;
  auto mk = [&](const char* type, int wx, int wy, int w, int h, const char* text) {
    neui_widget_t w2 = app.widgets->create(app.session, win, type, wx, wy, w, h, nullptr);
    if (text) app.widgets->set_text(app.session, w2, text);
    return w2.id;
  };
  app.keep   = mk(NEUI_W_BUTTON, x, y0, 170, 36, app.android ? "Keep screen on: off" : "Keep screen on (Android)");
  app.status = mk(NEUI_W_LABEL, x, y0 + 42, 360, 20, "");
  app.field  = mk(NEUI_W_INPUTBOX, x, y0 + 66, 360, 30, "Tap here for the keyboard");
  app.open   = mk(NEUI_W_BUTTON, x, y0 + 104, 110, 36, "Open...");
  app.save   = mk(NEUI_W_BUTTON, x + 120, y0 + 104, 110, 36, "Save...");
  app.doc    = mk(NEUI_W_MULTILINE, x, y0 + 146, 360, 90, "Some text to save.");
  app.result = mk(NEUI_W_LABEL, x, y0 + 242, 360, 20, "");
  app.source = mk(NEUI_W_CUSTOMDRAW, x, y0 + 268, 144, 170, nullptr);
  app.target = mk(NEUI_W_CUSTOMDRAW, x + 154, y0 + 268, 206, 170, nullptr);
  app.dnd->set_drop_target(app.session, { app.target }, true);
  update_status(&app);
  app.widgets->show(app.session, win);
  say("SHOWN");
  host->run(app.session);
  host->destroy(app.session);
  return 0;
}
