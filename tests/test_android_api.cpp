// Tier-1 coverage for hosts/shared/android/android_api.h: NEUI_API_ANDROID's
// vtable over a registry of platform seams (here fakes), and the other Stage 7
// decisions of the Android platform layer that need no JNI - orientation
// mapping, the file dialog's MIME types and cache names, the documents behind
// file-dialog paths, and what a drop or an in-app drag makes of Android's
// input. Only the emulator or a device runs the picker and the drags; the
// rules are pinned here, on every platform.

#include "neui_test.h"

#include "android/android_api.h"

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace neui_detail;

namespace
{
  // ---- Fake seams ---------------------------------------------------------------

  struct Fake
  {
    std::vector<uint32_t> live_sessions;
    std::vector<uint32_t> frames;   // widget ids that are frames
    std::vector<int> keep_on;       // every apply, in order (0 / 1)
    std::vector<int> orientation;
    std::vector<int> bars;
    int rotation = -1, w = 0, h = 0;
    int kb = 0;
    std::vector<std::string> copies;   // "path>uri"
    bool copy_ok = true;
  };
  Fake* g_fake = nullptr;

  bool f_session(uint32_t id)
  {
    for (uint32_t s : g_fake->live_sessions) if (s == id) return true;
    return false;
  }
  bool f_frame(neui_session_t s, neui_widget_t w)
  {
    if (!f_session(s.session) || (w.id >> 16) != s.session) return false;   // as the platform's seam
    for (uint32_t f : g_fake->frames) if (f == w.id) return true;
    return false;
  }
  void f_keep(bool on) { g_fake->keep_on.push_back(on ? 1 : 0); }
  void f_orient(int o) { g_fake->orientation.push_back(o); }
  void f_bars(bool h)  { g_fake->bars.push_back(h ? 1 : 0); }
  bool f_display(int* r, int* w, int* h)
  {
    if (g_fake->rotation < 0) return false;
    *r = g_fake->rotation; *w = g_fake->w; *h = g_fake->h;
    return true;
  }
  bool f_kb(neui_session_t s, neui_widget_t w, int* dp)
  {
    if (!f_frame(s, w)) return false;
    *dp = g_fake->kb;
    return true;
  }
  int f_sdk() { return 36; }
  bool f_copy(const std::string& p, const std::string& u)
  {
    g_fake->copies.push_back(p + ">" + u);
    return g_fake->copy_ok;
  }

  // A clean registry and state, with one fake seam set: sessions 1 and 2 live,
  // frames 0x10001 (session 1) and 0x20001 (session 2).
  struct Env
  {
    Fake fake;
    AndroidSeams seams;
    Env()
    {
      g_fake = &fake;
      android_seams().clear();
      android_state() = AndroidProcessState();
      android_documents().clear();
      android_documents_pending() = false;
      fake.live_sessions = { 1, 2 };
      fake.frames = { 0x10001u, 0x20001u };
      seams.session_valid        = f_session;
      seams.frame_valid          = f_frame;
      seams.apply_keep_screen_on = f_keep;
      seams.apply_orientation    = f_orient;
      seams.apply_bars_hidden    = f_bars;
      seams.display              = f_display;
      seams.keyboard_inset       = f_kb;
      seams.sdk_int              = f_sdk;
      seams.copy_to_document     = f_copy;
      android_add_seams(&seams);
    }
    ~Env()
    {
      android_seams().clear();
      android_state() = AndroidProcessState();
      android_documents().clear();
      g_fake = nullptr;
    }
  };

  const neui_session_t S1 = { 1 }, S2 = { 2 }, S9 = { 9 };
  const neui_widget_t  F1 = { 0x10001u }, F2 = { 0x20001u }, NOT_A_FRAME = { 0x10005u };
}

// ---- The interface's shape ---------------------------------------------------------

TEST_CASE("android api: the event is its own category, the vtable is complete")
{
  CHECK_EQ((int)(NEUI_EVENT_ANDROID_ENVIRONMENT_CHANGED & 0xffff), 0x000D);
  CHECK_EQ((int)(NEUI_EVENT_ANDROID_ENVIRONMENT_CHANGED >> 16), 1);
  CHECK((NEUI_EVENT_ANDROID_ENVIRONMENT_CHANGED & 0xffff) != (NEUI_EVENT_WEB_MESSAGE & 0xffff));
  CHECK((NEUI_EVENT_ANDROID_ENVIRONMENT_CHANGED & 0xffff) != (NEUI_EVENT_IOS_ENVIRONMENT_CHANGED & 0xffff));
  CHECK(std::string(NEUI_API_ANDROID) == "com.defiantnerd.neui.extension.android/0");
  // Every slot is set: "never handed out inert".
  const void* const* p = reinterpret_cast<const void* const*>(&k_android_api.set_keep_screen_on);
  const size_t n = (sizeof(neui_android_api_t) - offsetof(neui_android_api_t, set_keep_screen_on)) / sizeof(void*);
  CHECK_EQ(n, (size_t)13);
  for (size_t i = 0; i < n; ++i) CHECK(p[i] != nullptr);
  CHECK_EQ(k_android_api.neui_version, (uint32_t)NEUI_VERSION);
}

// ---- Keep the screen on -------------------------------------------------------------

