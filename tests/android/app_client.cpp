// A test-only client for the Android Stage 7 harness (tests/android/java/org/
// neui/test/AppHarness.java and tests/android/files_end.sh,
// plans/android-host.md): NEUI_API_ANDROID, the file dialogs and drag and
// drop. Buttons (110 x 40 logical px, three to a row, below the client
// origin): Keep / Land / Any, Bars / Open / OpenTxt, Save / SaveC / Rewrite,
// OpenMulti; a text field; and two panes - a source whose three chips start
// an in-app drag past 5 px, and a drop target. Positions are logical px below
// the frame's client origin; the harness has the same numbers.
//
// The documents the pickers start in are the test document provider's
// (tests/android/java/org/neui/test/peer/PeerDocs.java, another app), through
// the descriptor's initial_dir = its root's document URI.
//
// It logs to logcat (tag neui-ev) one line per event or outcome:
//   CLIENT win x y w h, SHOWN, KEEP <0|1>, ORIENT <requested mask> <orientation>,
//   BARS <0|1>, METRICS SAFE <l t r b>,
//   ENV <changed> kb=<dp> orient=<o> docstate=<newest open> savestate=<newest save>,
//   OPENED <len> <crc32 hex> <uri> <path>, OPEN -> <n>, SAVED <path> <uri> ...,
//   SAVE -> <n>, COMMIT <r>, REWROTE <path> <r>, EV <type> <widget> ...,
//   DND <ENTER|MOVE|LEAVE|DROP> <widget> <x> <y> sugg=<a> fmts=<list>,
//   DROP text=<...> files=<n> file <len> <crc32> <name>..., DRAG -> <action>
// The bytes it writes are pattern(seed, len) below - the harness has the same
// generator.

#include <neui/neui.h>

