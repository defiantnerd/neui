#pragma once

#include <neui/neui.h>      // NEUI_VERSION, NEUI_MIME_*, neui_file_dialog_t
#include <neui/d/android.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../dnd_modifier_suggest.h"
#include "../file_dialog_model.h"

// NEUI_API_ANDROID (include/neui/d/android.h) and the other Stage 7 decisions
// of the Android platform layer (plans/android-host.md) that need no JNI: the
// vtable over a registry of platform seams, the per-session holds it keeps,
// orientation mapping, the documents behind file-dialog paths, the file
// dialog's MIME types and cache names, and what a drop or an in-app drag makes
// of Android's input. Like the other hosts/shared/android headers it is not
// platform-guarded and includes no SDK header, so all of it is Tier-1 tested on
// every platform (tests/test_android_api.cpp) against fake seams.
//
// Safe to include from more than one TU: every definition is inline (one
// instance of the state, one address for k_android_api).

namespace neui_detail
{
  // ---- Seams -----------------------------------------------------------------
  //
  // What only the platform layer can do (JNI, the window manager, the frames).
  // A REGISTRY, not one slot, as hosts/shared/metrics.h and ios_api.h: seams
  // are added, never assigned, so a second registration cannot silently
  // replace the first. Every member may be null. A query takes the first seam
  // that answers; an action runs on every seam.
  struct AndroidSeams
  {
    // Whether `session` is live on this host (state is kept per session id).
    bool (*session_valid)(uint32_t session_id) = nullptr;
    // Whether `frame` is a frame (APPWINDOW / PLUGWINDOW / DIALOG) of a live
    // session of this host.
    bool (*frame_valid)(neui_session_t session, neui_widget_t frame) = nullptr;
    // Process-wide window state (posted to Android's UI thread).
    void (*apply_keep_screen_on)(bool on) = nullptr;
    void (*apply_orientation)(int screen_orientation) = nullptr;   // ActivityInfo.SCREEN_ORIENTATION_*
    void (*apply_bars_hidden)(bool hidden) = nullptr;
    // The display: rotation (Surface.ROTATION_*: 0..3) and its size in px at
    // that rotation. False when unknown.
    bool (*display)(int* rotation, int* w_px, int* h_px) = nullptr;
    // The soft keyboard over `frame`, dp. False when the frame is not this
    // host's.
    bool (*keyboard_inset)(neui_session_t session, neui_widget_t frame, int* dp) = nullptr;
    int  (*sdk_int)() = nullptr;
    // Copy `path` to the document `uri`. True when it reached the document.
    bool (*copy_to_document)(const std::string& path, const std::string& uri) = nullptr;
    // A path's link went (release_document): its watch and its cache copy go.
    void (*release_document)(const std::string& path) = nullptr;
  };

  inline std::vector<const AndroidSeams*>& android_seams()
  {
    static std::vector<const AndroidSeams*> v;
    return v;
  }

  inline void android_add_seams(const AndroidSeams* s)
  {
    if (!s) return;
    for (const AndroidSeams* e : android_seams())
      if (e == s) return;
    android_seams().push_back(s);
  }

  inline bool android_session_valid(uint32_t id)
  {
    for (const AndroidSeams* s : android_seams())
      if (s->session_valid && s->session_valid(id)) return true;
    return false;
  }

  inline bool android_frame_valid(neui_session_t session, neui_widget_t frame)
  {
    for (const AndroidSeams* s : android_seams())
      if (s->frame_valid && s->frame_valid(session, frame)) return true;
    return false;
  }

  // ---- Orientation -------------------------------------------------------------

  // android.content.pm.ActivityInfo.SCREEN_ORIENTATION_* (pinned in the test
  // against the SDK's documented values).
  constexpr int k_screen_orientation_unspecified       = -1;
  constexpr int k_screen_orientation_landscape         = 0;
  constexpr int k_screen_orientation_portrait          = 1;
  constexpr int k_screen_orientation_reverse_landscape = 8;
  constexpr int k_screen_orientation_reverse_portrait  = 9;
  constexpr int k_screen_orientation_user_landscape    = 11;
  constexpr int k_screen_orientation_user_portrait     = 12;

  struct AndroidOrientationRequest
  {
    int      screen_orientation = k_screen_orientation_unspecified;
    uint32_t applied            = NEUI_ANDROID_ORIENTATION_ALL;   // what it really allows
  };