TEST_CASE("android api: keep-screen-on is refcounted per session, the flag follows 'any'")
{
  Env env;
  auto& a = k_android_api;
  CHECK_EQ(a.keep_screen_on(S1), 0);
  a.set_keep_screen_on(S1, 1);
  a.set_keep_screen_on(S1, 1);   // a second component holds it too
  CHECK_EQ(a.keep_screen_on(S1), 1);
  CHECK((env.fake.keep_on == std::vector<int>{ 1 }));   // applied once
  a.set_keep_screen_on(S1, 0);
  CHECK_EQ(a.keep_screen_on(S1), 1);                     // one hold left
  CHECK((env.fake.keep_on == std::vector<int>{ 1 }));
  a.set_keep_screen_on(S2, 1);                           // another session
  a.set_keep_screen_on(S1, 0);
  CHECK_EQ(a.keep_screen_on(S1), 0);
  CHECK_EQ(a.keep_screen_on(S2), 1);
  CHECK((env.fake.keep_on == std::vector<int>{ 1 }));   // S2 still holds it
  a.set_keep_screen_on(S2, 0);
  CHECK((env.fake.keep_on == std::vector<int>{ 1, 0 }));
  // A release below zero is no hold, and changes nothing.
  a.set_keep_screen_on(S1, 0);
  CHECK_EQ(a.keep_screen_on(S1), 0);
  CHECK((env.fake.keep_on == std::vector<int>{ 1, 0 }));
}

TEST_CASE("android api: a session that goes drops its holds and lifts its requests")
{
  Env env;
  auto& a = k_android_api;
  a.set_keep_screen_on(S1, 1);
  a.set_keep_screen_on(S1, 1);
  a.set_supported_orientations(S1, F1, NEUI_ANDROID_ORIENTATION_LANDSCAPE);
  a.set_system_bars_hidden(S1, F1, 1);
  android_session_shutdown(1);
  CHECK((env.fake.keep_on == std::vector<int>{ 1, 0 }));
  CHECK_EQ(env.fake.orientation.back(), k_screen_orientation_unspecified);
  CHECK((env.fake.bars == std::vector<int>{ 1, 0 }));
  CHECK_EQ(a.keep_screen_on(S1), 0);
  // Another session's request is not lifted by this one going.
  a.set_supported_orientations(S2, F2, NEUI_ANDROID_ORIENTATION_PORTRAIT);
  a.set_keep_screen_on(S1, 1);
  android_session_shutdown(1);
  CHECK_EQ(env.fake.orientation.back(), k_screen_orientation_portrait);
  CHECK_EQ(a.supported_orientations(S2, F2), (uint32_t)NEUI_ANDROID_ORIENTATION_PORTRAIT);
  // A session that never asked for anything: nothing applied.
  const size_t k = env.fake.keep_on.size(), o = env.fake.orientation.size();
  android_session_shutdown(7);
  CHECK_EQ(env.fake.keep_on.size(), k);
  CHECK_EQ(env.fake.orientation.size(), o);
}

TEST_CASE("android api: calls for a session that is not live change nothing")
{
  Env env;
  auto& a = k_android_api;
  a.set_keep_screen_on(S9, 1);
  CHECK(env.fake.keep_on.empty());
  CHECK_EQ(a.keep_screen_on(S9), 0);
  a.set_supported_orientations(S9, F1, NEUI_ANDROID_ORIENTATION_LANDSCAPE);
  CHECK(env.fake.orientation.empty());
  // A widget that is not a frame (or another session's frame).
  a.set_supported_orientations(S1, NOT_A_FRAME, NEUI_ANDROID_ORIENTATION_LANDSCAPE);
  a.set_supported_orientations(S1, F2, NEUI_ANDROID_ORIENTATION_LANDSCAPE);
  a.set_system_bars_hidden(S1, F2, 1);
  CHECK(env.fake.orientation.empty());
  CHECK(env.fake.bars.empty());
  CHECK_EQ(a.supported_orientations(S1, NOT_A_FRAME), 0u);
  CHECK_EQ(a.orientation(S1, NOT_A_FRAME), NEUI_ANDROID_ORIENTATION_UNKNOWN);
}

// ---- Orientation -----------------------------------------------------------------------

TEST_CASE("android api: SCREEN_ORIENTATION values are the SDK's")
{
  // android.content.pm.ActivityInfo (documented constants).
  CHECK_EQ(k_screen_orientation_unspecified, -1);
  CHECK_EQ(k_screen_orientation_landscape, 0);
  CHECK_EQ(k_screen_orientation_portrait, 1);
  CHECK_EQ(k_screen_orientation_reverse_landscape, 8);
  CHECK_EQ(k_screen_orientation_reverse_portrait, 9);
  CHECK_EQ(k_screen_orientation_user_landscape, 11);
  CHECK_EQ(k_screen_orientation_user_portrait, 12);
}