#include <android/log.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
  const char* k_tag = "neui-ev";
  const char* k_docs_root = "content://org.neui.tests.peer.docs/document/root";

  struct App
  {
    neui_api_t*           host    = nullptr;
    neui_widget_api_t*    widgets = nullptr;
    neui_clipboard_api_t* clip    = nullptr;
    neui_dnd_api_t*       dnd     = nullptr;
    neui_notify_api_t*    notify  = nullptr;
    neui_metrics_api_t*   metrics = nullptr;
    neui_asset_api_t*     assets  = nullptr;
    neui_android_api_t*   android = nullptr;
    neui_timer_api_t*     timers  = nullptr;
    uint32_t              drag_timer = 0;   // mode 4: opens a modal dialog mid-drag
    neui_session_t        sess{};
    neui_widget_t win{}, keep{}, land{}, any{}, bars{}, open{}, open_txt{}, save{}, save_c{},
                  rewrite{}, open_multi{}, field{}, source{}, target{}, mode_btn{}, readrw{}, writeab{},
                  release{}, dlg{}, dlg_ok{}, save_r{};
    std::string pending_release;   // a path SaveR could not release (its write-back failed)
    int  mode = 0;           // what the target's handlers open: see on_mode
    bool enter_dialog_done = false;
    bool keep_on = false, bars_hidden = false;
    std::string last_open;   // the newest path open_file handed out
    std::string last_save;   // the newest path save_file handed out
    int  chip = -1, down_x = 0, down_y = 0;
    bool dragging = false;
    neui_asset_t preview = { UINT32_MAX };
  };
  App g;

  void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
  void logf(const char* fmt, ...)
  {
    char buf[2048];
    va_list a;
    va_start(a, fmt);
    vsnprintf(buf, sizeof buf, fmt, a);
    va_end(a);
    __android_log_write(ANDROID_LOG_INFO, k_tag, buf);
  }

  const char* name_of(uint32_t id)
  {
    struct { const neui_widget_t* w; const char* n; } t[] = {
      { &g.win, "win" }, { &g.keep, "keep" }, { &g.land, "land" }, { &g.any, "any" },
      { &g.bars, "bars" }, { &g.open, "open" }, { &g.open_txt, "open_txt" }, { &g.save, "save" },
      { &g.save_c, "save_c" }, { &g.rewrite, "rewrite" }, { &g.open_multi, "open_multi" },
      { &g.field, "field" }, { &g.source, "source" }, { &g.target, "target" },
      { &g.mode_btn, "mode" }, { &g.readrw, "readrw" }, { &g.writeab, "writeab" },
      { &g.release, "release" }, { &g.dlg, "dlg" }, { &g.dlg_ok, "dlg_ok" }, { &g.save_r, "save_r" },
    };
    for (auto& e : t) if (e.w->id == id && id != 0) return e.n;
    return "other";
  }

  // ---- Bytes --------------------------------------------------------------------

  uint8_t pattern_byte(uint32_t seed, uint32_t i)
  {
    return static_cast<uint8_t>(((i * 131u) + ((i >> 8) * 7u) + seed) ^ (i >> 3));
  }

  std::string pattern(uint32_t seed, uint32_t len)
  {
    std::string s(len, '\0');
    for (uint32_t i = 0; i < len; ++i) s[i] = static_cast<char>(pattern_byte(seed, i));
    return s;
  }

  uint32_t crc32_of(const std::string& s)
  {
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char b : s) {
      c ^= b;
      for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
  }

  bool read_file(const std::string& path, std::string& out)
  {
    out.clear();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.append(buf, n);
    std::fclose(f);
    return true;
  }

  bool write_file(const std::string& path, const std::string& bytes)
  {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    return std::fclose(f) == 0 && ok;
  }

  // ---- NEUI_API_ANDROID ----------------------------------------------------------

  void log_safe(const char* what)
  {
    int l = 0, t = 0, r = 0, b = 0;
    if (g.metrics && g.metrics->safe_area_insets) g.metrics->safe_area_insets(g.sess, g.win, &l, &t, &r, &b);
    logf("%s SAFE %d %d %d %d", what, l, t, r, b);
  }

  void log_env(uint32_t changed)
  {
    const std::string& p = g.last_open;
    const std::string& q = g.last_save;
    logf("ENV %u kb=%d orient=%d docstate=%d savestate=%d", changed, g.android->keyboard_inset(g.sess, g.win),
         static_cast<int>(g.android->orientation(g.sess, g.win)),
         p.empty() ? -9 : static_cast<int>(g.android->document_state(g.sess, p.c_str())),
         q.empty() ? -9 : static_cast<int>(g.android->document_state(g.sess, q.c_str())));
  }

  // ---- Files ----------------------------------------------------------------------

  void NEUI_ABI on_open(void*, const char* path)
  {
    std::string bytes;
    read_file(path, bytes);
    const char* uri = g.android->document_uri(g.sess, path);
    g.last_open = path;
    logf("OPENED %zu %08x %s %s", bytes.size(), crc32_of(bytes), uri ? uri : "(none)", path);
  }

  void run_open(const char* filter, bool multi)
  {
    neui_file_filter_t f[] = { { "Filtered", filter } };
    neui_file_dialog_t d = {};
    d.title = "Open";
    d.filters = f;
    d.filter_count = 1;
    d.initial_dir = k_docs_root;
    d.flags = multi ? NEUI_FD_MULTISELECT : 0u;
    const int n = g.notify->open_file(g.sess, g.win, &d, on_open, nullptr);
    logf("OPEN -> %d", n);
  }

  bool g_commit = false;

  void NEUI_ABI on_save(void*, const char* path)
  {
    g.last_save = path;
    const std::string bytes = pattern(7, 100000);
    const bool ok = write_file(path, bytes);   // fopen / fwrite / fclose: the write-back's trigger
    const char* uri = g.android->document_uri(g.sess, path);
    logf("SAVED %s %s %d %zu %08x", path, uri ? uri : "(none)", ok ? 1 : 0, bytes.size(), crc32_of(bytes));
    if (g_commit) logf("COMMIT %d state=%d", g.android->commit_document(g.sess, path),
                       static_cast<int>(g.android->document_state(g.sess, path)));
  }

  void run_save(bool commit)
  {
    neui_file_filter_t f[] = { { "Binary", "*.bin" } };
    neui_file_dialog_t d = {};
    d.title = "Save";
    d.filters = f;
    d.filter_count = 1;
    d.initial_dir = k_docs_root;
    d.initial_name = commit ? "committed" : "saved";   // completed to .bin
    g_commit = commit;
    const int n = g.notify->save_file(g.sess, g.win, &d, on_save, nullptr);
    logf("SAVE -> %d", n);
  }

  // The newest opened path written again, through a temporary file renamed
  // onto it (the other write-back trigger).
  void rewrite()
  {
    if (g.last_open.empty()) { logf("REWROTE none"); return; }
    const std::string tmp = g.last_open + ".tmp";
    const bool ok = write_file(tmp, pattern(9, 5000)) && std::rename(tmp.c_str(), g.last_open.c_str()) == 0;
    logf("REWROTE %s %d %08x", g.last_open.c_str(), ok ? 1 : 0, crc32_of(pattern(9, 5000)));
  }

  // The newest opened path opened "r+b", read whole and closed - written
  // nothing (the write-back rule must copy nothing).
  void read_rw()
  {
    if (g.last_open.empty()) { logf("READRW none"); return; }
    std::string bytes;
    if (FILE* f = std::fopen(g.last_open.c_str(), "r+b")) {
      char buf[65536];
      for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) bytes.append(buf, n);
      std::fclose(f);
    }
    logf("READRW %zu", bytes.size());
  }

  // A real change to the newest opened path, then commit_document of the
  // newest saved one in the same handler: the commit takes in inotify's news
  // of the first write, which must still be written back at the next turn.
  void write_ab()
  {
    if (g.last_open.empty() || g.last_save.empty()) { logf("WROTEAB none"); return; }
    const bool ok = write_file(g.last_open, pattern(11, 3000));
    const int c = g.android->commit_document(g.sess, g.last_save.c_str());
    logf("WROTEAB %d %d %08x", ok ? 1 : 0, c, crc32_of(pattern(11, 3000)));
  }

  // Release: the path SaveR could not release, else the newest opened one.
  void release_open()
  {
    std::string& p = g.pending_release.empty() ? g.last_open : g.pending_release;
    if (p.empty()) { logf("RELEASE none"); return; }
    const int r = g.android->release_document(g.sess, p.c_str());
    FILE* f = std::fopen(p.c_str(), "rb");
    const bool gone = f == nullptr;
    if (f) std::fclose(f);
    const char* uri = g.android->document_uri(g.sess, p.c_str());
    logf("RELEASE %d gone=%d uri=%s again=%d", r, gone ? 1 : 0, uri ? uri : "null",
         g.android->release_document(g.sess, p.c_str()));
    p.clear();
  }

  // SaveR: a save whose callback writes, fcloses and releases the path at
  // once - before the host can have heard of the close.
  void NEUI_ABI on_save_release(void*, const char* path)
  {
    const std::string bytes = pattern(7, 100000);
    const bool ok = write_file(path, bytes);
    const char* u = g.android->document_uri(g.sess, path);
    const std::string uri = u ? u : "(none)";
    const int r = g.android->release_document(g.sess, path);
    FILE* f = std::fopen(path, "rb");
    const bool exists = f != nullptr;
    if (f) std::fclose(f);
    const char* after = g.android->document_uri(g.sess, path);
    if (r == 0) g.pending_release = path;
    logf("RELEASED %d written=%d exists=%d linked=%d %s", r, ok ? 1 : 0, exists ? 1 : 0, after ? 1 : 0, uri.c_str());
  }

  void run_save_release()
  {
    neui_file_filter_t f[] = { { "Binary", "*.bin" } };
    neui_file_dialog_t d = {};
    d.filters = f;
    d.filter_count = 1;
    d.initial_dir = k_docs_root;
    d.initial_name = "released";
    logf("SAVER -> %d", g.notify->save_file(g.sess, g.win, &d, on_save_release, nullptr));
  }

  // A modal DIALOG opened from a DnD handler (modes 1 and 2).
  void modal_dialog(const char* where)
  {
    g.dlg = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_DIALOG, 0, 0, 240, 150, nullptr);
    g.widgets->set_text(g.sess, g.dlg, "neui-dd");
    g.widgets->set_owner(g.sess, g.dlg, g.win);
    g.dlg_ok = g.widgets->create(g.sess, g.dlg, NEUI_W_BUTTON, 10, 10, 100, 44, nullptr);
    g.widgets->set_text(g.sess, g.dlg_ok, "OK");
    logf("DLG open %s", where);
    g.widgets->show(g.sess, g.dlg);
    logf("DLG returned");
    if (g.dlg.id) {   // closed by Back: the widgets are still there
      g.widgets->destroy(g.sess, g.dlg);
      g.dlg = g.dlg_ok = neui_widget_t{};
    }
  }

  // ---- Drag and drop ----------------------------------------------------------------

  const char* k_chips[3] = { "chip one", "chip two", "chip three" };

  int chip_at(int x, int y)
  {
    for (int i = 0; i < 3; ++i)
      if (x >= 10 && x < 160 && y >= 10 + i * 45 && y < 10 + i * 45 + 35) return i;
    return -1;
  }

  void start_drag(int chip)
  {
    g.dragging = true;
    neui_data_item_t item = g.clip->create_item(g.sess);
    g.clip->item_set_format(g.sess, item, NEUI_MIME_TEXT, k_chips[chip], static_cast<int>(std::strlen(k_chips[chip])));
    g.clip->item_set_format(g.sess, item, "application/x-neui-chip", "chip", 4);
    neui_drag_preview_t pv = { g.preview, -1, -1 };
    if (g.mode == 4 && g.timers) g.drag_timer = g.timers->add_timer(g.sess, 400);   // a modal from a timer, mid-drag
    logf("DRAG start %d", chip);
    const neui_dnd_action_t r = g.dnd->begin_drag_with_preview(
        g.sess, g.source, item, NEUI_DND_ACTION_COPY | NEUI_DND_ACTION_MOVE, &pv);
    g.clip->release(g.sess, item);
    logf("DRAG -> %d", static_cast<int>(r));
    g.dragging = false;
    g.chip = -1;
  }

  std::string fmts_of(const neui_event_dnd_t& d)
  {
    std::string s;
    for (uint32_t i = 0; i < d.formats_count; ++i) {
      if (i) s += ',';
      s += d.formats[i] ? d.formats[i] : "";
    }
    return s;
  }

  std::string item_bytes(neui_data_item_t it, const char* mime)
  {
    const int n = g.clip->item_get_format(g.sess, it, mime, nullptr, 0);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n), '\0');
    g.clip->item_get_format(g.sess, it, mime, &s[0], n);
    return s;
  }

  std::string uri_decode(const std::string& s)
  {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
      if (s[i] == '%' && i + 2 < s.size()) {
        out += static_cast<char>(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16));
        i += 2;
      } else {
        out += s[i];
      }
    }
    return out;
  }

  void log_drop(const neui_event_dnd_t& d)
  {
    std::string text = item_bytes(d.data, NEUI_MIME_TEXT);
    while (!text.empty() && text.back() == '\0') text.pop_back();
    const std::string list = item_bytes(d.data, NEUI_MIME_URI_LIST);
    std::vector<std::string> files;
    size_t i = 0;
    while (i < list.size()) {
      size_t e = list.find_first_of("\r\n", i);
      if (e == std::string::npos) e = list.size();
      if (e > i) files.push_back(list.substr(i, e - i));
      i = e + 1;
    }
    std::string line = "DROP text=" + text + " files=" + std::to_string(files.size());
    for (const std::string& u : files) {
      const std::string path = uri_decode(u.compare(0, 7, "file://") == 0 ? u.substr(7) : u);
      std::string bytes;
      read_file(path, bytes);
      char b[64];
      std::snprintf(b, sizeof b, " file %zu %08x ", bytes.size(), crc32_of(bytes));
      line += b + path.substr(path.rfind('/') + 1);
    }
    const std::string own = item_bytes(d.data, "application/octet-stream");
    if (!own.empty()) {
      char b[64];
      std::snprintf(b, sizeof b, " octet %zu %08x", own.size(), crc32_of(own));
      line += b;
    }
    logf("%s", line.c_str());
  }

  // ---- Events -----------------------------------------------------------------------

  const char* mouse_name(neui_event_type_t t)
  {
    switch (t) {
      case NEUI_EVENT_MOUSE_BUTTON_DOWN:  return "DOWN";
      case NEUI_EVENT_MOUSE_BUTTON_UP:    return "UP";
      case NEUI_EVENT_MOUSE_BUTTON_CLICK: return "CLICK";
      case NEUI_EVENT_MOUSE_RBUTTON_DOWN: return "RDOWN";
      case NEUI_EVENT_MOUSE_RBUTTON_UP:   return "RUP";
      default:                            return nullptr;
    }
  }

  bool NEUI_ABI on_event(void*, neui_event_t* e)
  {
    if (const char* m = mouse_name(e->type)) {
      const auto& mo = e->data.mouse;
      logf("EV %s %s %d %d %u", m, name_of(mo.widget.id), mo.x, mo.y, mo.buttonmap);
    }
    switch (e->type) {
      case NEUI_EVENT_WIDGET_PAINT: {
        const auto& p = e->data.paint;
        if (p.widget.id == g.source.id) {
          p.painter_api->fill_rect(p.p, 0, 0, p.width, p.height, 0xff283038);
          for (int i = 0; i < 3; ++i) {
            const float y = static_cast<float>(10 + i * 45);
            p.painter_api->fill_rect(p.p, 10, y, 150, 35, g.dragging && g.chip == i ? 0xff808080 : 0xff4060d0);
            p.painter_api->draw_text(p.p, 18, y + 9, 140, 18, k_chips[i], 13.0f, 0xffffffff);
          }
          return true;
        }
        if (p.widget.id == g.target.id) {
          p.painter_api->fill_rect(p.p, 0, 0, p.width, p.height, 0xff203040);
          p.painter_api->draw_text(p.p, 8, 8, p.width - 16, 18, "target", 13.0f, 0xffffffff);
          return true;
        }
        return false;
      }
      case NEUI_EVENT_APP_QUIT:
        return true;
      case NEUI_EVENT_MOUSE_BUTTON_CLICK: {
        const uint32_t id = e->data.mouse.widget.id;
        if (id == g.keep.id) {
          g.keep_on = !g.keep_on;
          g.android->set_keep_screen_on(g.sess, g.keep_on ? 1 : 0);
          logf("KEEP %d", g.android->keep_screen_on(g.sess));
          return true;
        }
        if (id == g.land.id || id == g.any.id) {
          const uint32_t m = id == g.land.id ? NEUI_ANDROID_ORIENTATION_LANDSCAPE : NEUI_ANDROID_ORIENTATION_ALL;
          g.android->set_supported_orientations(g.sess, g.win, m);
          logf("ORIENT %u %d", g.android->supported_orientations(g.sess, g.win),
               static_cast<int>(g.android->orientation(g.sess, g.win)));
          return true;
        }
        if (id == g.bars.id) {
          g.bars_hidden = !g.bars_hidden;
          g.android->set_system_bars_hidden(g.sess, g.win, g.bars_hidden ? 1 : 0);
          logf("BARS %d", g.android->system_bars_hidden(g.sess, g.win));
          return true;
        }
        if (id == g.open.id)       { run_open("*", false); return true; }
        if (id == g.open_txt.id)   { run_open("*.txt", false); return true; }
        if (id == g.open_multi.id) { run_open("*", true); return true; }
        if (id == g.save.id)       { run_save(false); return true; }
        if (id == g.save_c.id)     { run_save(true); return true; }
        if (id == g.rewrite.id)    { rewrite(); return true; }
        if (id == g.readrw.id)     { read_rw(); return true; }
        if (id == g.writeab.id)    { write_ab(); return true; }
        if (id == g.release.id)    { release_open(); return true; }
        if (id == g.save_r.id)     { run_save_release(); return true; }
        if (id == g.mode_btn.id) {
          g.mode = (g.mode + 1) % 5;
          g.enter_dialog_done = false;
          logf("MODE %d", g.mode);
          return true;
        }
        if (g.dlg.id && id == g.dlg_ok.id) {
          g.widgets->destroy(g.sess, g.dlg);
          g.dlg = g.dlg_ok = neui_widget_t{};
          return true;
        }
        return false;
      }
      case NEUI_EVENT_MOUSE_BUTTON_DOWN:
        if (e->data.mouse.widget.id == g.source.id) {
          g.chip = chip_at(e->data.mouse.x, e->data.mouse.y);
          g.down_x = e->data.mouse.x;
          g.down_y = e->data.mouse.y;
          return true;
        }
        return false;
      case NEUI_EVENT_MOUSE_MOVE:
        if (e->data.mouse.widget.id == g.source.id && g.chip >= 0 && !g.dragging &&
            (e->data.mouse.buttonmap & NEUI_MK_LBUTTON)) {
          const int dx = e->data.mouse.x - g.down_x, dy = e->data.mouse.y - g.down_y;
          if (dx * dx + dy * dy >= 25) start_drag(g.chip);
          return true;
        }
        return false;
      case NEUI_EVENT_DND_ENTER:
      case NEUI_EVENT_DND_MOVE:
      case NEUI_EVENT_DND_LEAVE:
      case NEUI_EVENT_DND_DROP: {
        const auto& d = e->data.dnd;
        const char* k = e->type == NEUI_EVENT_DND_ENTER ? "ENTER" : e->type == NEUI_EVENT_DND_MOVE ? "MOVE"
                      : e->type == NEUI_EVENT_DND_LEAVE ? "LEAVE" : "DROP";
        logf("DND %s %s %d %d sugg=%u bm=%u fmts=%s", k, name_of(d.widget.id), d.x, d.y, d.suggested_action,
             d.buttonmap, fmts_of(d).c_str());
        if (d.widget.id != g.target.id) return false;
        // Modes (the Mode button): 1 a modal dialog from the DROP handler, 2
        // one from the first ENTER (once), 3 popup_menu from the DROP handler,
        // 4 a modal dialog from a timer 400 ms into the drag (start_drag).
        if (e->type == NEUI_EVENT_DND_ENTER && g.mode == 2 && !g.enter_dialog_done) {
          g.enter_dialog_done = true;
          modal_dialog("enter");
        }
        if (e->type == NEUI_EVENT_DND_DROP) {
          log_drop(d);
          if (g.mode == 1) modal_dialog("drop");
          if (g.mode == 3) {
            static const char* const items[] = { "One", "Two", nullptr };
            logf("POPUP %d", g.widgets->popup_menu(g.sess, g.target, 20, 40, items));
          }
        }
        if (e->type != NEUI_EVENT_DND_LEAVE)
          g.dnd->accept(g.sess, static_cast<neui_dnd_action_t>(d.suggested_action));
        return true;
      }
      case NEUI_EVENT_TIMER:
        if (g.drag_timer != 0 && e->data.timer.timer_id == g.drag_timer) {
          g.timers->remove_timer(g.sess, g.drag_timer);
          g.drag_timer = 0;
          modal_dialog("timer");
          return true;
        }
        return false;
      case NEUI_EVENT_ANDROID_ENVIRONMENT_CHANGED:
        if (e->data.android_env.widget.id == g.win.id) { log_env(e->data.android_env.changed); return true; }
        return false;
      case NEUI_EVENT_RESIZE:
        if (e->data.resize.widget.id == g.win.id) {
          int x = 0, y = 0, w = 0, h = 0;
          g.widgets->get_client_rect(g.sess, g.win, &x, &y, &w, &h);
          logf("CLIENT win %d %d %d %d", x, y, w, h);
        }
        return false;
      case NEUI_EVENT_METRICS_CHANGED:
        if (e->data.metrics.widget.id == g.win.id) log_safe("METRICS");
        return false;
      default:
        return false;
    }
  }

  void* NEUI_ABI get_iface(void*, const char* iface)
  {
    static neui_widget_client_t wc = { NEUI_VERSION, nullptr, on_event };
    return std::strcmp(iface, NEUI_API_WIDGETS) == 0 ? &wc : nullptr;
  }

  // Children are placed below the frame's client origin (the status bar and
  // any menubar band are above it), as on every host.
  neui_widget_t make(const char* type, int x, int y, int w, int h, const char* text)
  {
    neui_widget_t wd = g.widgets->create(g.sess, g.win, type, x, y, w, h, nullptr);
    if (text) g.widgets->set_text(g.sess, wd, text);
    return wd;
  }
}