  // A NEUI_ANDROID_ORIENTATION_* mask as the one value
  // Activity.setRequestedOrientation takes. The USER_* forms for "either
  // portrait" / "either landscape" respect the user's rotation lock, as the
  // unrestricted UNSPECIFIED does; a set Android has no value for is widened to
  // "any" (the restriction is dropped rather than half-applied), and `applied`
  // says so.
  inline AndroidOrientationRequest android_orientation_request(uint32_t mask)
  {
    mask &= NEUI_ANDROID_ORIENTATION_ALL;
    AndroidOrientationRequest r;
    switch (mask) {
      case NEUI_ANDROID_ORIENTATION_PORTRAIT:
        r.screen_orientation = k_screen_orientation_portrait; break;
      case NEUI_ANDROID_ORIENTATION_LANDSCAPE:
        r.screen_orientation = k_screen_orientation_landscape; break;
      case NEUI_ANDROID_ORIENTATION_REVERSE_PORTRAIT:
        r.screen_orientation = k_screen_orientation_reverse_portrait; break;
      case NEUI_ANDROID_ORIENTATION_REVERSE_LANDSCAPE:
        r.screen_orientation = k_screen_orientation_reverse_landscape; break;
      case NEUI_ANDROID_ORIENTATION_ALL_PORTRAIT:
        r.screen_orientation = k_screen_orientation_user_portrait; break;
      case NEUI_ANDROID_ORIENTATION_ALL_LANDSCAPE:
        r.screen_orientation = k_screen_orientation_user_landscape; break;
      default:
        return r;   // 0, ALL, or a set Android cannot express: unrestricted
    }
    r.applied = mask;
    return r;
  }

  // The display's orientation from Display.getRotation() and its size at that
  // rotation. The natural orientation (the one at rotation 0) is worked out
  // from the size: taller than wide at rotations 0 / 180 means a portrait
  // device. The rotations follow AOSP's defaults (config_reverseDefaultRotation
  // off): a portrait device has landscape at 90 and reverse landscape at 270, a
  // landscape device (a tablet) portrait at 270 and reverse portrait at 90.
  inline neui_android_orientation_t android_orientation_of(int rotation, int w_px, int h_px)
  {
    if (rotation < 0 || rotation > 3 || w_px <= 0 || h_px <= 0) return NEUI_ANDROID_ORIENTATION_UNKNOWN;
    const bool natural_portrait = (rotation % 2 == 0) ? h_px >= w_px : w_px >= h_px;
    static const neui_android_orientation_t k_portrait_dev[4] = {
      NEUI_ANDROID_ORIENTATION_PORTRAIT, NEUI_ANDROID_ORIENTATION_LANDSCAPE,
      NEUI_ANDROID_ORIENTATION_REVERSE_PORTRAIT, NEUI_ANDROID_ORIENTATION_REVERSE_LANDSCAPE };
    static const neui_android_orientation_t k_landscape_dev[4] = {
      NEUI_ANDROID_ORIENTATION_LANDSCAPE, NEUI_ANDROID_ORIENTATION_REVERSE_PORTRAIT,
      NEUI_ANDROID_ORIENTATION_REVERSE_LANDSCAPE, NEUI_ANDROID_ORIENTATION_PORTRAIT };
    return natural_portrait ? k_portrait_dev[rotation] : k_landscape_dev[rotation];
  }

  // ---- Per-session state ---------------------------------------------------------

  struct AndroidSessionState
  {
    int  keep_on        = 0;       // refcount (d/android.h)
    bool set_orientation = false;  // this session made the current request
    bool set_bars        = false;  // this session hid the bars
  };

  struct AndroidProcessState
  {
    std::map<uint32_t, AndroidSessionState> sessions;
    bool     keep_on_applied = false;
    uint32_t orientation     = NEUI_ANDROID_ORIENTATION_ALL;   // applied mask
    bool     bars_hidden     = false;
  };

  inline AndroidProcessState& android_state()
  {
    static AndroidProcessState st;
    return st;
  }

