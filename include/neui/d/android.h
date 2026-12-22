#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "api.h"
#include "events.h"

#ifdef __cplusplus
extern "C" {
#endif

// Android host specialities: the parts of the platform with no portable
// equivalent - keeping the screen on, which way the app may turn, hiding the
// system bars, and the documents behind the paths that NEUI_API_NOTIFY's file
// dialogs hand out (plans/android-host.md, Stage 7).
//
// Exposed ONLY by neui.host.crossplatform built for Android (on
// hosts/crossplatform/platform_android.cpp). Every other host returns NULL
// from get_interface, which is how a client feature-detects it:
//
//   neui_android_api_t* an = (neui_android_api_t*)api->get_interface(sess, NEUI_API_ANDROID);
//   if (an) an->set_keep_screen_on(sess, 1);   // NULL everywhere else
//
// Never handed out inert: every method is implemented, and a call that cannot
// be answered says so in its RETURN VALUE (documented per method).
//
// NOT here, deliberately: the system-bar / cutout insets and the font scale
// are portable and already in NEUI_API_METRICS (safe_area_insets, ui_scale);
// keyboard_inset() below is the soft keyboard's part of safe_area_insets'
// bottom on its own, which a client cannot tell from the navigation bar there.
//
// Threading: the neui thread only (the thread that runs main()), like the rest
// of neui. Calls that change a window post the change to Android's UI thread
// and return at once; a getter reads back what was SET (the request), and
// says so where Android's own state can lag behind it.
#define NEUI_API_ANDROID "com.defiantnerd.neui.extension.android/0"

// ---------------------------------------------------------------------------
// Enumerations and bit flags. Explicitly numbered: they cross an ABI boundary.
// Do NOT renumber; bind a new value to the next unused integer.

// Screen orientation. Bit positions, so one enum serves orientation() - which
// returns exactly one of them - and set_supported_orientations(), which takes
// an OR. "Portrait" is the display taller than wide, whatever the device's
// natural orientation (a tablet's natural one is landscape); REVERSE_* is the
// same shape turned by 180 degrees.
typedef enum neui_android_orientation {
  NEUI_ANDROID_ORIENTATION_UNKNOWN           = 0,
  NEUI_ANDROID_ORIENTATION_PORTRAIT          = 1 << 0,
  NEUI_ANDROID_ORIENTATION_LANDSCAPE         = 1 << 1,
  NEUI_ANDROID_ORIENTATION_REVERSE_PORTRAIT  = 1 << 2,
  NEUI_ANDROID_ORIENTATION_REVERSE_LANDSCAPE = 1 << 3,
} neui_android_orientation_t;

enum {
  NEUI_ANDROID_ORIENTATION_ALL_PORTRAIT  = NEUI_ANDROID_ORIENTATION_PORTRAIT |
                                           NEUI_ANDROID_ORIENTATION_REVERSE_PORTRAIT,
  NEUI_ANDROID_ORIENTATION_ALL_LANDSCAPE = NEUI_ANDROID_ORIENTATION_LANDSCAPE |
                                           NEUI_ANDROID_ORIENTATION_REVERSE_LANDSCAPE,
  NEUI_ANDROID_ORIENTATION_ALL           = NEUI_ANDROID_ORIENTATION_ALL_PORTRAIT |
                                           NEUI_ANDROID_ORIENTATION_ALL_LANDSCAPE,
};

// What a write-back of a document path did (document_state()).
typedef enum neui_android_doc_state {
  NEUI_ANDROID_DOC_NONE     = -1,  // not a path a file dialog handed out
  NEUI_ANDROID_DOC_CLEAN    = 0,   // nothing written back since it was handed out
  NEUI_ANDROID_DOC_WRITTEN  = 1,   // the last write-back reached the document
  NEUI_ANDROID_DOC_FAILED   = 2,   // the last write-back failed (see the log)
} neui_android_doc_state_t;

// What moved, in neui_event_android_env_t::changed. One event with a bitmask:
// these change independently and rarely, and a client re-reads only the ones
// it cares about.
enum {
  NEUI_ANDROID_ENV_KEYBOARD    = 1 << 0,  // keyboard_inset() changed
  NEUI_ANDROID_ENV_ORIENTATION = 1 << 1,  // orientation() changed
  NEUI_ANDROID_ENV_DOCUMENT    = 1 << 2,  // a document write-back finished (document_state())
};

// ---------------------------------------------------------------------------

// Frame-scoped calls take an APPWINDOW / PLUGWINDOW / DIALOG widget and are
// no-ops (or return the "unknown" value) for anything else. They work before
// the frame is shown: what they set belongs to the Activity's window, not to
// the frame's own (which exists only from show()). Session-scoped
// calls take the session only.
typedef struct neui_android_api {
  uint32_t neui_version;

  // ---- Screen ---------------------------------------------------------------

  // Keep the screen on while the app is visible (WindowManager.LayoutParams
  // FLAG_KEEP_SCREEN_ON on the Activity's window, also on an Activity instance
  // the system recreates). REFCOUNTED per session: two components can hold it
  // without one's release cancelling the other's, and a session's holds are
  // dropped when the session is destroyed - a session that goes away never
  // leaves the screen on. The flag only ever acts while the app is visible;
  // Android drops it with the window.
  void (NEUI_ABI *set_keep_screen_on)(neui_session_t session, int on);
  // This session's hold (1 / 0), not the process-wide flag.
  int  (NEUI_ABI *keep_screen_on)(neui_session_t session);

  // The display's current orientation: exactly one NEUI_ANDROID_ORIENTATION_*
  // value, _UNKNOWN before the platform has reported the display (a frame not
  // shown yet gets the display's answer like any other). Process-wide: every
  // frame of the app is on the same display. NEUI_ANDROID_ENV_ORIENTATION
  // says when it changed (also for a turn by 180 degrees, which changes no
  // size and sends no RESIZE).
  neui_android_orientation_t (NEUI_ABI *orientation)(neui_session_t session,
                                                     neui_widget_t frame);

  // Restrict which orientations the app turns to (an OR of
  // NEUI_ANDROID_ORIENTATION_*; Activity.setRequestedOrientation).
  // NEUI_ANDROID_ORIENTATION_ALL (or 0) lifts the restriction: the system
  // decides (the user's rotation lock applies). A combination Android has no
  // value for (PORTRAIT | LANDSCAPE, three of the four) is widened to "any",
  // and supported_orientations() then returns ALL - it returns what was
  // APPLIED, so a client can tell. Process-wide (one Activity), the last
  // call wins; the restriction a session set is lifted when it is destroyed.
  // Android may ignore it on a large screen or in multi-window (API 36's
  // compatibility rules), which no getter here can report.
  void     (NEUI_ABI *set_supported_orientations)(neui_session_t session,
                                                  neui_widget_t frame,
                                                  uint32_t mask);
  uint32_t (NEUI_ABI *supported_orientations)(neui_session_t session,
                                              neui_widget_t frame);

  // Hide the status and navigation bars (immersive: a swipe from an edge
  // shows them for a moment). The frame is drawn under the bars anyway, so
  // its surface keeps its size; what changes are the insets: the client
  // origin moves up to where the status bar was (a RESIZE with the taller
  // content area) and NEUI_API_METRICS::safe_area_insets reports the bars as
  // gone (METRICS_CHANGED). The cutout stays in the insets. The first time an
  // app hides the bars Android shows its own one-time "viewing full screen"
  // notice. Process-wide (the Activity's window); a session's request is
  // undone when it is destroyed. system_bars_hidden() returns what was
  // requested.
  void (NEUI_ABI *set_system_bars_hidden)(neui_session_t session,
                                          neui_widget_t frame, int hidden);
  int  (NEUI_ABI *system_bars_hidden)(neui_session_t session,
                                      neui_widget_t frame);

  // How much of the frame's bottom edge the soft keyboard covers, in logical
  // px (dp), or 0 when no keyboard is up - its part of safe_area_insets'
  // bottom on its own. The APPWINDOW only: a DIALOG's window is panned by
  // the system, so 0 there. NEUI_ANDROID_ENV_KEYBOARD says when it changed.
  int (NEUI_ABI *keyboard_inset)(neui_session_t session, neui_widget_t frame);

  // Build.VERSION.SDK_INT of the running system (29 or more).
  int (NEUI_ABI *sdk_int)(neui_session_t session);

  // ---- Documents (NEUI_API_NOTIFY::open_file / save_file) -------------------
  //
  // On Android the file dialogs are the system's document picker (the Storage
  // Access Framework): what the user picks is a document behind a content://
  // URI, not a file. To keep the portable contract - the callback gets a path
  // the client reads or writes with fopen - the host copies an opened
  // document into the app's cache directory (<cache>/neui-docs/<n>/<name>,
  // the document's own display name) and hands out that path, and a save
  // hands out a path in a fresh directory there, the document already created
  // (empty) by the picker.
  //
  // Every such path stays LINKED to its document until release_document() or
  // the end of the process. THE WRITE-BACK RULE: when the client closes a
  // descriptor it opened for writing (fclose / close), or renames another
  // file onto the path (a write to a temporary file, then rename), the host
  // compares the file with what the document was last known to hold - its
  // length, then a hash of its bytes (not the mtime: a rewrite of the same
  // length within the file system's timestamp granularity would keep it) -
  // and only when they differ copies the file to the document, at the next
  // turn of its loop. So "open, edit, save to the same path" reaches the
  // document as it would on a desktop, and a file opened "r+", read and
  // closed writes nothing. That needs no call, but the copy runs after the
  // client's code has returned to the loop, and its outcome is only in
  // document_state() (and NEUI_ANDROID_ENV_DOCUMENT); a client that wants it
  // at once calls commit_document().
  //
  // STALLS: the comparison reads the whole file, and the copy writes it to
  // the provider, on the neui thread - a large document or a slow provider (a
  // cloud drive) holds the loop for that long; nothing bounds a write-back
  // made while the app runs. Write-backs still pending when main() returns
  // are done before the process exits under a 3 s budget: no copy is started
  // after it, and a running copy gives up between 64 KiB chunks once it is
  // spent (logged; the document keeps what it had, or the part written so far
  // if the provider does not roll back). The budget is NOT a hard bound: a
  // provider that blocks inside opening the document or inside one write
  // holds the exit for as long as it blocks.
  //
  // The cache files are the app's own: the system may delete them under
  // storage pressure while the app is stopped, and the host clears
  // <cache>/neui-docs when the process starts. A path does not outlive the
  // process; the URI does, until the device restarts (no persistable grant is
  // taken).

  // The content:// URI of the document a file-dialog path stands for, or
  // NULL for any other path (also one released with release_document).
  // Host-owned storage, valid until that path is released, else until the
  // process ends.
  const char* (NEUI_ABI *document_uri)(neui_session_t session, const char* path);

  // Copy `path` to its document now, on the calling thread (a slow document
  // provider - a cloud drive - can take a while), whether or not it changed. Returns 1 when it reached
  // the document, 0 when the copy failed (the document is read-only or
  // gone, the provider refused, the file cannot be read), -1 when `path` is
  // not a file-dialog path.
  int (NEUI_ABI *commit_document)(neui_session_t session, const char* path);

  // The outcome of the newest write-back of `path`: NEUI_ANDROID_DOC_*.
  // A close that left the bytes as they were writes nothing and leaves the
  // state as it was.
  neui_android_doc_state_t (NEUI_ABI *document_state)(neui_session_t session,
                                                      const char* path);

  // Let go of a file-dialog path. The file is compared with the document
  // now - also right after the client's fclose, before the host has heard of
  // it - and written back when they differ (the rule above); then the link,
  // the watch and the cache copy (its directory) go, and document_uri() of
  // the path returns NULL (a pointer it returned before dangles). Returns -1
  // when `path` is not a file-dialog path, 1 when it was released (the
  // document holds the file's bytes), 0 when that write-back FAILED: then
  // nothing is released - the link, the file and its bytes stay, so the
  // client can retry (release_document, commit_document) or keep the file.
  // A path whose file the client deleted (or a saved path it never wrote) is
  // released with no write-back - the document keeps what it holds - and
  // returns 1.
  // A client that keeps many documents over a long session releases the ones
  // it is done with; otherwise all of it lasts until the process ends.
  int (NEUI_ABI *release_document)(neui_session_t session, const char* path);

  // Append new methods at the end (vtable-append evolution rule).
} neui_android_api_t;

#ifdef __cplusplus
}
#endif
