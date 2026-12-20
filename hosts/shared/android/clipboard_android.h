#pragma once

#include <cstdint>
#include <cstring>
#include <string>

#include "../clipboard_item.h"

// The clipboard decisions of the Android platform layer (hosts/crossplatform/
// platform_android.cpp, Stage 5 of plans/android-host.md) that need no JNI,
// Tier-1 tested in tests/test_ime_android.cpp. Not platform-guarded, no SDK
// header.
//
// The system clipboard is android.content.ClipboardManager, called from the
// neui thread (plans decision 7; it is a binder call, fine off the UI thread).
// A ClipData item carries plain text and, optionally, HTML beside it - that is
// what another app can read from neui and what neui reads from another app.
// Anything else on a neui data item (text/uri-list, a custom MIME) has no
// ClipData form without a ContentProvider (Stage 7): it is kept in-process
// with the serial number and a per-process nonce written into the
// ClipDescription's extras, and comes
// back whole while the system clipboard still holds that clip. A clip another
// app placed, or a newer one of ours, is read as what ClipData carries.
//
// Reads are refused by Android 10+ while the app's window has no input focus
// (ClipboardManager returns null, and logcat says "Denying clipboard access");
// that reads as "empty", which is the honest answer, not an error.

namespace neui_detail
{
  // The two MIMEs a ClipData item carries.
  inline bool android_clip_is_text_mime(const std::string& mime)
  {
    return mime == "text/plain;charset=utf-8" || mime == "text/plain";
  }
  inline bool android_clip_is_html_mime(const std::string& mime) { return mime == "text/html"; }

  // What a neui data item puts on the system clipboard: its plain text (or,
  // with HTML only, nothing - ClipData.newHtmlText needs a text, so the HTML
  // goes with an empty one) and its HTML; `others` = a format with no ClipData
  // form, kept in-process.
  struct AndroidClipOut
  {
    bool        has_text = false, has_html = false, others = false;
    std::string text, html;
  };

  inline AndroidClipOut android_clip_out(const DataItem& item)
  {
    AndroidClipOut o;
    auto take = [&](const char* mime, std::string& to, bool& has) {
      if (has || !item.has_format(mime)) return;
      const int n = item.get_format(mime, nullptr, 0);
      to.resize(static_cast<size_t>(n > 0 ? n : 0));
      if (n > 0) item.get_format(mime, &to[0], n);
      has = true;
    };
    // The charset-tagged form first (it is NEUI_MIME_TEXT), then the bare one.
    take("text/plain;charset=utf-8", o.text, o.has_text);
    take("text/plain", o.text, o.has_text);
    take("text/html", o.html, o.has_html);
    item.for_each_mime([&](const std::string& mime) {
      if (!android_clip_is_text_mime(mime) && !android_clip_is_html_mime(mime)) o.others = true;
    });
    return o;
  }

  // The platform_clipboard_get_text contract (platform.h): bytes needed
  // including the NUL; `buf` null asks for the size; 0 = no text. `text`
  // null = the clipboard has none (or Android refused the read).
  inline int android_clip_copy_text(const char* text, size_t len, char* buf, int buflen)
  {
    if (!text) return 0;
    const int need = static_cast<int>(len) + 1;
    if (!buf || buflen <= 0) return need;
    const int n = static_cast<int>(len) < buflen - 1 ? static_cast<int>(len) : buflen - 1;
    if (n > 0) std::memcpy(buf, text, static_cast<size_t>(n));
    buf[n] = '\0';
    return need;
  }

  // Whether the system clip is the one this process wrote: the serial of its
  // last write AND this process's nonce (a random number drawn once per
  // process), both read back from the clip's ClipDescription extras (0 =
  // none there). The serial alone counts from 1 in every neui app, so two
  // apps would each take the other's clip for their own.
  inline bool android_clip_is_ours(int64_t written_serial, int64_t process_nonce, int64_t clip_serial,
                                   int64_t clip_nonce)
  {
    return written_serial != 0 && process_nonce != 0 && clip_serial == written_serial &&
           clip_nonce == process_nonce;
  }

} // namespace neui_detail