  // The process-wide keep-screen-on follows "any session holds it".
  inline void android_apply_keep_on()
  {
    AndroidProcessState& st = android_state();
    bool any = false;
    for (auto& kv : st.sessions) if (kv.second.keep_on > 0) any = true;
    if (any == st.keep_on_applied) return;
    st.keep_on_applied = any;
    for (const AndroidSeams* s : android_seams())
      if (s->apply_keep_screen_on) s->apply_keep_screen_on(any);
  }

  inline void android_set_orientation_mask(uint32_t mask)
  {
    const AndroidOrientationRequest r = android_orientation_request(mask);
    android_state().orientation = r.applied;
    for (const AndroidSeams* s : android_seams())
      if (s->apply_orientation) s->apply_orientation(r.screen_orientation);
  }

  inline void android_set_bars(bool hidden)
  {
    android_state().bars_hidden = hidden;
    for (const AndroidSeams* s : android_seams())
      if (s->apply_bars_hidden) s->apply_bars_hidden(hidden);
  }

  // ~Session (through platform_android_session_shutdown): the session's holds
  // go, and a restriction it set is lifted - the promises d/android.h makes.
  inline void android_session_shutdown(uint32_t session_id)
  {
    AndroidProcessState& st = android_state();
    auto it = st.sessions.find(session_id);
    if (it == st.sessions.end()) return;
    const AndroidSessionState was = it->second;
    st.sessions.erase(it);
    android_apply_keep_on();
    if (was.set_orientation && st.orientation != NEUI_ANDROID_ORIENTATION_ALL)
      android_set_orientation_mask(NEUI_ANDROID_ORIENTATION_ALL);
    if (was.set_bars && st.bars_hidden) android_set_bars(false);
  }

  // ---- Documents (file-dialog paths, d/android.h) ---------------------------------

  // What a file held when it was last copied in or written back: its length
  // and a 64-bit FNV-1a hash of its bytes. A missing file counts as empty (a
  // saved path before the client wrote it stands for the empty document the
  // picker created).
  struct AndroidDigest
  {
    int64_t  size = 0;
    uint64_t hash = 14695981039346656037ull;   // FNV-1a offset basis = the empty content
    bool operator==(const AndroidDigest& o) const { return size == o.size && hash == o.hash; }
    bool operator!=(const AndroidDigest& o) const { return !(*this == o); }
  };

  // A digest no file has (a negative length): "what the document holds is
  // not known".
  inline AndroidDigest android_digest_unknown()
  {
    AndroidDigest d;
    d.size = -1;
    return d;
  }

  inline void android_digest_add(AndroidDigest& d, const unsigned char* p, size_t n)
  {
    for (size_t i = 0; i < n; ++i) {
      d.hash ^= p[i];
      d.hash *= 1099511628211ull;
    }
    d.size += static_cast<int64_t>(n);
  }