TEST_CASE("android_orientation_request: masks Android can express, and widening")
{
  struct C { uint32_t mask; int so; uint32_t applied; };
  const C cases[] = {
    { 0, -1, NEUI_ANDROID_ORIENTATION_ALL },
    { NEUI_ANDROID_ORIENTATION_ALL, -1, NEUI_ANDROID_ORIENTATION_ALL },
    { NEUI_ANDROID_ORIENTATION_PORTRAIT, 1, NEUI_ANDROID_ORIENTATION_PORTRAIT },
    { NEUI_ANDROID_ORIENTATION_LANDSCAPE, 0, NEUI_ANDROID_ORIENTATION_LANDSCAPE },
    { NEUI_ANDROID_ORIENTATION_REVERSE_PORTRAIT, 9, NEUI_ANDROID_ORIENTATION_REVERSE_PORTRAIT },
    { NEUI_ANDROID_ORIENTATION_REVERSE_LANDSCAPE, 8, NEUI_ANDROID_ORIENTATION_REVERSE_LANDSCAPE },
    { NEUI_ANDROID_ORIENTATION_ALL_PORTRAIT, 12, NEUI_ANDROID_ORIENTATION_ALL_PORTRAIT },
    { NEUI_ANDROID_ORIENTATION_ALL_LANDSCAPE, 11, NEUI_ANDROID_ORIENTATION_ALL_LANDSCAPE },
    // No Android value: widened to "any".
    { NEUI_ANDROID_ORIENTATION_PORTRAIT | NEUI_ANDROID_ORIENTATION_LANDSCAPE, -1, NEUI_ANDROID_ORIENTATION_ALL },
    { NEUI_ANDROID_ORIENTATION_ALL & ~NEUI_ANDROID_ORIENTATION_REVERSE_PORTRAIT, -1, NEUI_ANDROID_ORIENTATION_ALL },
    // Unknown bits are ignored.
    { NEUI_ANDROID_ORIENTATION_PORTRAIT | 0x100u, 1, NEUI_ANDROID_ORIENTATION_PORTRAIT },
  };
  for (const C& c : cases) {
    const auto r = android_orientation_request(c.mask);
    CHECK_EQ(r.screen_orientation, c.so);
    CHECK_EQ(r.applied, c.applied);
  }
}

TEST_CASE("android api: supported_orientations reports what was applied")
{
  Env env;
  auto& a = k_android_api;
  CHECK_EQ(a.supported_orientations(S1, F1), (uint32_t)NEUI_ANDROID_ORIENTATION_ALL);
  a.set_supported_orientations(S1, F1, NEUI_ANDROID_ORIENTATION_PORTRAIT | NEUI_ANDROID_ORIENTATION_LANDSCAPE);
  CHECK_EQ(a.supported_orientations(S1, F1), (uint32_t)NEUI_ANDROID_ORIENTATION_ALL);
  CHECK_EQ(env.fake.orientation.back(), -1);
  a.set_supported_orientations(S1, F1, NEUI_ANDROID_ORIENTATION_ALL_LANDSCAPE);
  CHECK_EQ(a.supported_orientations(S1, F1), (uint32_t)NEUI_ANDROID_ORIENTATION_ALL_LANDSCAPE);
  CHECK_EQ(env.fake.orientation.back(), 11);
  // Process-wide: the other session reads the same; the last call wins.
  CHECK_EQ(a.supported_orientations(S2, F2), (uint32_t)NEUI_ANDROID_ORIENTATION_ALL_LANDSCAPE);
  a.set_supported_orientations(S2, F2, NEUI_ANDROID_ORIENTATION_PORTRAIT);
  // S1 no longer owns the request: its going does not lift S2's.
  android_session_shutdown(1);
  CHECK_EQ(a.supported_orientations(S2, F2), (uint32_t)NEUI_ANDROID_ORIENTATION_PORTRAIT);
}

TEST_CASE("android_orientation_of: rotation and natural orientation")
{
  // A phone, 1080 x 2400 at rotation 0.
  CHECK_EQ(android_orientation_of(0, 1080, 2400), NEUI_ANDROID_ORIENTATION_PORTRAIT);
  CHECK_EQ(android_orientation_of(1, 2400, 1080), NEUI_ANDROID_ORIENTATION_LANDSCAPE);
  CHECK_EQ(android_orientation_of(2, 1080, 2400), NEUI_ANDROID_ORIENTATION_REVERSE_PORTRAIT);
  CHECK_EQ(android_orientation_of(3, 2400, 1080), NEUI_ANDROID_ORIENTATION_REVERSE_LANDSCAPE);
  // A tablet, 2560 x 1600 at rotation 0 (landscape natural): portrait at 270.
  CHECK_EQ(android_orientation_of(0, 2560, 1600), NEUI_ANDROID_ORIENTATION_LANDSCAPE);
  CHECK_EQ(android_orientation_of(1, 1600, 2560), NEUI_ANDROID_ORIENTATION_REVERSE_PORTRAIT);
  CHECK_EQ(android_orientation_of(2, 2560, 1600), NEUI_ANDROID_ORIENTATION_REVERSE_LANDSCAPE);
  CHECK_EQ(android_orientation_of(3, 1600, 2560), NEUI_ANDROID_ORIENTATION_PORTRAIT);
  // A square display counts as portrait-natural.
  CHECK_EQ(android_orientation_of(0, 1000, 1000), NEUI_ANDROID_ORIENTATION_PORTRAIT);
  // Unknown input.
  CHECK_EQ(android_orientation_of(-1, 1080, 2400), NEUI_ANDROID_ORIENTATION_UNKNOWN);
  CHECK_EQ(android_orientation_of(4, 1080, 2400), NEUI_ANDROID_ORIENTATION_UNKNOWN);
  CHECK_EQ(android_orientation_of(0, 0, 2400), NEUI_ANDROID_ORIENTATION_UNKNOWN);
}