int main(int, char**)
{
  neui_init();
  g.host = neui_get_api(nullptr);
  neui_client_t client = { NEUI_VERSION, get_iface };
  g.sess    = g.host->create_session(&client, nullptr);
  g.widgets = static_cast<neui_widget_api_t*>(g.host->get_interface(g.sess, NEUI_API_WIDGETS));
  g.clip    = static_cast<neui_clipboard_api_t*>(g.host->get_interface(g.sess, NEUI_API_CLIPBOARD));
  g.dnd     = static_cast<neui_dnd_api_t*>(g.host->get_interface(g.sess, NEUI_API_DND));
  g.notify  = static_cast<neui_notify_api_t*>(g.host->get_interface(g.sess, NEUI_API_NOTIFY));
  g.metrics = static_cast<neui_metrics_api_t*>(g.host->get_interface(g.sess, NEUI_API_METRICS));
  g.assets  = static_cast<neui_asset_api_t*>(g.host->get_interface(g.sess, NEUI_API_ASSETS));
  g.android = static_cast<neui_android_api_t*>(g.host->get_interface(g.sess, NEUI_API_ANDROID));
  g.timers  = static_cast<neui_timer_api_t*>(g.host->get_interface(g.sess, NEUI_API_TIMER));
  if (!g.android || !g.notify->open_file) {
    logf("NO ANDROID API");
    return 1;
  }
  {
    std::vector<uint8_t> px(40 * 24 * 4, 0xff);
    g.preview = g.assets->create_bitmap(g.sess, 40, 24, px.data(), 1.0f);
  }
  g.win = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_APPWINDOW, 0, 0, 380, 640, nullptr);
  g.widgets->set_text(g.sess, g.win, "neui-app");
  const char* labels[10] = { "Keep", "Land", "Any", "Bars", "Open", "OpenTxt", "Save", "SaveC", "Rewrite", "OpenMulti" };
  neui_widget_t* slots[10] = { &g.keep, &g.land, &g.any, &g.bars, &g.open, &g.open_txt, &g.save, &g.save_c,
                               &g.rewrite, &g.open_multi };
  for (int i = 0; i < 10; ++i)
    *slots[i] = make(NEUI_W_BUTTON, 10 + (i % 3) * 120, 10 + (i / 3) * 50, 110, 40, labels[i]);
  g.field  = make(NEUI_W_INPUTBOX, 130, 160, 230, 40, "field");
  g.mode_btn = make(NEUI_W_BUTTON, 10, 210, 110, 40, "Mode");
  g.readrw   = make(NEUI_W_BUTTON, 130, 210, 110, 40, "ReadRW");
  g.writeab  = make(NEUI_W_BUTTON, 250, 210, 110, 40, "WriteAB");
  g.release  = make(NEUI_W_BUTTON, 10, 260, 110, 40, "Release");
  g.save_r   = make(NEUI_W_BUTTON, 130, 260, 110, 40, "SaveR");
  g.source = make(NEUI_W_CUSTOMDRAW, 10, 420, 170, 150, nullptr);
  g.target = make(NEUI_W_CUSTOMDRAW, 190, 420, 170, 150, nullptr);
  g.dnd->set_drop_target(g.sess, g.target, true);
  // A frame-scoped setter before show(): the frame has no window of its own
  // yet (an APPWINDOW gets one at show()), but what it sets belongs to the
  // Activity's window, so it applies at once (the harness asks the Activity).
  g.android->set_supported_orientations(g.sess, g.win, NEUI_ANDROID_ORIENTATION_ALL_PORTRAIT);
  logf("EARLY %u", g.android->supported_orientations(g.sess, g.win));
  g.widgets->show(g.sess, g.win);
  int x = 0, y = 0, w = 0, h = 0;
  g.widgets->get_client_rect(g.sess, g.win, &x, &y, &w, &h);
  logf("CLIENT win %d %d %d %d", x, y, w, h);
  logf("SDK %d", g.android->sdk_int(g.sess));
  logf("SHOWN");
  g.host->run(g.sess);
  logf("RUN RETURNED");
  g.host->destroy(g.sess);
  return 0;
}