  // The digest of `path` (reads it whole; a missing file is the empty digest).
  // False when the file exists but cannot be read.
  inline bool android_file_digest(const std::string& path, AndroidDigest& out)
  {
    out = AndroidDigest();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return errno == ENOENT;
    unsigned char buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) android_digest_add(out, buf, n);
    const bool ok = !std::ferror(f);
    std::fclose(f);
    return ok;
  }

  struct AndroidDocLink
  {
    std::string   uri;
    int           state   = NEUI_ANDROID_DOC_CLEAN;
    bool          pending = false;   // the client closed it after a write / renamed onto it
    AndroidDigest last;              // the bytes the document holds as far as we know
  };

  inline std::map<std::string, AndroidDocLink>& android_documents()
  {
    static std::map<std::string, AndroidDocLink> m;
    return m;
  }

  // Whether any link waits for its write-back (cheap: a flag, so the loop can
  // ask every turn - however the write was noticed, it is serviced then).
  inline bool& android_documents_pending()
  {
    static bool p = false;
    return p;
  }

  // `path` (already holding the document's bytes - an opened document copied
  // in - or not existing yet - a save) stands for `uri` from now on.
  inline void android_link_document(const std::string& path, const std::string& uri)
  {
    AndroidDocLink& l = android_documents()[path];
    l.uri = uri;
    l.state = NEUI_ANDROID_DOC_CLEAN;
    l.pending = false;
    android_file_digest(path, l.last);
  }

  // The client finished writing `path` (closed a descriptor opened for
  // writing, renamed a file onto it). False for a path no file dialog handed
  // out. Only a mark: whether the bytes really changed is decided at the flush.
  inline bool android_note_written(const std::string& path)
  {
    auto it = android_documents().find(path);
    if (it == android_documents().end()) return false;
    it->second.pending = true;
    android_documents_pending() = true;
    return true;
  }

  // Every linked path may have been written (the platform lost track - an
  // inotify queue overflow): each is checked at the flush.
  inline void android_note_all_written()
  {
    for (auto& kv : android_documents()) kv.second.pending = true;
    if (!android_documents().empty()) android_documents_pending() = true;
  }

  // The copy itself, of the bytes whose digest is `now`. `pending` is cleared
  // AFTER the seam ran: the seam first takes in the platform's own news of
  // writes (inotify), which would mark this very write pending again and copy
  // it twice.
  inline int android_copy_document(AndroidDocLink& l, const std::string& path, const AndroidDigest& now)
  {
    bool ok = false, tried = false;
    for (const AndroidSeams* s : android_seams()) {
      if (!s->copy_to_document) continue;
      tried = true;
      ok = s->copy_to_document(path, l.uri);
      break;   // one copy, by the first seam that can
    }
    l.pending = false;
    l.state = tried && ok ? NEUI_ANDROID_DOC_WRITTEN : NEUI_ANDROID_DOC_FAILED;
    // A failed copy may have truncated the document (mode "wt" opened, the
    // write failed): what it holds is unknown, so no file equals it - the
    // next close copies whatever the file holds, also the old bytes.
    if (l.state == NEUI_ANDROID_DOC_WRITTEN) l.last = now;
    else l.last = android_digest_unknown();
    return l.state == NEUI_ANDROID_DOC_WRITTEN ? 1 : 0;
  }

  // THE WRITE-BACK RULE: a pending path is copied to its document only when
  // its bytes differ from what the document was last known to hold (copied
  // in, or written back) - length first, then the hash of the content. Not
  // size + mtime: a rewrite of the same length within the file system's
  // timestamp granularity would keep both and be lost. So a descriptor opened
  // for writing and closed unchanged ("r+", read, close) writes nothing.
  // `force` (commit_document) copies whatever the file holds.
  inline int android_write_back(AndroidDocLink& l, const std::string& path, bool force, bool& copied)
  {
    copied = false;
    AndroidDigest now;
    if (!android_file_digest(path, now)) {   // exists but unreadable
      l.pending = false;
      l.state = NEUI_ANDROID_DOC_FAILED;
      return 0;
    }
    if (!force && now == l.last) {
      l.pending = false;
      return 1;   // the document already holds these bytes
    }
    copied = true;
    return android_copy_document(l, path, now);
  }

  // Every pending write-back now; the number of documents really written (or
  // failed), so the caller knows to send NEUI_ANDROID_ENV_DOCUMENT.
  // `keep_going` (may be null) is asked before each copy: false stops the
  // flush, the rest stays pending (a bounded flush at exit).
  inline int android_flush_documents(bool (*keep_going)() = nullptr)
  {
    int n = 0;
    android_documents_pending() = false;
    for (auto& kv : android_documents()) {
      if (!kv.second.pending) continue;
      if (keep_going && !keep_going()) { android_documents_pending() = true; break; }
      bool copied = false;
      android_write_back(kv.second, kv.first, false, copied);
      if (copied) ++n;
    }
    return n;
  }

  // release_document: the file is compared with the document NOW, whether
  // or not a write was noticed - the client may release right after its
  // fclose, before the platform heard of the close - and written back when
  // they differ. Only when the document then holds the file's bytes does the
  // link go (and, through the seam, the watch and the cache copy); a failed
  // write-back keeps all of it, so the user's bytes are not lost and a later
  // release (or commit) can try again. A file that no longer exists is
  // released with no write-back. -1 = not a linked path, 1 = released, 0 =
  // the write-back failed, nothing released.
  inline int android_unlink_document(const std::string& path)
  {
    auto it = android_documents().find(path);
    if (it == android_documents().end()) return -1;
    // The client deleted the file: there is nothing to write back (a missing
    // file is no request to empty the document) - released as it is, 1. A
    // saved path the client never wrote is the same case: its document is
    // the empty one the picker created.
    bool exists = true;
    if (FILE* f = std::fopen(path.c_str(), "rb")) std::fclose(f);
    else exists = errno != ENOENT;
    bool copied = false;
    if (exists && android_write_back(it->second, path, false, copied) != 1) return 0;
    android_documents().erase(it);
    for (const AndroidSeams* s : android_seams())
      if (s->release_document) s->release_document(path);
    return 1;
  }

  // ---- The vtable ----------------------------------------------------------------

  inline void NEUI_ABI android_api_set_keep_screen_on(neui_session_t session, int on)
  {
    if (!android_session_valid(session.session)) return;
    AndroidSessionState& st = android_state().sessions[session.session];
    if (on) ++st.keep_on;
    else if (st.keep_on > 0) --st.keep_on;
    android_apply_keep_on();
  }

  inline int NEUI_ABI android_api_keep_screen_on(neui_session_t session)
  {
    auto& m = android_state().sessions;
    auto it = m.find(session.session);
    return it != m.end() && it->second.keep_on > 0 ? 1 : 0;
  }

  inline neui_android_orientation_t NEUI_ABI android_api_orientation(neui_session_t session,
                                                                      neui_widget_t frame)
  {
    if (!android_frame_valid(session, frame)) return NEUI_ANDROID_ORIENTATION_UNKNOWN;
    for (const AndroidSeams* s : android_seams()) {
      int rot = 0, w = 0, h = 0;
      if (s->display && s->display(&rot, &w, &h)) return android_orientation_of(rot, w, h);
    }
    return NEUI_ANDROID_ORIENTATION_UNKNOWN;
  }

  inline void NEUI_ABI android_api_set_supported_orientations(neui_session_t session,
                                                              neui_widget_t frame, uint32_t mask)
  {
    if (!android_frame_valid(session, frame)) return;
    for (auto& kv : android_state().sessions) kv.second.set_orientation = false;
    android_state().sessions[session.session].set_orientation =
        android_orientation_request(mask).applied != NEUI_ANDROID_ORIENTATION_ALL;
    android_set_orientation_mask(mask);
  }

  inline uint32_t NEUI_ABI android_api_supported_orientations(neui_session_t session,
                                                              neui_widget_t frame)
  {
    if (!android_frame_valid(session, frame)) return 0;
    return android_state().orientation;
  }

  inline void NEUI_ABI android_api_set_system_bars_hidden(neui_session_t session,
                                                          neui_widget_t frame, int hidden)
  {
    if (!android_frame_valid(session, frame)) return;
    for (auto& kv : android_state().sessions) kv.second.set_bars = false;
    android_state().sessions[session.session].set_bars = hidden != 0;
    if ((hidden != 0) != android_state().bars_hidden) android_set_bars(hidden != 0);
  }

  inline int NEUI_ABI android_api_system_bars_hidden(neui_session_t session, neui_widget_t frame)
  {
    if (!android_frame_valid(session, frame)) return 0;
    return android_state().bars_hidden ? 1 : 0;
  }

  inline int NEUI_ABI android_api_keyboard_inset(neui_session_t session, neui_widget_t frame)
  {
    for (const AndroidSeams* s : android_seams()) {
      int dp = 0;
      if (s->keyboard_inset && s->keyboard_inset(session, frame, &dp)) return dp > 0 ? dp : 0;
    }
    return 0;
  }

  inline int NEUI_ABI android_api_sdk_int(neui_session_t)
  {
    for (const AndroidSeams* s : android_seams())
      if (s->sdk_int) return s->sdk_int();
    return 0;
  }

  inline const char* NEUI_ABI android_api_document_uri(neui_session_t session, const char* path)
  {
    if (!path || !android_session_valid(session.session)) return nullptr;
    auto it = android_documents().find(path);
    return it == android_documents().end() ? nullptr : it->second.uri.c_str();
  }

  inline int NEUI_ABI android_api_commit_document(neui_session_t session, const char* path)
  {
    if (!path || !android_session_valid(session.session)) return -1;
    auto it = android_documents().find(path);
    if (it == android_documents().end()) return -1;
    bool copied = false;
    return android_write_back(it->second, it->first, true, copied);
  }

  inline neui_android_doc_state_t NEUI_ABI android_api_document_state(neui_session_t session,
                                                                     const char* path)
  {
    if (!path || !android_session_valid(session.session)) return NEUI_ANDROID_DOC_NONE;
    auto it = android_documents().find(path);
    if (it == android_documents().end()) return NEUI_ANDROID_DOC_NONE;
    return static_cast<neui_android_doc_state_t>(it->second.state);
  }

  inline int NEUI_ABI android_api_release_document(neui_session_t session, const char* path)
  {
    if (!path || !android_session_valid(session.session)) return -1;
    return android_unlink_document(path);
  }

  inline neui_android_api_t k_android_api = {
    NEUI_VERSION,
    android_api_set_keep_screen_on,
    android_api_keep_screen_on,
    android_api_orientation,
    android_api_set_supported_orientations,
    android_api_supported_orientations,
    android_api_set_system_bars_hidden,
    android_api_system_bars_hidden,
    android_api_keyboard_inset,
    android_api_sdk_int,
    android_api_document_uri,
    android_api_commit_document,
    android_api_document_state,
    android_api_release_document,
  };

  // ---- The file dialog: MIME types --------------------------------------------------

  // The MIME type Android's document providers report for a file extension
  // (ASCII, case-insensitive; no dot). A fixed table rather than
  // android.webkit.MimeTypeMap, so the mapping is the same on every API level
  // and testable here; null for an extension it does not know.
  inline const char* android_mime_for_extension(const std::string& ext)
  {
    struct E { const char* ext; const char* mime; };
    static const E k[] = {
      { "txt", "text/plain" },        { "text", "text/plain" },     { "log", "text/plain" },
      { "md", "text/markdown" },      { "csv", "text/csv" },        { "tsv", "text/tab-separated-values" },
      { "htm", "text/html" },         { "html", "text/html" },      { "css", "text/css" },
      { "xml", "text/xml" },          { "json", "application/json" }, { "js", "text/javascript" },
      { "rtf", "application/rtf" },   { "pdf", "application/pdf" }, { "zip", "application/zip" },
      { "gz", "application/gzip" },   { "tar", "application/x-tar" },
      { "png", "image/png" },         { "jpg", "image/jpeg" },      { "jpeg", "image/jpeg" },
      { "gif", "image/gif" },         { "webp", "image/webp" },     { "bmp", "image/bmp" },
      { "svg", "image/svg+xml" },     { "heic", "image/heic" },
      { "wav", "audio/x-wav" },       { "mp3", "audio/mpeg" },      { "ogg", "audio/ogg" },
      { "oga", "audio/ogg" },         { "flac", "audio/flac" },     { "aac", "audio/aac" },
      { "m4a", "audio/mp4" },         { "mid", "audio/midi" },      { "midi", "audio/midi" },
      { "mp4", "video/mp4" },         { "webm", "video/webm" },
      { "ttf", "font/ttf" },          { "otf", "font/otf" },
    };
    std::string e;
    for (char c : ext) e += ascii_lower(c);
    for (const E& x : k)
      if (e == x.ext) return x.mime;
    return nullptr;
  }

  // The extension a single pattern names ("*.png" -> "png"), or "" when the
  // pattern is anything else ("*", "*.*", "*.p?g", "notes*", "*.tar.gz" ->
  // "gz" is fine: the last dot wins, as it does for a name).
  inline std::string android_pattern_extension(const std::string& p)
  {
    if (p.size() < 3 || p[0] != '*' || p[1] != '.') return std::string();
    const std::string ext = p.substr(2);
    if (ext.empty() || ext.find_first_of("*?") != std::string::npos) return std::string();
    const size_t dot = ext.rfind('.');
    return dot == std::string::npos ? ext : ext.substr(dot + 1);
  }

  // The document picker filters by MIME type only (Intent.EXTRA_MIME_TYPES),
  // and offers no list of filters to switch between. So the OPEN dialog gets
  // the union of every filter's types - what a desktop user could reach by
  // switching filters - and no restriction at all (an empty list, "*/*") as
  // soon as one filter cannot be expressed as types: "every file", a pattern
  // that is not "*.<ext>", an extension the table does not know. Widening is
  // the safe direction: narrowing would hide documents the client asked to
  // see.
  inline std::vector<std::string> android_filter_mimes(const neui_file_dialog_t* desc)
  {
    std::vector<std::string> out;
    for (const FileFilter& f : parse_filters(desc)) {
      for (const std::string& p : f.patterns) {
        const std::string ext = android_pattern_extension(p);
        const char* mime = ext.empty() ? nullptr : android_mime_for_extension(ext);
        if (!mime) return std::vector<std::string>();
        bool have = false;
        for (const std::string& m : out) if (m == mime) have = true;
        if (!have) out.push_back(mime);
      }
    }
    return out;
  }

  // The SAVE dialog's suggested name (Intent.EXTRA_TITLE): the descriptor's
  // initial name - its leaf, a directory part means nothing to a provider -
  // completed with the default filter's extension (the documented save
  // completion rule, applied up front: the picker has no filter to apply it
  // later), "untitled" when none was given.
  inline std::string android_save_title(const neui_file_dialog_t* desc)
  {
    std::string name = desc && desc->initial_name ? path_leaf(desc->initial_name) : std::string();
    if (name.empty()) name = "untitled";
    const std::vector<FileFilter> filters = parse_filters(desc);
    if (!filters.empty()) name = complete_extension(name, filters[clamp_default_filter(desc, filters)]);
    return name;
  }

  // The type the SAVE dialog creates the document with (Intent.setType): by
  // the extension of the name it suggests; a provider may append the type's
  // extension to a name that lacks one, so an unknown extension gets the
  // neutral application/octet-stream.
  inline std::string android_save_mime(const std::string& title)
  {
    const size_t dot = title.rfind('.');
    if (dot != std::string::npos && dot > 0 && dot + 1 < title.size())
      if (const char* m = android_mime_for_extension(title.substr(dot + 1))) return m;
    return "application/octet-stream";
  }

  // ---- The file dialog: cache names ---------------------------------------------------

  // A document's display name as a file name in the cache: path separators and
  // control characters become '_', "", "." and ".." become `fallback`, and a
  // name longer than 255 bytes (NAME_MAX) is cut in its stem - never inside a
  // UTF-8 sequence - so its extension stays.
  inline std::string android_doc_leaf(const std::string& display, const std::string& fallback = "document")
  {
    std::string s;
    for (char c : display) {
      const unsigned char u = static_cast<unsigned char>(c);
      s += (c == '/' || u < 0x20 || u == 0x7f) ? '_' : c;
    }
    if (s.empty() || s == "." || s == "..") s = fallback;
    constexpr size_t k_max = 255;
    if (s.size() <= k_max) return s;
    std::string ext;
    const size_t dot = s.rfind('.');
    if (dot != std::string::npos && dot > 0 && s.size() - dot <= 32) ext = s.substr(dot);
    size_t keep = k_max - ext.size();
    while (keep > 0 && (static_cast<unsigned char>(s[keep]) & 0xC0) == 0x80) --keep;   // a continuation byte
    return s.substr(0, keep) + ext;
  }

  // Where the n-th document (open / save) or drop is kept: a directory of its
  // own under the app's cache directory, so two documents of one name never
  // collide and the file keeps the document's name.
  inline std::string android_doc_dir(const std::string& cache_dir, uint32_t n)
  {
    return path_join(path_join(cache_dir, "neui-docs"), std::to_string(n));
  }

  inline std::string android_drop_dir(const std::string& cache_dir, uint32_t n)
  {
    return path_join(path_join(cache_dir, "neui-drop"), std::to_string(n));
  }

  // A path as a file:// URI (RFC 8089, percent-encoded like the web host's
  // drop list): what text/uri-list carries for a dropped document.
  inline std::string android_file_uri(const std::string& path)
  {
    static const char* hex = "0123456789ABCDEF";
    std::string uri = "file://";
    for (char ch : path) {
      const unsigned char c = static_cast<unsigned char>(ch);
      const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                         c == '/' || c == '-' || c == '_' || c == '.' || c == '~';
      if (plain) {
        uri += static_cast<char>(c);
      } else {
        uri += '%';
        uri += hex[c >> 4];
        uri += hex[c & 15];
      }
    }
    return uri;
  }

  // The records the UI thread sends carry lists as one string, one entry per
  // line ('\n'); empty lines are dropped.
  inline std::vector<std::string> android_split_lines(const std::string& s)
  {
    std::vector<std::string> out;
    size_t i = 0;
    while (i <= s.size()) {
      size_t e = s.find('\n', i);
      if (e == std::string::npos) e = s.size();
      if (e > i) out.emplace_back(s, i, e - i);
      i = e + 1;
    }
    return out;
  }

  // ---- Drag and drop -----------------------------------------------------------------

  // A dropped document also comes as bytes under its own MIME type (the
  // first of each type) only up to this size; a larger one is available by
  // its path in text/uri-list only. Nothing is read into memory before the
  // drop is accepted.
  constexpr uint64_t k_android_drop_inline_max = 16ull * 1024 * 1024;

  // What a drag from another app offers, as neui formats, from its
  // ClipDescription's MIME types: text as NEUI_MIME_TEXT, HTML as NEUI_MIME_HTML
  // and its text (every HTML clip item has one), and any other type - a
  // document behind a content URI, text/uri-list itself - as text/uri-list (the
  // documents are copied into the cache and listed as file:// URIs) plus the
  // type itself (the first document of each type also comes as its bytes, as on
  // the web). An Intent item (text/vnd.android.intent) is nothing neui can take.
  inline std::vector<std::string> android_drop_formats(const std::vector<std::string>& mimes)
  {
    std::vector<std::string> out;
    auto add = [&](const std::string& m) {
      for (const std::string& o : out) if (o == m) return;
      out.push_back(m);
    };
    for (const std::string& m : mimes) {
      if (m == "text/plain") { add(NEUI_MIME_TEXT); continue; }
      if (m == "text/html") { add(NEUI_MIME_TEXT); add(NEUI_MIME_HTML); continue; }
      if (m == "text/vnd.android.intent" || m.find('/') == std::string::npos) continue;
      add(NEUI_MIME_URI_LIST);
      if (m != NEUI_MIME_URI_LIST && m.find('*') == std::string::npos) add(m);
    }
    return out;
  }

  // An in-app drag (platform_dnd_begin_drag) owns the pointer stream it was
  // started from; what each of that stream's samples does to it.
  enum class AndroidDragStep { Over, Drop, Cancel, Ignore };

  // A touch sample (AMOTION_EVENT_ACTION_*: DOWN 0, UP 1, MOVE 2, CANCEL 3,
  // POINTER_DOWN 5, POINTER_UP 6) of the stream. A new stream's DOWN means its
  // release was lost: the drag ends there, cancelled. A second finger does not
  // end it (single pointer: it is ignored, as in touch_gesture.h).
  inline AndroidDragStep android_drag_touch(int action, bool new_stream)
  {
    switch (action) {
      case 2: return AndroidDragStep::Over;
      case 1: return AndroidDragStep::Drop;
      case 3: return AndroidDragStep::Cancel;
      case 0: return new_stream ? AndroidDragStep::Cancel : AndroidDragStep::Ignore;
      default: return AndroidDragStep::Ignore;
    }
  }

  // A mouse sample (AMOTION_EVENT_ACTION_*, and the buttons held after it as
  // android_mouse_buttons reads them; the drag was started with a button
  // held): ACTION_UP (1), or ACTION_BUTTON_RELEASE (12) of the last held
  // button, is the drop; ACTION_CANCEL (3) cancels; anything else is a move.
  // The button state of a move is not trusted to end it: an injected or
  // trackpad move can report no button while the press goes on.
  inline AndroidDragStep android_drag_mouse(int action, uint32_t buttons_after)
  {
    if (action == 3) return AndroidDragStep::Cancel;
    if (action == 1) return AndroidDragStep::Drop;
    if (action == 12) return buttons_after == 0 ? AndroidDragStep::Drop : AndroidDragStep::Ignore;
    if (action == 11) return AndroidDragStep::Ignore;   // ACTION_BUTTON_PRESS: another button
    return AndroidDragStep::Over;
  }

  // The suggested action from the meta state of the newest sample, by the
  // shared Ctrl / Shift convention (dnd_modifier_suggest.h).
  inline uint32_t android_drag_suggest(uint32_t allowed, uint32_t meta)
  {
    const bool ctrl  = (meta & 0x00007000u) != 0;   // AMETA_CTRL_ON | _LEFT_ON | _RIGHT_ON
    const bool shift = (meta & 0x000000C1u) != 0;   // AMETA_SHIFT_ON | _LEFT_ON | _RIGHT_ON
    return dnd_suggest_action(allowed, ctrl, shift);
  }
}