TEST_CASE("android api: orientation, keyboard inset, sdk through the seams")
{
  Env env;
  auto& a = k_android_api;
  CHECK_EQ(a.orientation(S1, F1), NEUI_ANDROID_ORIENTATION_UNKNOWN);   // no display yet
  env.fake.rotation = 1; env.fake.w = 2400; env.fake.h = 1080;
  CHECK_EQ(a.orientation(S1, F1), NEUI_ANDROID_ORIENTATION_LANDSCAPE);
  env.fake.kb = 240;
  CHECK_EQ(a.keyboard_inset(S1, F1), 240);
  CHECK_EQ(a.keyboard_inset(S1, NOT_A_FRAME), 0);
  env.fake.kb = -3;
  CHECK_EQ(a.keyboard_inset(S1, F1), 0);
  CHECK_EQ(a.sdk_int(S1), 36);
}

TEST_CASE("android api: system bars, one request at a time")
{
  Env env;
  auto& a = k_android_api;
  CHECK_EQ(a.system_bars_hidden(S1, F1), 0);
  a.set_system_bars_hidden(S1, F1, 1);
  a.set_system_bars_hidden(S1, F1, 1);   // no second apply
  CHECK((env.fake.bars == std::vector<int>{ 1 }));
  CHECK_EQ(a.system_bars_hidden(S2, F2), 1);
  a.set_system_bars_hidden(S2, F2, 0);
  CHECK((env.fake.bars == std::vector<int>{ 1, 0 }));
  android_session_shutdown(1);   // S1's request was replaced: nothing to undo
  CHECK((env.fake.bars == std::vector<int>{ 1, 0 }));
}

// ---- Documents -------------------------------------------------------------------------

TEST_CASE("android api: a file-dialog path stands for its document")
{
  Env env;
  auto& a = k_android_api;
  android_link_document("/c/neui-docs/1/a.txt", "content://p/doc/1");
  CHECK(std::string(a.document_uri(S1, "/c/neui-docs/1/a.txt")) == "content://p/doc/1");
  CHECK(a.document_uri(S1, "/c/neui-docs/1/b.txt") == nullptr);
  CHECK(a.document_uri(S1, nullptr) == nullptr);
  CHECK(a.document_uri(S9, "/c/neui-docs/1/a.txt") == nullptr);   // not a live session
  CHECK_EQ(a.document_state(S1, "/c/neui-docs/1/a.txt"), NEUI_ANDROID_DOC_CLEAN);
  CHECK_EQ(a.document_state(S1, "/elsewhere"), NEUI_ANDROID_DOC_NONE);
  CHECK_EQ(a.commit_document(S1, "/elsewhere"), -1);
  CHECK_EQ(a.commit_document(S1, "/c/neui-docs/1/a.txt"), 1);
  CHECK((env.fake.copies == std::vector<std::string>{ "/c/neui-docs/1/a.txt>content://p/doc/1" }));
  CHECK_EQ(a.document_state(S1, "/c/neui-docs/1/a.txt"), NEUI_ANDROID_DOC_WRITTEN);
  env.fake.copy_ok = false;
  CHECK_EQ(a.commit_document(S1, "/c/neui-docs/1/a.txt"), 0);
  CHECK_EQ(a.document_state(S1, "/c/neui-docs/1/a.txt"), NEUI_ANDROID_DOC_FAILED);
  // Linked again (a second open of the same name gets another directory, but
  // the same path linked anew starts clean).
  android_link_document("/c/neui-docs/1/a.txt", "content://p/doc/2");
  CHECK_EQ(a.document_state(S1, "/c/neui-docs/1/a.txt"), NEUI_ANDROID_DOC_CLEAN);
  CHECK(std::string(a.document_uri(S1, "/c/neui-docs/1/a.txt")) == "content://p/doc/2");
}

namespace
{
  // A writable scratch directory: TMPDIR / TEMP, the device's /data/local/tmp
  // (neui_tests runs there over adb), /tmp, else the working directory.
  std::string scratch_dir()
  {
    const char* cands[] = { std::getenv("TMPDIR"), std::getenv("TEMP"), std::getenv("TMP"),
                            "/data/local/tmp", "/tmp", "." };
    for (const char* c : cands) {
      if (!c || !*c) continue;
      const std::string probe = std::string(c) + "/neui_android_api_probe";
      if (FILE* f = std::fopen(probe.c_str(), "wb")) {
        std::fclose(f);
        std::remove(probe.c_str());
        return c;
      }
    }
    return ".";
  }

  struct TempFile
  {
    std::string path;
    explicit TempFile(const char* name) : path(scratch_dir() + "/neui_android_api_" + name) { std::remove(path.c_str()); }
    ~TempFile() { std::remove(path.c_str()); }
    void write(const std::string& bytes) const
    {
      FILE* f = std::fopen(path.c_str(), "wb");
      if (f) { std::fwrite(bytes.data(), 1, bytes.size(), f); std::fclose(f); }
    }
  };
}

