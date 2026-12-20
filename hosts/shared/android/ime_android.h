#pragma once

#include <cstdint>
#include <string>
#include <vector>

// The text-input decisions of the Android platform layer (hosts/crossplatform/
// platform_android.cpp, Stage 5 of plans/android-host.md) that need no Session
// and no JNI, kept here so they are Tier-1 tested on every platform
// (tests/test_ime_android.cpp). Like input_android.h this header is not
// platform-guarded and includes no SDK header.
//
// The model. An input method (IME) talks to an InputConnection on the UI
// thread and expects every read to see its own edits at once - it commits a
// letter and asks for the text before the cursor in the next breath. The UI
// thread never waits on the neui thread, so the Java side keeps a MIRROR of
// the focused text widget (org.neui.NeuiInputConnection: an Editable that
// Android's own BaseInputConnection edits), and every IME edit is posted to
// the neui thread as the mirror's new STATE - text, selection, composing
// region - stamped with the epoch it was made in. The neui thread turns that
// state into edits of the widget (ime_plan), applies them, and compares: when
// the widget ends up where the IME thinks it is, nothing more happens; when it
// does not (a read-only widget, a client that filtered a character, a newline
// a single-line field refuses), and whenever the text or selection changes
// from the neui side (hardware typing, set_text, undo, paste, a tap that moves
// the caret, focus moving to another widget), the neui thread starts a new
// epoch and publishes its view; the mirror adopts it and the IME is told
// (restartInput / updateSelection). An edit stamped with an older epoch, or
// for another widget, was made against text that is no longer there and is
// dropped (ime_edit_current).
//
// Units. neui's text widgets keep UTF-8 and byte offsets (text_edit.h);
// Android's offsets count UTF-16 code units. ime_utf16_to_utf8 and
// ime_utf8_to_utf16 convert a string and a set of offsets in one pass - the
// one place this happens. An offset between the two halves of a surrogate
// pair, or inside a UTF-8 sequence, snaps to the start of that character; a
// lone surrogate (deleteSurroundingTextInCodeUnits can leave one) and a
// malformed UTF-8 byte become U+FFFD.
//
// Composition. neui's INPUTBOX / MULTILINE draw a composition as an overlay
// at the caret (WidgetData::on_composition): the committed text does not
// contain it until COMP_RESULT, and COMP_RESULT pushes ONE undo entry against
// the state saved at COMP_START. The IME's view of the same field has the
// composition inside the text, as its composing region. ime_view_of builds
// that view from a widget's state; ime_plan goes the other way. A widget with
// no overlay (the GRID's in-place cell editor) takes the composing text as
// plain edits.

namespace neui_detail
{
  // ---- UTF-16 <-> UTF-8, with offsets ----------------------------------------------

  inline bool ime_is_u8_cont(unsigned char c) { return (c & 0xC0) == 0x80; }

  inline void ime_append_utf8(std::string& out, uint32_t cp)
  {
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }

  // `s` (`n` UTF-16 code units) as UTF-8 into `out`, and each of the `count`
  // offsets in `offs` (UTF-16 units into `s`) as the byte offset of the same
  // place in `out`. An offset below 0 stays as it is (-1 = "none"), one past
  // the end becomes out.size(), one between the halves of a pair the pair's
  // start.
  inline void ime_utf16_to_utf8(const uint16_t* s, int n, std::string& out, int* offs, int count)
  {
    out.clear();
    if (n < 0) n = 0;
    out.reserve(static_cast<size_t>(n));
    std::vector<int> map(static_cast<size_t>(n) + 1, 0);   // u16 index -> u8 offset
    int i = 0;
    while (i < n) {
      const int start8 = static_cast<int>(out.size());
      const uint32_t c = s[i];
      uint32_t cp = c;
      int used = 1;
      if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
        cp = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
        used = 2;
      } else if (c >= 0xD800 && c <= 0xDFFF) {
        cp = 0xFFFD;   // a lone surrogate
      }
      map[static_cast<size_t>(i)] = start8;
      if (used == 2) map[static_cast<size_t>(i) + 1] = start8;   // inside the pair: its start
      ime_append_utf8(out, cp);
      i += used;
    }
    map[static_cast<size_t>(n)] = static_cast<int>(out.size());
    for (int k = 0; k < count; ++k) {
      int o = offs[k];
      if (o < 0) continue;
      if (o > n) o = n;
      offs[k] = map[static_cast<size_t>(o)];
    }
  }

  // The reverse: `s` (UTF-8) as UTF-16 into `out`, offsets (bytes into `s`)
  // as UTF-16 units. An offset inside a UTF-8 sequence counts from that
  // character's start; a malformed byte is one U+FFFD.
  inline void ime_utf8_to_utf16(const std::string& s, std::vector<uint16_t>& out, int* offs, int count)
  {
    out.clear();
    const int n = static_cast<int>(s.size());
    out.reserve(s.size());
    std::vector<int> map(static_cast<size_t>(n) + 1, 0);
    int i = 0;
    while (i < n) {
      const unsigned char b = static_cast<unsigned char>(s[static_cast<size_t>(i)]);
      int len = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 0;
      uint32_t cp = 0xFFFD;
      if (len == 0 || i + len > n) {
        len = 1;
      } else {
        cp = len == 1 ? b : (b & (0x7Fu >> len));
        bool ok = true;
        for (int k = 1; k < len; ++k) {
          const unsigned char c = static_cast<unsigned char>(s[static_cast<size_t>(i + k)]);
          if (!ime_is_u8_cont(c)) { ok = false; break; }
          cp = (cp << 6) | (c & 0x3Fu);
        }
        if (!ok || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { len = 1; cp = 0xFFFD; }
      }
      const int start16 = static_cast<int>(out.size());
      for (int k = 0; k < len; ++k) map[static_cast<size_t>(i + k)] = start16;
      if (cp >= 0x10000) {
        cp -= 0x10000;
        out.push_back(static_cast<uint16_t>(0xD800 + (cp >> 10)));
        out.push_back(static_cast<uint16_t>(0xDC00 + (cp & 0x3FF)));
      } else {
        out.push_back(static_cast<uint16_t>(cp));
      }
      i += len;
    }
    map[static_cast<size_t>(n)] = static_cast<int>(out.size());
    for (int k = 0; k < count; ++k) {
      int o = offs[k];
      if (o < 0) continue;
      if (o > n) o = n;
      offs[k] = map[static_cast<size_t>(o)];
    }
  }

  // ---- The IME's view of a text widget ------------------------------------------

  // What the IME sees: the text with the composition inside it, the
  // selection (anchor = the fixed end, cursor = the moving end; Android's
  // selection start / end), the composing region (-1 = none). Bytes.
  struct ImeView
  {
    std::string text;
    int sel_anchor = 0, sel_cursor = 0;
    int comp_start = -1, comp_end = -1;

    bool composing() const { return comp_start >= 0 && comp_end >= comp_start; }
    bool operator==(const ImeView& o) const
    {
      return text == o.text && sel_anchor == o.sel_anchor && sel_cursor == o.sel_cursor &&
             comp_start == o.comp_start && comp_end == o.comp_end;
    }
    bool operator!=(const ImeView& o) const { return !(*this == o); }
  };

  // A text widget's editing state, as INPUTBOX / MULTILINE / the GRID cell
  // editor keep it: committed text, cursor + anchor (bytes), and the overlay
  // composition (drawn at the caret, replacing the selection when it commits).
  struct ImeWidgetState
  {
    std::string text;
    int  cursor = 0, anchor = 0;
    bool composing = false;
    std::string comp_text;
    int  comp_caret = 0;   // bytes into comp_text
    // The composition's undo state (what COMP_RESULT's one undo entry goes
    // back to). Only ime_simulate keeps it, so the tests pin it.
    std::string pre_text;
    int  pre_cursor = 0, pre_anchor = 0;
  };

  inline int ime_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

  inline ImeView ime_view_of(const ImeWidgetState& w)
  {
    ImeView v;
    const int n = static_cast<int>(w.text.size());
    const int c = ime_clamp(w.cursor, 0, n), a = ime_clamp(w.anchor, 0, n);
    if (!w.composing) {
      v.text = w.text;
      v.sel_anchor = a;
      v.sel_cursor = c;
      return v;
    }
    const int lo = c < a ? c : a, hi = c < a ? a : c;
    v.text.reserve(w.text.size() + w.comp_text.size());
    v.text.append(w.text, 0, static_cast<size_t>(lo));
    v.text.append(w.comp_text);
    v.text.append(w.text, static_cast<size_t>(hi), std::string::npos);
    v.comp_start = lo;
    v.comp_end   = lo + static_cast<int>(w.comp_text.size());
    v.sel_anchor = v.sel_cursor = lo + ime_clamp(w.comp_caret, 0, static_cast<int>(w.comp_text.size()));
    return v;
  }

  // Snaps a byte offset back to the start of its UTF-8 character.
  inline int ime_cp_floor(const std::string& s, int o)
  {
    o = ime_clamp(o, 0, static_cast<int>(s.size()));
    while (o > 0 && o < static_cast<int>(s.size()) && ime_is_u8_cont(static_cast<unsigned char>(s[static_cast<size_t>(o)])))
      --o;
    return o;
  }

  // ---- Diff ------------------------------------------------------------------------

  // The edit that turns `a` into `b`: bytes [p, a_end) of `a` replaced by
  // bytes [p, b_end) of `b`, on character boundaries. Where the change is
  // ambiguous (typing "a" into "a|a"), the place is taken from `b_caret` -
  // the caret after the edit - so an insertion lands before it and a deletion
  // at it, as typing and Backspace / Delete put it.
  struct ImeDiff
  {
    int p = 0, a_end = 0, b_end = 0;
    bool none() const { return a_end == p && b_end == p; }
  };

  inline ImeDiff ime_diff(const std::string& a, const std::string& b, int b_caret)
  {
    const int la = static_cast<int>(a.size()), lb = static_cast<int>(b.size());
    const int m = la < lb ? la : lb;
    int pmax = 0;
    while (pmax < m && a[static_cast<size_t>(pmax)] == b[static_cast<size_t>(pmax)]) ++pmax;
    int smax = 0;
    while (smax < m && a[static_cast<size_t>(la - 1 - smax)] == b[static_cast<size_t>(lb - 1 - smax)]) ++smax;
    ImeDiff d;
    if (pmax == la && la == lb) { d.p = d.a_end = d.b_end = la; return d; }   // equal
    int p, s;
    if (pmax + smax >= m) {
      // A pure insertion or deletion that can slide: p in [m - smax, pmax].
      const int lo = m - smax, hi = pmax;
      const int pref = lb >= la ? b_caret - (lb - la) : b_caret;
      p = ime_clamp(pref, lo, hi);
      s = m - p;
    } else {
      p = pmax;
      s = smax;
    }
    // Character boundaries: the region may only grow.
    while (p > 0 && ((p < la && ime_is_u8_cont(static_cast<unsigned char>(a[static_cast<size_t>(p)]))) ||
                     (p < lb && ime_is_u8_cont(static_cast<unsigned char>(b[static_cast<size_t>(p)])))))
      --p;
    if (s > la - p) s = la - p;
    if (s > lb - p) s = lb - p;
    while (s > 0 && ((la - s < la && ime_is_u8_cont(static_cast<unsigned char>(a[static_cast<size_t>(la - s)]))) ||
                     (lb - s < lb && ime_is_u8_cont(static_cast<unsigned char>(b[static_cast<size_t>(lb - s)])))))
      --s;
    d.p = p;
    d.a_end = la - s;
    d.b_end = lb - s;
    return d;
  }

  // ---- The plan: an IME state as edits of a neui text widget ----------------------

  enum class ImeStepKind
  {
    SetSel,          // anchor = a, cursor = b in the committed text (a caret move: breaks an undo run)
    Chars,           // `text` typed at the caret, replacing the selection (one KEYCHAR per character)
    Newline,         // the Enter key: a MULTILINE inserts '\n', other fields do their own Enter
    Backspace,       // the Backspace key: the selection, else one character before the caret
    Delete,          // the Delete key: the selection, else one character after the caret
    SetCommitted,    // committed text := `text`, caret (collapsed) = a; no undo entry, no event
    CompStart,       // on_composition(COMP_START)
    SetPreState,     // the composition's undo state := `text`, cursor b, anchor a (set after CompStart)
    CompUpdate,      // on_composition(COMP_UPDATE, text, caret a)
    CompResult,      // on_composition(COMP_RESULT, text)
    CompEnd,         // on_composition(COMP_END)
  };

  struct ImeStep
  {
    ImeStepKind kind;
    std::string text;
    int a = 0, b = 0;
  };

  // Characters as steps: runs of KEYCHARs, '\r' dropped. A '\n' in a
  // MULTILINE is the Enter key (a new line). In a single-line field only a
  // commit that is exactly "\n" is the field's Enter (the IME's Enter key);
  // a newline inside longer text ("line1\nline2" pasted or picked from a
  // suggestion) is a space, as a single-line EditText makes it - pressing
  // Enter halfway through would fire the field's action mid-text.
  inline void ime_push_chars(std::vector<ImeStep>& out, const std::string& ins, bool multiline = true)
  {
    if (!multiline && ins == "\n") { out.push_back({ ImeStepKind::Newline, {}, 0, 0 }); return; }
    std::string run;
    for (char ch : ins) {
      if (ch == '\r') continue;
      if (ch == '\n' && !multiline) { run.push_back(' '); continue; }
      if (ch == '\n') {
        if (!run.empty()) { out.push_back({ ImeStepKind::Chars, run, 0, 0 }); run.clear(); }
        out.push_back({ ImeStepKind::Newline, {}, 0, 0 });
      } else {
        run.push_back(ch);
      }
    }
    if (!run.empty()) out.push_back({ ImeStepKind::Chars, run, 0, 0 });
  }

  // `target`: the IME's new state. `overlay`: the widget draws a composition
  // (on_composition answered COMP_START); without it the composing region is
  // committed text from the start. `multiline`: see ime_push_chars - never a
  // raw KEYCHAR 10, '\r' dropped. The composition's caret
  // is kept inside it and collapsed (the overlay can show no other): an IME
  // that puts it elsewhere lands as ime_view_lands accepts.
  inline std::vector<ImeStep> ime_plan(const ImeWidgetState& w, const ImeView& target_in, bool overlay,
                                       bool multiline = true)
  {
    std::vector<ImeStep> out;
    ImeView target = target_in;
    const int nt = static_cast<int>(target.text.size());
    target.sel_anchor = ime_cp_floor(target.text, target.sel_anchor);
    target.sel_cursor = ime_cp_floor(target.text, target.sel_cursor);
    if (target.composing()) {
      target.comp_start = ime_cp_floor(target.text, ime_clamp(target.comp_start, 0, nt));
      target.comp_end   = ime_cp_floor(target.text, ime_clamp(target.comp_end, target.comp_start, nt));
      if (target.comp_end == target.comp_start) target.comp_start = target.comp_end = -1;
    }
    const bool want_comp = overlay && target.composing();

    // Committed text typed through the keys: [p, a_end) of `w.text` replaced
    // by `ins`, the caret where the edit leaves it.
    auto typed_edit = [&](const std::string& from, int from_lo, int from_hi, const std::string& to,
                          int to_caret) {
      const ImeDiff d = ime_diff(from, to, to_caret);
      if (d.none()) return;
      const std::string ins = to.substr(static_cast<size_t>(d.p), static_cast<size_t>(d.b_end - d.p));
      const int del_lo = d.p, del_hi = d.a_end;
      const bool collapsed = from_lo == from_hi;
      if (ins.empty() && collapsed && del_hi == from_lo && del_lo == ime_cp_floor(from, del_hi - 1) &&
          del_hi > 0) {
        out.push_back({ ImeStepKind::Backspace, {}, 0, 0 });
        return;
      }
      if (ins.empty() && collapsed && del_lo == from_lo && del_hi > del_lo) {
        // One character after the caret: the Delete key.
        int next = del_lo + 1;
        while (next < static_cast<int>(from.size()) &&
               ime_is_u8_cont(static_cast<unsigned char>(from[static_cast<size_t>(next)])))
          ++next;
        if (next == del_hi) { out.push_back({ ImeStepKind::Delete, {}, 0, 0 }); return; }
      }
      if (del_lo != from_lo || del_hi != from_hi) out.push_back({ ImeStepKind::SetSel, {}, del_lo, del_hi });
      if (ins.empty()) {
        out.push_back({ ImeStepKind::Backspace, {}, 0, 0 });
        return;
      }
      ime_push_chars(out, ins, multiline);
    };

    const int wn = static_cast<int>(w.text.size());
    const int wc = ime_clamp(w.cursor, 0, wn), wa = ime_clamp(w.anchor, 0, wn);
    const int wlo = wc < wa ? wc : wa, whi = wc < wa ? wa : wc;

    // A composing region marked over text already there (setComposingRegion
    // over a word): nothing visible changes yet, so no composition starts -
    // the committed text stays whole for a client reading it. It starts with
    // the IME's first change of that region.
    const bool region_only = !w.composing && want_comp && target.text == w.text;
    if ((!w.composing && !want_comp) || region_only) {
      // Plain edit: typed, then the selection the IME asked for.
      typed_edit(w.text, wlo, whi, target.text, target.sel_cursor);
      out.push_back({ ImeStepKind::SetSel, {}, target.sel_anchor, target.sel_cursor });
      return out;
    }

    if (want_comp) {
      // The committed part of the target, the composition, the caret inside it.
      std::string committed;
      committed.reserve(target.text.size());
      committed.append(target.text, 0, static_cast<size_t>(target.comp_start));
      committed.append(target.text, static_cast<size_t>(target.comp_end), std::string::npos);
      const std::string comp = target.text.substr(static_cast<size_t>(target.comp_start),
                                                  static_cast<size_t>(target.comp_end - target.comp_start));
      const int caret = ime_clamp(target.sel_cursor - target.comp_start, 0, static_cast<int>(comp.size()));
      if (!w.composing) {
        // Entering a composition. The committed text is set directly (no undo
        // entry of its own) and the composition's undo state is the widget's
        // state before all of it, so the commit is ONE undo unit - also when
        // the composition replaces a selection or takes over a word already
        // in the text (setComposingRegion).
        const bool touch = committed != w.text || wlo != target.comp_start || whi != target.comp_start;
        if (touch) out.push_back({ ImeStepKind::SetCommitted, committed, target.comp_start, 0 });
        out.push_back({ ImeStepKind::CompStart, {}, 0, 0 });
        if (touch) out.push_back({ ImeStepKind::SetPreState, w.text, wa, wc });
      } else if (committed != w.text || wlo != target.comp_start || whi != target.comp_start) {
        // The committed text around a running composition changed (or it
        // moved): set directly; the undo state from its start stays.
        out.push_back({ ImeStepKind::SetCommitted, committed, target.comp_start, 0 });
      }
      out.push_back({ ImeStepKind::CompUpdate, comp, caret, 0 });
      return out;
    }

    // Composing -> no composition (committed, finished, or no overlay any
    // more): the result is what the target has where the committed text
    // does not, committed through COMP_RESULT - one undo entry, back to the
    // state from before the composition.
    const ImeDiff d = ime_diff(w.text, target.text, target.sel_cursor);
    const std::string result = target.text.substr(static_cast<size_t>(d.p),
                                                  static_cast<size_t>(d.b_end - d.p));
    if (d.none()) {
      out.push_back({ ImeStepKind::CompEnd, {}, 0, 0 });   // nothing to commit (an empty composition)
    } else {
      if (d.a_end != d.p || wlo != d.p || whi != d.p) {
        std::string base = w.text;
        base.erase(static_cast<size_t>(d.p), static_cast<size_t>(d.a_end - d.p));
        out.push_back({ ImeStepKind::SetCommitted, base, d.p, 0 });
      }
      out.push_back({ ImeStepKind::CompResult, result, 0, 0 });
      out.push_back({ ImeStepKind::CompEnd, {}, 0, 0 });
    }
    out.push_back({ ImeStepKind::SetSel, {}, target.sel_anchor, target.sel_cursor });
    return out;
  }

  // The widget semantics the plan is written against (INPUTBOX's /
  // MULTILINE's on_keychar / on_keydown / on_composition, without history),
  // for the tests: the state a plan leaves, with the composition's undo state
  // (pre_*). `multiline`: the Enter key inserts '\n' (else it changes nothing).
  inline ImeWidgetState ime_simulate(ImeWidgetState w, const std::vector<ImeStep>& plan,
                                     bool overlay = true, bool multiline = true)
  {
    auto lo = [&]() { return w.cursor < w.anchor ? w.cursor : w.anchor; };
    auto hi = [&]() { return w.cursor < w.anchor ? w.anchor : w.cursor; };
    auto erase_sel = [&]() {
      const int l = lo(), h = hi();
      w.text.erase(static_cast<size_t>(l), static_cast<size_t>(h - l));
      w.cursor = w.anchor = l;
    };
    for (const ImeStep& s : plan) {
      switch (s.kind) {
        case ImeStepKind::SetSel:
          w.anchor = ime_clamp(s.a, 0, static_cast<int>(w.text.size()));
          w.cursor = ime_clamp(s.b, 0, static_cast<int>(w.text.size()));
          break;
        case ImeStepKind::Chars:
          for (char ch : s.text) {
            if (static_cast<unsigned char>(ch) < 0x20) continue;   // control characters are refused
            if (lo() != hi()) erase_sel();
            w.text.insert(static_cast<size_t>(w.cursor), 1, ch);
            w.anchor = ++w.cursor;
          }
          break;
        case ImeStepKind::Newline:
          if (!multiline) break;   // a single-line field's own Enter: no text change
          erase_sel();
          w.text.insert(static_cast<size_t>(w.cursor), 1, '\n');
          w.anchor = ++w.cursor;
          break;
        case ImeStepKind::Backspace:
          if (lo() != hi()) { erase_sel(); break; }
          if (w.cursor > 0) {
            const int p = ime_cp_floor(w.text, w.cursor - 1);
            w.text.erase(static_cast<size_t>(p), static_cast<size_t>(w.cursor - p));
            w.cursor = w.anchor = p;
          }
          break;
        case ImeStepKind::Delete:
          if (lo() != hi()) { erase_sel(); break; }
          if (w.cursor < static_cast<int>(w.text.size())) {
            int n = w.cursor + 1;
            while (n < static_cast<int>(w.text.size()) &&
                   ime_is_u8_cont(static_cast<unsigned char>(w.text[static_cast<size_t>(n)])))
              ++n;
            w.text.erase(static_cast<size_t>(w.cursor), static_cast<size_t>(n - w.cursor));
          }
          break;
        case ImeStepKind::SetCommitted:
          w.text = s.text;
          w.cursor = w.anchor = ime_clamp(s.a, 0, static_cast<int>(w.text.size()));
          break;
        case ImeStepKind::CompStart:
          if (overlay) {
            w.composing = true; w.comp_text.clear(); w.comp_caret = 0;
            w.pre_text = w.text; w.pre_cursor = w.cursor; w.pre_anchor = w.anchor;
          }
          break;
        case ImeStepKind::SetPreState:
          w.pre_text = s.text; w.pre_cursor = s.b; w.pre_anchor = s.a;
          break;
        case ImeStepKind::CompUpdate:
          w.comp_text = s.text;
          w.comp_caret = s.a;
          break;
        case ImeStepKind::CompResult:
          erase_sel();
          w.text.insert(static_cast<size_t>(w.cursor), s.text);
          w.cursor += static_cast<int>(s.text.size());
          w.anchor = w.cursor;
          w.comp_text.clear();
          w.comp_caret = 0;
          break;
        case ImeStepKind::CompEnd:
          w.composing = false;
          w.comp_text.clear();
          w.comp_caret = 0;
          break;
      }
    }
    return w;
  }

  // ---- Did the edit land? ------------------------------------------------------------

  // Whether the widget's view after a plan (`got`) is what the IME has
  // (`want`), as far as the widget can show it. Without an overlay (the GRID
  // cell editor) a composing region is not shown at all. With one, the
  // composition's caret is inside it and collapsed (the overlay draws no
  // other): an IME caret outside the region, or a selection, counts as
  // landed when the text and region agree and the caret is where the plan
  // clamped it - the IME keeps its own caret and is not restarted mid-
  // composition. A region marked over unchanged text (no composition yet,
  // see ime_plan) lands when text and selection agree.
  inline bool ime_view_lands(const ImeView& got, const ImeView& want, bool overlay)
  {
    if (got.text != want.text) return false;
    if (!overlay || !want.composing())
      return got.sel_anchor == want.sel_anchor && got.sel_cursor == want.sel_cursor &&
             (!overlay || !got.composing());
    if (!got.composing())
      return got.sel_anchor == want.sel_anchor && got.sel_cursor == want.sel_cursor;
    if (got.comp_start != want.comp_start || got.comp_end != want.comp_end) return false;
    const int caret = ime_clamp(want.sel_cursor, want.comp_start, want.comp_end);
    return got.sel_anchor == caret && got.sel_cursor == caret;
  }

  // ---- A stale edit that is relative to the caret ---------------------------------

  // An IME edit made in an older epoch is dropped (ime_edit_current) - with
  // one exception: an edit that only says "here, at the caret" - characters
  // committed with no composition (a letter typed), Backspace / Delete from
  // the IME, deleteSurroundingText around a caret - means the same thing
  // after the text changed under it, so it is applied where the caret is now
  // rather than lost (typing on a hardware keyboard and a soft one at once,
  // or a hardware key the IME passes on while it commits the next letter).
  // The mirror is resynced afterwards as for any change from the neui side.
  enum class ImeRelKind { None = 0, Insert = 1, Delete = 2, KeyBack = 3, KeyDelete = 4 };

  // Steps for a relative edit on a widget whose selection is `collapsed` (a
  // Delete of characters around a caret needs one) and that is not
  // composing; empty = not applicable (dropped).
  inline std::vector<ImeStep> ime_relative_plan(ImeRelKind kind, const std::string& text, int before,
                                                int after, bool collapsed, bool composing,
                                                bool multiline = true)
  {
    std::vector<ImeStep> out;
    if (composing) return out;
    switch (kind) {
      case ImeRelKind::Insert:
        ime_push_chars(out, text, multiline);
        break;
      case ImeRelKind::Delete:
        if (!collapsed || before < 0 || after < 0) break;
        for (int k = 0; k < before; ++k) out.push_back({ ImeStepKind::Backspace, {}, 0, 0 });
        for (int k = 0; k < after; ++k) out.push_back({ ImeStepKind::Delete, {}, 0, 0 });
        break;
      case ImeRelKind::KeyBack:   out.push_back({ ImeStepKind::Backspace, {}, 0, 0 }); break;
      case ImeRelKind::KeyDelete: out.push_back({ ImeStepKind::Delete, {}, 0, 0 }); break;
      case ImeRelKind::None:      break;
    }
    return out;
  }

  // ---- Epochs ----------------------------------------------------------------------

  // An IME edit is applied only to the widget and the epoch it was made in.
  inline bool ime_edit_current(uint32_t target_widget, uint32_t epoch, uint32_t edit_widget,
                               uint32_t edit_epoch)
  {
    return target_widget != 0 && target_widget == edit_widget && epoch == edit_epoch;
  }

  // What a change seen from the neui side asks of the IME.
  enum class ImeChange
  {
    None,        // nothing the IME sees
    Target,      // another widget (or none): a new epoch, restartInput
    Text,        // the text changed (typing, set_text, undo, paste): new epoch, restartInput
    Selection,   // only the selection / composing region: new epoch, updateSelection
  };

  inline ImeChange ime_classify(uint32_t old_widget, const ImeView& old_view, uint32_t new_widget,
                                const ImeView& new_view)
  {
    if (old_widget != new_widget) return ImeChange::Target;
    if (new_widget == 0) return ImeChange::None;
    if (old_view.text != new_view.text) return ImeChange::Text;
    if (old_view != new_view) return ImeChange::Selection;
    return ImeChange::None;
  }

  // ---- EditorInfo --------------------------------------------------------------------

  // android.text.InputType and android.view.inputmethod.EditorInfo constants
  // (Java SDK values; there is no NDK header to check them against, so the
  // tests pin them).
  namespace android_ime
  {
    constexpr uint32_t TYPE_NULL                       = 0x00000000;
    constexpr uint32_t TYPE_CLASS_TEXT                 = 0x00000001;
    constexpr uint32_t TYPE_TEXT_FLAG_MULTI_LINE       = 0x00020000;
    constexpr uint32_t TYPE_TEXT_FLAG_NO_SUGGESTIONS   = 0x00080000;
    constexpr uint32_t TYPE_TEXT_VARIATION_PASSWORD    = 0x00000080;
    constexpr uint32_t IME_ACTION_DONE                 = 0x00000006;
    constexpr uint32_t IME_FLAG_NO_EXTRACT_UI          = 0x10000000;
    constexpr uint32_t IME_FLAG_NO_FULLSCREEN          = 0x02000000;
    constexpr uint32_t IME_FLAG_NO_ENTER_ACTION        = 0x40000000;
  }

  enum class ImeFieldKind { None = 0, SingleLine = 1, MultiLine = 2, GridCell = 3 };

  struct ImeEditorInfo
  {
    uint32_t input_type  = 0;
    uint32_t ime_options = 0;
    bool     show_soft   = false;   // a touch on it may bring up the soft keyboard
  };

  // The EditorInfo a focused text widget gets. Suggestions are off unless a
  // widget asks for them (none can yet): the IME's autocorrect deletes text
  // it remembers rather than text it reads back (Stage 0), which the epoch
  // rule makes safe but not pleasant. The IME never goes full screen and has
  // no extract UI (in landscape it would cover the app with its own copy of
  // the field). Enter: a new line in a MULTILINE (no action key), the
  // widget's own Enter elsewhere (the action key, labelled "Done"). Read-only:
  // TYPE_NULL (keys only, no soft keyboard).
  inline ImeEditorInfo ime_editor_info(ImeFieldKind kind, bool readonly, bool password)
  {
    using namespace android_ime;
    ImeEditorInfo e;
    if (kind == ImeFieldKind::None) return e;
    e.ime_options = IME_FLAG_NO_EXTRACT_UI | IME_FLAG_NO_FULLSCREEN;
    if (readonly) {
      e.input_type = TYPE_NULL;
      e.ime_options |= IME_FLAG_NO_ENTER_ACTION;
      return e;
    }
    e.show_soft  = true;
    e.input_type = TYPE_CLASS_TEXT | TYPE_TEXT_FLAG_NO_SUGGESTIONS;
    if (kind == ImeFieldKind::MultiLine) {
      e.input_type  |= TYPE_TEXT_FLAG_MULTI_LINE;
      e.ime_options |= IME_FLAG_NO_ENTER_ACTION;
    } else {
      e.ime_options |= IME_ACTION_DONE;
      if (password) e.input_type = TYPE_CLASS_TEXT | TYPE_TEXT_VARIATION_PASSWORD;
    }
    return e;
  }

} // namespace neui_detail
