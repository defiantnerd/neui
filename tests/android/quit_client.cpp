// A test-only client for tests/android/quit_relaunch.sh: an app that closes
// its own window (started with `--esa neui.args quit`) 1.5 s after it showed
// it, so main() returns by itself - the case where the user relaunches the
// app while, or right after, it quits. Without the argument it stays up.
// It logs to logcat (tag neui-quit) what the script checks: that main()
// started, that the frame painted, and that it closed its window.

#include <neui/neui.h>
#include <neui/d/timer.h>

#include <android/log.h>
#include <cstring>

namespace
{
  struct App
  {
    neui_widget_api_t* widgets = nullptr;
    neui_session_t     sess{};
    neui_widget_t      win{}, canvas{};
    uint32_t           timer = 0;
    int                ticks = 0;
    bool               quit = false;
    bool               painted = false;
  };
  App g;

  bool NEUI_ABI on_event(void*, neui_event_t* ev)
  {
    if (ev->type == NEUI_EVENT_WIDGET_PAINT && ev->data.paint.widget.id == g.canvas.id) {
      auto* e = &ev->data.paint;
      e->painter_api->fill_rect(e->p, 0, 0, e->width, e->height, 0xFF104010);
      e->painter_api->draw_text(e->p, 10, 10, 300, 30, "quit client", 20.0f, 0xFFFFFFFF);
      if (!g.painted) {
        g.painted = true;
        __android_log_print(ANDROID_LOG_INFO, "neui-quit", "painted");
      }
      return true;
    }
    if (ev->type == NEUI_EVENT_TIMER && ev->data.timer.timer_id == g.timer) {
      if (g.quit && ++g.ticks * 50 >= 1500) {
        g.quit = false;
        __android_log_print(ANDROID_LOG_INFO, "neui-quit", "closing its window");
        g.widgets->destroy(g.sess, g.win);
      }
      return true;
    }
    return false;
  }

  void* NEUI_ABI get_interface(void*, const char* iface)
  {
    static neui_widget_client_t wc = { NEUI_VERSION, nullptr, on_event };
    return std::strcmp(iface, NEUI_API_WIDGETS) == 0 ? &wc : nullptr;
  }
}

int main(int argc, char** argv)
{
  for (int i = 1; i < argc; ++i)
    if (std::strcmp(argv[i], "quit") == 0) g.quit = true;
  __android_log_print(ANDROID_LOG_INFO, "neui-quit", "main (quit=%d)", g.quit ? 1 : 0);
  neui_init();
  neui_api_t* host = neui_get_api(nullptr);
  if (!host) return 1;
  neui_client_t client = { NEUI_VERSION, get_interface };
  g.sess = host->create_session(&client, &g);
  g.widgets = static_cast<neui_widget_api_t*>(host->get_interface(g.sess, NEUI_API_WIDGETS));
  auto* timers = static_cast<neui_timer_api_t*>(host->get_interface(g.sess, NEUI_API_TIMER));
  if (!g.widgets || !timers) return 1;
  g.win = g.widgets->create(g.sess, neui_widget_t{ UINT32_MAX }, NEUI_W_APPWINDOW, 0, 0, 400, 300, nullptr);
  g.canvas = g.widgets->create(g.sess, g.win, NEUI_W_CUSTOMDRAW, 0, 0, 400, 300, nullptr);
  g.widgets->show(g.sess, g.win);
  g.timer = timers->add_timer(g.sess, 50);
  host->run(g.sess);
  host->destroy(g.sess);
  return 0;
}