TEST_CASE("android_file_digest: FNV-1a 64 and length; a missing file is the empty document")
{
  TempFile t("digest");
  AndroidDigest none, empty, a;
  CHECK(android_file_digest(t.path, none));     // missing: true, the empty digest
  t.write("");
  CHECK(android_file_digest(t.path, empty));
  CHECK(none == empty);
  t.write("a");
  CHECK(android_file_digest(t.path, a));
  CHECK_EQ(a.size, (int64_t)1);
  CHECK(a.hash == 0xaf63dc4c8601ec8cull);       // FNV-1a 64 of "a"
  CHECK(a != empty);
}

TEST_CASE("android api: the write-back rule - only a real change is copied, once")
{
  Env env;
  TempFile ta("a"), tb("b");
  ta.write("first");
  android_link_document(ta.path, "content://a");   // copied in: the document holds "first"
  android_link_document(tb.path, "content://b");   // a save: the document is empty, no file yet
  CHECK(!android_note_written("/nowhere/other"));  // not a document path
  CHECK(!android_documents_pending());
  CHECK_EQ(android_flush_documents(), 0);
  // r+ / read / close: noticed, nothing changed - nothing copied, no state change.
  CHECK(android_note_written(ta.path));
  CHECK(android_documents_pending());
  CHECK_EQ(android_flush_documents(), 0);
  CHECK(!android_documents_pending());
  CHECK(env.fake.copies.empty());
  CHECK_EQ(k_android_api.document_state(S1, ta.path.c_str()), NEUI_ANDROID_DOC_CLEAN);
  // The same length, other bytes (an mtime check could miss this): copied.
  ta.write("fir5t");
  android_note_written(ta.path);
  android_note_written(ta.path);                    // two closes before a turn: one copy
  CHECK_EQ(android_flush_documents(), 1);
  CHECK((env.fake.copies == std::vector<std::string>{ ta.path + ">content://a" }));
  CHECK_EQ(k_android_api.document_state(S1, ta.path.c_str()), NEUI_ANDROID_DOC_WRITTEN);
  android_note_written(ta.path);                    // closed again unchanged
  CHECK_EQ(android_flush_documents(), 0);
  // A saved path written empty: the document is empty already.
  tb.write("");
  android_note_written(tb.path);
  CHECK_EQ(android_flush_documents(), 0);
  // commit copies whatever the file holds, and the next unchanged close copies nothing.
  tb.write("saved");
  CHECK_EQ(k_android_api.commit_document(S1, tb.path.c_str()), 1);
  android_note_written(tb.path);
  CHECK_EQ(android_flush_documents(), 0);
  CHECK_EQ(env.fake.copies.size(), (size_t)2);
  // A failed copy keeps the old digest: the next close tries again.
  env.fake.copy_ok = false;
  ta.write("third");
  android_note_written(ta.path);
  CHECK_EQ(android_flush_documents(), 1);
  CHECK_EQ(k_android_api.document_state(S1, ta.path.c_str()), NEUI_ANDROID_DOC_FAILED);
  env.fake.copy_ok = true;
  android_note_written(ta.path);
  CHECK_EQ(android_flush_documents(), 1);
  CHECK_EQ(k_android_api.document_state(S1, ta.path.c_str()), NEUI_ANDROID_DOC_WRITTEN);
}

namespace
{
  int g_keep_budget = 0;
  bool f_keep_going() { return g_keep_budget-- > 0; }
}

TEST_CASE("android api: an overflow checks every link; a bounded flush leaves the rest pending")
{
  Env env;
  TempFile ta("oa"), tb("ob"), tc("oc");
  ta.write("a"); tb.write("b"); tc.write("c");
  android_link_document(ta.path, "content://a");
  android_link_document(tb.path, "content://b");
  android_link_document(tc.path, "content://c");
  tb.write("B"); tc.write("C");
  android_note_all_written();                      // inotify lost events
  g_keep_budget = 2;                               // time for two paths (a: compared only, b: copied)
  CHECK_EQ(android_flush_documents(&f_keep_going), 1);
  CHECK(android_documents_pending());              // the rest waits
  CHECK_EQ(android_flush_documents(), 1);
  CHECK(!android_documents_pending());
  CHECK_EQ(env.fake.copies.size(), (size_t)2);     // a (unchanged) was never copied
}

namespace
{
  std::vector<std::string> g_released;
  void f_release(const std::string& p) { g_released.push_back(p); }
}

TEST_CASE("android api: release right after the fclose - nothing noticed yet - still writes back")
{
  Env env;
  env.seams.release_document = f_release;
  g_released.clear();
  TempFile t("rn");
  android_link_document(t.path, "content://saved");   // a save: no file yet, the document empty
  t.write(std::string(100000, 'z'));                     // written and closed; android_note_written NOT called
  CHECK_EQ(k_android_api.release_document(S1, t.path.c_str()), 1);
  CHECK((env.fake.copies == std::vector<std::string>{ t.path + ">content://saved" }));
  CHECK((g_released == std::vector<std::string>{ t.path }));
}

TEST_CASE("android api: a failed write-back at release releases nothing")
{
  Env env;
  env.seams.release_document = f_release;
  g_released.clear();
  TempFile t("rf");
  t.write("old");
  android_link_document(t.path, "content://a");
  t.write("new bytes");
  env.fake.copy_ok = false;
  CHECK_EQ(k_android_api.release_document(S1, t.path.c_str()), 0);
  CHECK(g_released.empty());                                          // watch and file kept
  CHECK(k_android_api.document_uri(S1, t.path.c_str()) != nullptr);   // link kept
  CHECK_EQ(k_android_api.document_state(S1, t.path.c_str()), NEUI_ANDROID_DOC_FAILED);
  env.fake.copy_ok = true;                                            // a retry succeeds
  CHECK_EQ(k_android_api.release_document(S1, t.path.c_str()), 1);
  CHECK_EQ(env.fake.copies.size(), (size_t)2);
  CHECK((g_released == std::vector<std::string>{ t.path }));
}

TEST_CASE("android api: release of a path whose file the client deleted, or never wrote")
{
  Env env;
  env.seams.release_document = f_release;
  g_released.clear();
  TempFile t("rd");
  t.write("opened bytes");
  android_link_document(t.path, "content://opened");   // an opened document, copied in
  std::remove(t.path.c_str());                         // the client deletes the cache file
  env.fake.copy_ok = false;                             // a copy attempt would fail
  CHECK_EQ(k_android_api.release_document(S1, t.path.c_str()), 1);
  CHECK(env.fake.copies.empty());                       // no write-back: the document keeps its bytes
  CHECK((g_released == std::vector<std::string>{ t.path }));
  CHECK(k_android_api.document_uri(S1, t.path.c_str()) == nullptr);
  // A fresh save the client never wrote: released as before, nothing copied.
  TempFile u("rs");
  android_link_document(u.path, "content://saved");
  CHECK_EQ(k_android_api.release_document(S1, u.path.c_str()), 1);
  CHECK(env.fake.copies.empty());
  CHECK_EQ(g_released.size(), (size_t)2);
}

TEST_CASE("android api: after a failed copy the old bytes are written again")
{
  Env env;
  TempFile t("fo");
  t.write("old");
  android_link_document(t.path, "content://a");   // the document holds "old"
  t.write("new");
  env.fake.copy_ok = false;
  android_note_written(t.path);
  CHECK_EQ(android_flush_documents(), 1);          // failed: the document may now be truncated
  env.fake.copy_ok = true;
  t.write("old");                                  // the user puts the old bytes back
  android_note_written(t.path);
  CHECK_EQ(android_flush_documents(), 1);          // copied: the document's content was unknown
  CHECK_EQ(k_android_api.document_state(S1, t.path.c_str()), NEUI_ANDROID_DOC_WRITTEN);
  android_note_written(t.path);
  CHECK_EQ(android_flush_documents(), 0);          // and known again
}

TEST_CASE("android api: release_document writes a pending change back, then forgets the path")
{
  Env env;
  env.seams.release_document = f_release;
  g_released.clear();
  TempFile ta("ra");
  ta.write("x");
  android_link_document(ta.path, "content://a");
  CHECK_EQ(k_android_api.release_document(S1, "/nowhere"), -1);
  CHECK_EQ(k_android_api.release_document(S9, ta.path.c_str()), -1);   // not a live session
  ta.write("y");
  android_note_written(ta.path);
  CHECK_EQ(k_android_api.release_document(S1, ta.path.c_str()), 1);
  CHECK((env.fake.copies == std::vector<std::string>{ ta.path + ">content://a" }));
  CHECK((g_released == std::vector<std::string>{ ta.path }));
  CHECK(k_android_api.document_uri(S1, ta.path.c_str()) == nullptr);
  CHECK_EQ(k_android_api.release_document(S1, ta.path.c_str()), -1);
  CHECK(!android_note_written(ta.path));
}

namespace
{
  // A copy seam that, like the platform's, first takes in news of writes -
  // which marks the path being copied pending again.
  bool f_copy_noting(const std::string& p, const std::string& u)
  {
    android_note_written(p);
    return f_copy(p, u);
  }
}

TEST_CASE("android api: a write noticed during the copy is not copied twice")
{
  Env env;
  env.seams.copy_to_document = f_copy_noting;
  android_link_document("/c/1/a", "content://a");
  CHECK_EQ(k_android_api.commit_document(S1, "/c/1/a"), 1);
  CHECK_EQ(android_flush_documents(), 0);
  CHECK_EQ(env.fake.copies.size(), (size_t)1);
}

TEST_CASE("android api: no copy seam means a failed write-back")
{
  Env env;
  env.seams.copy_to_document = nullptr;
  android_link_document("/c/1/a", "content://a");
  CHECK_EQ(k_android_api.commit_document(S1, "/c/1/a"), 0);
  CHECK_EQ(k_android_api.document_state(S1, "/c/1/a"), NEUI_ANDROID_DOC_FAILED);
}

// ---- The file dialog's MIME types ------------------------------------------------------

TEST_CASE("android_mime_for_extension: the table, case-insensitive")
{
  CHECK(std::string(android_mime_for_extension("png")) == "image/png");
  CHECK(std::string(android_mime_for_extension("PNG")) == "image/png");
  CHECK(std::string(android_mime_for_extension("Jpeg")) == "image/jpeg");
  CHECK(std::string(android_mime_for_extension("txt")) == "text/plain");
  CHECK(std::string(android_mime_for_extension("wav")) == "audio/x-wav");
  CHECK(android_mime_for_extension("preset") == nullptr);
  CHECK(android_mime_for_extension("") == nullptr);
}

TEST_CASE("android_pattern_extension: only *.<ext> names an extension")
{
  CHECK(android_pattern_extension("*.png") == "png");
  CHECK(android_pattern_extension("*.tar.gz") == "gz");
  CHECK(android_pattern_extension("*") == "");
  CHECK(android_pattern_extension("*.*") == "");
  CHECK(android_pattern_extension("*.p?g") == "");
  CHECK(android_pattern_extension("notes*") == "");
  CHECK(android_pattern_extension("a.png") == "");
  CHECK(android_pattern_extension("*.") == "");
}

TEST_CASE("android_filter_mimes: the union, or no restriction")
{
  neui_file_filter_t f1[] = { { "Images", "*.png;*.jpg;*.JPEG" }, { "Text", "*.txt" } };
  neui_file_dialog_t d = {};
  d.filters = f1; d.filter_count = 2;
  auto m = android_filter_mimes(&d);
  CHECK((m == std::vector<std::string>{ "image/png", "image/jpeg", "text/plain" }));   // jpeg once
  // "All files" anywhere: no restriction.
  neui_file_filter_t f2[] = { { "Images", "*.png" }, { "All", "*" } };
  d.filters = f2;
  CHECK(android_filter_mimes(&d).empty());
  // A pattern the picker cannot express: no restriction (widened, never narrowed).
  neui_file_filter_t f3[] = { { "Presets", "*.preset" }, { "Images", "*.png" } };
  d.filters = f3;
  CHECK(android_filter_mimes(&d).empty());
  neui_file_filter_t f4[] = { { "Odd", "*.p?g" } };
  d.filters = f4; d.filter_count = 1;
  CHECK(android_filter_mimes(&d).empty());
  // No filters, no descriptor.
  d.filters = nullptr; d.filter_count = 0;
  CHECK(android_filter_mimes(&d).empty());
  CHECK(android_filter_mimes(nullptr).empty());
  // An entry with no usable pattern is dropped by parse_filters, not "all".
  neui_file_filter_t f5[] = { { "Empty", " ; " }, { "Text", "*.txt" } };
  d.filters = f5; d.filter_count = 2;
  CHECK((android_filter_mimes(&d) == std::vector<std::string>{ "text/plain" }));
}

TEST_CASE("android_save_title / android_save_mime: the suggested name and its type")
{
  neui_file_filter_t f[] = { { "Text", "*.txt" }, { "Presets", "*.preset" } };
  neui_file_dialog_t d = {};
  d.filters = f; d.filter_count = 2;
  d.initial_name = "notes";
  CHECK(android_save_title(&d) == "notes.txt");
  d.default_filter = 1;
  CHECK(android_save_title(&d) == "notes.preset");
  d.initial_name = "song.wav";                         // has one: left alone
  CHECK(android_save_title(&d) == "song.wav");
  d.initial_name = "/sdcard/some/dir/lead";             // the leaf only
  CHECK(android_save_title(&d) == "lead.preset");
  d.initial_name = nullptr;
  CHECK(android_save_title(&d) == "untitled.preset");
  CHECK(android_save_title(nullptr) == "untitled");
  CHECK(android_save_mime("notes.txt") == "text/plain");
  CHECK(android_save_mime("lead.preset") == "application/octet-stream");
  CHECK(android_save_mime("untitled") == "application/octet-stream");
  CHECK(android_save_mime(".bashrc") == "application/octet-stream");
}

// ---- Cache names ------------------------------------------------------------------------

TEST_CASE("android_doc_leaf: a display name as a safe file name")
{
  CHECK(android_doc_leaf("report 2026.pdf") == "report 2026.pdf");
  CHECK(android_doc_leaf("a/b\\c.txt") == "a_b\\c.txt");      // only '/' separates on Linux
  CHECK(android_doc_leaf(std::string("x\ny\x01z", 5)) == "x_y_z");
  CHECK(android_doc_leaf("") == "document");
  CHECK(android_doc_leaf(".") == "document");
  CHECK(android_doc_leaf("..") == "document");
  CHECK(android_doc_leaf("", "save.txt") == "save.txt");
  const std::string utf8 = "Gr\xC3\xBC\xC3\x9F" "e \xE2\x98\x83.txt";   // a German word and a snowman
  CHECK(android_doc_leaf(utf8) == utf8);                        // UTF-8 kept
  // Too long: the stem is cut (on a character boundary), the extension kept.
  std::string longname;
  for (int i = 0; i < 100; ++i) longname += "\xC3\xBC";       // 200 bytes of u-umlaut
  longname += std::string(80, 'a') + ".wav";
  const std::string leaf = android_doc_leaf(longname);
  CHECK(leaf.size() <= 255);
  CHECK(leaf.size() >= 250);
  CHECK(leaf.substr(leaf.size() - 4) == ".wav");
  std::string all_u;
  for (int i = 0; i < 200; ++i) all_u += "\xC3\xBC";          // 400 bytes, no extension
  const std::string cut = android_doc_leaf(all_u);
  CHECK(cut.size() <= 255);
  CHECK(cut.size() % 2 == 0);                                  // never half a character
}

TEST_CASE("android_doc_dir / android_drop_dir / android_file_uri")
{
  CHECK(android_doc_dir("/data/user/0/p/cache", 3) == "/data/user/0/p/cache/neui-docs/3");
  CHECK(android_drop_dir("/data/user/0/p/cache/", 1) == "/data/user/0/p/cache/neui-drop/1");
  CHECK(android_file_uri("/c/neui-drop/1/a b.txt") == "file:///c/neui-drop/1/a%20b.txt");
  CHECK(android_file_uri("/c/x#?%.png") == "file:///c/x%23%3F%25.png");
  CHECK(android_file_uri("/c/\xC3\xBC") == "file:///c/%C3%BC");
}

TEST_CASE("android_split_lines: one entry per line, empty lines dropped")
{
  CHECK((android_split_lines("a\nb\n") == std::vector<std::string>{ "a", "b" }));
  CHECK((android_split_lines("a\n\nb") == std::vector<std::string>{ "a", "b" }));
  CHECK(android_split_lines("").empty());
  CHECK(android_split_lines("\n").empty());
  CHECK((android_split_lines("content://x") == std::vector<std::string>{ "content://x" }));
}

// ---- Drag and drop ----------------------------------------------------------------------

TEST_CASE("android_drop_formats: a ClipDescription's types as neui formats")
{
  CHECK((android_drop_formats({ "text/plain" }) == std::vector<std::string>{ NEUI_MIME_TEXT }));
  CHECK((android_drop_formats({ "text/html" }) == std::vector<std::string>{ NEUI_MIME_TEXT, NEUI_MIME_HTML }));
  CHECK((android_drop_formats({ "image/png" }) == std::vector<std::string>{ NEUI_MIME_URI_LIST, "image/png" }));
  CHECK((android_drop_formats({ "text/uri-list" }) == std::vector<std::string>{ NEUI_MIME_URI_LIST }));
  CHECK((android_drop_formats({ "image/*" }) == std::vector<std::string>{ NEUI_MIME_URI_LIST }));
  CHECK(android_drop_formats({ "text/vnd.android.intent" }).empty());
  CHECK(android_drop_formats({ "nonsense" }).empty());
  CHECK((android_drop_formats({ "text/plain", "text/html", "image/png", "image/jpeg", "image/png" }) ==
         std::vector<std::string>{ NEUI_MIME_TEXT, NEUI_MIME_HTML, NEUI_MIME_URI_LIST, "image/png", "image/jpeg" }));
}

TEST_CASE("android_drag_touch / android_drag_mouse: what a sample does to an in-app drag")
{
  using S = AndroidDragStep;
  CHECK(android_drag_touch(2, false) == S::Over);     // MOVE
  CHECK(android_drag_touch(1, false) == S::Drop);     // UP
  CHECK(android_drag_touch(3, false) == S::Cancel);   // CANCEL
  CHECK(android_drag_touch(0, true) == S::Cancel);    // a new stream: the release was lost
  CHECK(android_drag_touch(0, false) == S::Ignore);
  CHECK(android_drag_touch(5, false) == S::Ignore);   // a second finger
  CHECK(android_drag_touch(6, false) == S::Ignore);
  CHECK(android_drag_mouse(2, 1) == S::Over);
  CHECK(android_drag_mouse(2, 0) == S::Over);         // an injected move without buttons goes on
  CHECK(android_drag_mouse(1, 0) == S::Drop);
  CHECK(android_drag_mouse(12, 0) == S::Drop);        // BUTTON_RELEASE of the last button
  CHECK(android_drag_mouse(12, 2) == S::Ignore);      // another button still held
  CHECK(android_drag_mouse(11, 3) == S::Ignore);      // BUTTON_PRESS
  CHECK(android_drag_mouse(3, 0) == S::Cancel);
}

TEST_CASE("android_drag_suggest: the shared Ctrl / Shift convention from the meta state")
{
  const uint32_t all = NEUI_DND_ACTION_COPY | NEUI_DND_ACTION_MOVE | NEUI_DND_ACTION_LINK;
  CHECK_EQ(android_drag_suggest(all, 0), (uint32_t)NEUI_DND_ACTION_COPY);
  CHECK_EQ(android_drag_suggest(all, 0x1000), (uint32_t)NEUI_DND_ACTION_COPY);   // CTRL_ON
  CHECK_EQ(android_drag_suggest(all, 0x0001), (uint32_t)NEUI_DND_ACTION_MOVE);   // SHIFT_ON
  CHECK_EQ(android_drag_suggest(all, 0x0040), (uint32_t)NEUI_DND_ACTION_MOVE);   // SHIFT_LEFT_ON alone
  CHECK_EQ(android_drag_suggest(all, 0x2001), (uint32_t)NEUI_DND_ACTION_LINK);   // CTRL_LEFT + SHIFT
  CHECK_EQ(android_drag_suggest(NEUI_DND_ACTION_MOVE, 0), (uint32_t)NEUI_DND_ACTION_MOVE);
  CHECK_EQ(android_drag_suggest(NEUI_DND_ACTION_MOVE, 0x1000), 0u);   // asked for copy, not offered
  CHECK_EQ(android_drag_suggest(all, 0x0002), (uint32_t)NEUI_DND_ACTION_COPY);   // Alt means nothing
}
