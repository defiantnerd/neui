// Tier-1 coverage for hosts/shared/android/ime_android.h and
// clipboard_android.h: the text-input and clipboard decisions of the Android
// platform layer (Stage 5) that need no Session - UTF-16 <-> UTF-8 offsets,
// the IME's view of a widget, the plan that turns an IME state into widget
// edits (checked against a model of the widget, also over random states),
// the epoch rule, the EditorInfo, and the clipboard's text contract. Only the
// emulator shows a keyboard; the rules are pinned here, on every platform.

#include "neui_test.h"

#include "android/clipboard_android.h"
#include "android/ime_android.h"

#include <cstdint>
#include <random>
#include <string>
#include <vector>

using namespace neui_detail;

namespace
{
  std::vector<uint16_t> u16(const char16_t* s)
  {
    std::vector<uint16_t> v;
    for (; *s; ++s) v.push_back(static_cast<uint16_t>(*s));
    return v;
  }

  // A widget state from text with '|' as the caret, '[' ']' as a selection
  // (anchor '[', cursor ']').
  ImeWidgetState ws(const std::string& marked)
  {
    ImeWidgetState w;
    int caret = -1, a = -1, c = -1;
    for (char ch : marked) {
      if (ch == '|') caret = static_cast<int>(w.text.size());
      else if (ch == '[') a = static_cast<int>(w.text.size());
      else if (ch == ']') c = static_cast<int>(w.text.size());
      else w.text.push_back(ch);
    }
    if (caret >= 0) w.cursor = w.anchor = caret;
    if (a >= 0) { w.anchor = a; w.cursor = c; }
    return w;
  }

  ImeView view(const std::string& text, int a, int c, int cs = -1, int ce = -1)
  {
    ImeView v;
    v.text = text; v.sel_anchor = a; v.sel_cursor = c; v.comp_start = cs; v.comp_end = ce;
    return v;
  }

  int count_kind(const std::vector<ImeStep>& p, ImeStepKind k)
  {
    int n = 0;
    for (auto& s : p) if (s.kind == k) ++n;
    return n;
  }

  // The plan applied to the model lands on the target view (as
  // ime_view_lands accepts it) and, when it starts a composition, leaves the
  // widget's state before it as the composition's undo state.
  bool lands(const ImeWidgetState& w, const ImeView& t, bool overlay = true, bool multiline = true)
  {
    const auto plan = ime_plan(w, t, overlay, multiline);
    const ImeWidgetState after = ime_simulate(w, plan, overlay, multiline);
    if (!ime_view_lands(ime_view_of(after), t, overlay)) return false;
    if (overlay && !w.composing && after.composing &&
        (after.pre_text != w.text || after.pre_cursor != w.cursor || after.pre_anchor != w.anchor))
      return false;
    return true;
  }
}

// ---- UTF-16 <-> UTF-8 -------------------------------------------------------------

TEST_CASE("ime_utf16_to_utf8: ASCII, BMP and supplementary characters, with offsets")
{
  // "a" "é" "中" "😀" "b": UTF-16 units 0 1 2 3-4 5, UTF-8 bytes 0 1-2 3-5 6-9 10.
  const auto s = u16(u"a\u00e9\u4e2d\U0001F600b");
  REQUIRE(s.size() == 6u);
  std::string out;
  int offs[] = { 0, 1, 2, 3, 4, 5, 6, -1 };
  ime_utf16_to_utf8(s.data(), static_cast<int>(s.size()), out, offs, 8);
  CHECK(out == "a\xc3\xa9\xe4\xb8\xad\xf0\x9f\x98\x80" "b");
  CHECK(offs[0] == 0);
  CHECK(offs[1] == 1);
  CHECK(offs[2] == 3);
  CHECK(offs[3] == 6);
  CHECK(offs[4] == 6);    // between the halves of the pair: the pair's start
  CHECK(offs[5] == 10);
  CHECK(offs[6] == 11);   // the end
  CHECK(offs[7] == -1);   // "none" stays
}

TEST_CASE("ime_utf16_to_utf8: lone surrogates become U+FFFD, offsets past the end clamp")
{
  const uint16_t s[] = { 0x61, 0xD83D, 0x62, 0xDE00 };   // a, lone high, b, lone low
  std::string out;
  int offs[] = { 1, 2, 4, 99 };
  ime_utf16_to_utf8(s, 4, out, offs, 4);
  CHECK(out == "a\xef\xbf\xbd" "b\xef\xbf\xbd");
  CHECK(offs[0] == 1);
  CHECK(offs[1] == 4);
  CHECK(offs[2] == 8);
  CHECK(offs[3] == 8);
}

TEST_CASE("ime_utf8_to_utf16: the reverse, offsets inside a sequence snap to its start")
{
  const std::string s = "a\xc3\xa9\xe4\xb8\xad\xf0\x9f\x98\x80" "b";
  std::vector<uint16_t> out;
  int offs[] = { 0, 1, 2, 3, 6, 8, 10, 11, -1 };
  ime_utf8_to_utf16(s, out, offs, 9);
  CHECK(out == u16(u"a\u00e9\u4e2d\U0001F600b"));
  CHECK(offs[0] == 0);
  CHECK(offs[1] == 1);
  CHECK(offs[2] == 1);   // inside "é"
  CHECK(offs[3] == 2);
  CHECK(offs[4] == 3);
  CHECK(offs[5] == 3);   // inside the emoji
  CHECK(offs[6] == 5);
  CHECK(offs[7] == 6);
  CHECK(offs[8] == -1);
}

TEST_CASE("ime_utf8_to_utf16: malformed UTF-8 is one U+FFFD per byte")
{
  const std::string s = "a\xff\xc3" "b";   // a stray byte, a truncated lead
  std::vector<uint16_t> out;
  int offs[] = { 4 };
  ime_utf8_to_utf16(s, out, offs, 1);
  CHECK(out.size() == 4u);
  CHECK(out[1] == 0xFFFD);
  CHECK(out[2] == 0xFFFD);
  CHECK(out[3] == 'b');
  CHECK(offs[0] == 4);
}

TEST_CASE("ime UTF-8 -> UTF-16 -> UTF-8 round trip keeps text and character offsets")
{
  const std::string s = "x\xf0\x9f\x98\x80y\xe4\xb8\xadz";
  std::vector<uint16_t> w;
  int offs[] = { 0, 1, 5, 6, 9, 10 };
  const int orig[] = { 0, 1, 5, 6, 9, 10 };
  ime_utf8_to_utf16(s, w, offs, 6);
  std::string back;
  ime_utf16_to_utf8(w.data(), static_cast<int>(w.size()), back, offs, 6);
  CHECK(back == s);
  for (int k = 0; k < 6; ++k) CHECK(offs[k] == orig[k]);
}

// ---- The IME's view ------------------------------------------------------------

TEST_CASE("ime_view_of: the composition sits inside the text, at the caret")
{
  ImeWidgetState w = ws("ab|cd");
  CHECK(ime_view_of(w) == view("abcd", 2, 2));
  w.composing = true;
  w.comp_text = "xyz";
  w.comp_caret = 2;
  CHECK(ime_view_of(w) == view("abxyzcd", 4, 4, 2, 5));
  // A selection the composition replaces is not in the view.
  ImeWidgetState s = ws("a[bc]d");
  s.composing = true;
  s.comp_text = "Q";
  s.comp_caret = 1;
  CHECK(ime_view_of(s) == view("aQd", 2, 2, 1, 2));
}

// ---- Diff ------------------------------------------------------------------------

TEST_CASE("ime_diff: an ambiguous insertion or deletion lands at the caret")
{
  // "a|a" + "a" typed at the caret: insertion at 1, not 2.
  ImeDiff d = ime_diff("aa", "aaa", 2);
  CHECK(d.p == 1);
  CHECK(d.a_end == 1);
  CHECK(d.b_end == 2);
  // "aa|a" Backspace: the second 'a' (index 1) goes.
  d = ime_diff("aaa", "aa", 1);
  CHECK(d.p == 1);
  CHECK(d.a_end == 2);
  CHECK(d.b_end == 1);
  // A replacement is unique.
  d = ime_diff("teh ", "the ", 4);
  CHECK(d.p == 1);
  CHECK(d.a_end == 3);
  CHECK(d.b_end == 3);
  // Equal.
  CHECK(ime_diff("abc", "abc", 1).none());
}

TEST_CASE("ime_diff: never splits a UTF-8 character")
{
  // "é" (C3 A9) -> "è" (C3 A8): the shared lead byte belongs to the edit.
  const ImeDiff d = ime_diff("x\xc3\xa9y", "x\xc3\xa8y", 3);
  CHECK(d.p == 1);
  CHECK(d.a_end == 3);
  CHECK(d.b_end == 3);
  // Two emoji sharing three of four bytes.
  const ImeDiff e = ime_diff("\xf0\x9f\x98\x80", "\xf0\x9f\x98\x81", 4);
  CHECK(e.p == 0);
  CHECK(e.a_end == 4);
  CHECK(e.b_end == 4);
}

// ---- The plan --------------------------------------------------------------------

TEST_CASE("ime_plan: commitText at the caret is typing (KEYCHARs, no caret move)")
{
  const ImeWidgetState w = ws("ab|");
  const auto p = ime_plan(w, view("abc", 3, 3), true);
  REQUIRE(!p.empty());
  CHECK(p[0].kind == ImeStepKind::Chars);
  CHECK(p[0].text == "c");
  CHECK(lands(w, view("abc", 3, 3)));
}

TEST_CASE("ime_plan: one character deleted before the caret is the Backspace key")
{
  const ImeWidgetState w = ws("ab\xf0\x9f\x98\x80|");
  const auto p = ime_plan(w, view("ab", 2, 2), true);
  REQUIRE(!p.empty());
  CHECK(p[0].kind == ImeStepKind::Backspace);
  CHECK(count_kind(p, ImeStepKind::Chars) == 0);
  CHECK(lands(w, view("ab", 2, 2)));
}

TEST_CASE("ime_plan: deleteSurroundingText across a surrogate pair removes the whole character")
{
  // The IME deletes the emoji before the caret and the 'c' after it.
  const ImeWidgetState w = ws("ab\xf0\x9f\x98\x80|cd");
  CHECK(lands(w, view("abd", 2, 2)));
  // Forward delete of one character: the Delete key.
  const ImeWidgetState f = ws("a|\xe4\xb8\xad" "b");
  const auto p = ime_plan(f, view("ab", 1, 1), true);
  REQUIRE(!p.empty());
  CHECK(p[0].kind == ImeStepKind::Delete);
  CHECK(lands(f, view("ab", 1, 1)));
}

TEST_CASE("ime_plan: autocorrect replaces text before the caret")
{
  // deleteSurroundingText(4, 0) + commitText("the ") as one state change.
  const ImeWidgetState w = ws("I said teh |");
  const auto p = ime_plan(w, view("I said the ", 11, 11), true);
  CHECK(count_kind(p, ImeStepKind::SetSel) >= 1);
  CHECK(lands(w, view("I said the ", 11, 11)));
}

TEST_CASE("ime_plan: setSelection only moves the selection")
{
  const ImeWidgetState w = ws("hello|");
  const auto p = ime_plan(w, view("hello", 1, 4), true);
  REQUIRE(p.size() == 1u);
  CHECK(p[0].kind == ImeStepKind::SetSel);
  CHECK(p[0].a == 1);
  CHECK(p[0].b == 4);
}

TEST_CASE("ime_plan: a composition is started, updated and committed through on_composition")
{
  ImeWidgetState w = ws("ab|");
  // setComposingText("k") at the caret.
  auto p = ime_plan(w, view("abk", 3, 3, 2, 3), true);
  REQUIRE(p.size() == 2u);
  CHECK(p[0].kind == ImeStepKind::CompStart);
  CHECK(p[1].kind == ImeStepKind::CompUpdate);
  CHECK(p[1].text == "k");
  CHECK(p[1].a == 1);
  w = ime_simulate(w, p);
  // setComposingText("か"): only the update.
  p = ime_plan(w, view("ab\xe3\x81\x8b", 5, 5, 2, 5), true);
  REQUIRE(p.size() == 1u);
  CHECK(p[0].kind == ImeStepKind::CompUpdate);
  w = ime_simulate(w, p);
  // commitText("家"): replaces the composition; one COMP_RESULT, then END.
  p = ime_plan(w, view("ab\xe5\xae\xb6", 5, 5), true);
  CHECK(count_kind(p, ImeStepKind::CompResult) == 1);
  CHECK(count_kind(p, ImeStepKind::CompEnd) == 1);
  CHECK(count_kind(p, ImeStepKind::Chars) == 0);
  CHECK(count_kind(p, ImeStepKind::SetCommitted) == 0);
  w = ime_simulate(w, p);
  CHECK(w.text == "ab\xe5\xae\xb6");
  CHECK(!w.composing);
}

TEST_CASE("ime_plan: finishComposingText commits the composition as it is")
{
  ImeWidgetState w = ws("x|y");
  w.composing = true;
  w.comp_text = "abc";
  w.comp_caret = 3;
  const auto p = ime_plan(w, view("xabcy", 4, 4), true);
  CHECK(count_kind(p, ImeStepKind::CompResult) == 1);
  for (auto& s : p) if (s.kind == ImeStepKind::CompResult) CHECK(s.text == "abc");
  CHECK(lands(w, view("xabcy", 4, 4)));
}

TEST_CASE("ime_plan: an empty composition finishes without a commit")
{
  ImeWidgetState w = ws("x|");
  w.composing = true;
  const auto p = ime_plan(w, view("x", 1, 1), true);
  CHECK(count_kind(p, ImeStepKind::CompResult) == 0);
  CHECK(count_kind(p, ImeStepKind::CompEnd) == 1);
}

TEST_CASE("ime_plan: a composition replacing a selection")
{
  const ImeWidgetState w = ws("a[bc]d");
  CHECK(lands(w, view("aQd", 2, 2, 1, 2)));
}

TEST_CASE("ime_plan: no overlay (GRID cell): the composing text is committed text")
{
  const ImeWidgetState w = ws("ab|");
  const auto p = ime_plan(w, view("abk", 3, 3, 2, 3), false);
  CHECK(count_kind(p, ImeStepKind::CompStart) == 0);
  CHECK(lands(w, view("abk", 3, 3, 2, 3), false));
}

TEST_CASE("ime_plan: a newline is never a KEYCHAR 10 (Enter in a MULTILINE, a space inside single-line text)")
{
  const ImeWidgetState w = ws("ab|");
  const auto p = ime_plan(w, view("ab\r\ncd", 6, 6), true);
  CHECK(count_kind(p, ImeStepKind::Newline) == 1);
  for (auto& st : p)
    if (st.kind == ImeStepKind::Chars) CHECK(st.text.find_first_of("\r\n") == std::string::npos);
  // A MULTILINE inserts the new line; a single-line field's Enter changes no
  // text, so its result differs from the IME's view (the platform resyncs).
  CHECK(lands(w, view("ab\ncd", 5, 5), true, true));
  CHECK(ime_view_of(ime_simulate(w, ime_plan(w, view("ab\ncd", 5, 5), true, false), true, false)).text == "ab cd");
}

TEST_CASE("ime_plan: in a single-line field only a lone newline is Enter, others are spaces")
{
  const ImeWidgetState w = ws("x|");
  // The IME's Enter key committed as "\n": the field's Enter, no text.
  auto p = ime_plan(w, view("x\n", 2, 2), true, false);
  REQUIRE(p.size() >= 1u);
  CHECK(p[0].kind == ImeStepKind::Newline);
  CHECK(count_kind(p, ImeStepKind::Chars) == 0);
  // "line1\nline2" pasted / picked: typed whole with a space, Enter never pressed mid-text.
  p = ime_plan(w, view("xline1\nline2", 12, 12), true, false);
  CHECK(count_kind(p, ImeStepKind::Newline) == 0);
  CHECK(ime_simulate(w, p, true, false).text == "xline1 line2");
  // A MULTILINE keeps the line break as the Enter key.
  p = ime_plan(w, view("xline1\nline2", 12, 12), true, true);
  CHECK(count_kind(p, ImeStepKind::Newline) == 1);
  CHECK(ime_simulate(w, p, true, true).text == "xline1\nline2");
  // The same for a stale relative commit.
  p = ime_relative_plan(ImeRelKind::Insert, "a\nb", 0, 0, true, false, false);
  CHECK(count_kind(p, ImeStepKind::Newline) == 0);
  p = ime_relative_plan(ImeRelKind::Insert, "\n", 0, 0, true, false, false);
  CHECK(count_kind(p, ImeStepKind::Newline) == 1);
}

TEST_CASE("ime_plan: a composing region over unchanged text starts no composition yet")
{
  // setComposingRegion over a word: the committed text stays whole for a
  // client reading it; the composition starts with the region's first change.
  ImeWidgetState w = ws("one two|");
  auto p = ime_plan(w, view("one two", 7, 7, 4, 7), true);
  CHECK(count_kind(p, ImeStepKind::CompStart) == 0);
  CHECK(count_kind(p, ImeStepKind::SetCommitted) == 0);
  w = ime_simulate(w, p);
  CHECK(w.text == "one two");
  CHECK(ime_view_lands(ime_view_of(w), view("one two", 7, 7, 4, 7), true));
  // The IME replaces the word: now the composition starts, its undo state
  // the text with the old word.
  p = ime_plan(w, view("one 2", 5, 5, 4, 5), true);
  CHECK(count_kind(p, ImeStepKind::CompStart) == 1);
  const ImeWidgetState after = ime_simulate(w, p);
  CHECK(after.pre_text == "one two");
  CHECK(after.pre_cursor == 7);
}

TEST_CASE("ime_view_lands: a composition's caret outside it, or a selection, lands without a restart")
{
  // setComposingText("ab", -1): the IME's caret before the composition.
  const ImeWidgetState w = ws("x|");
  const ImeView want = view("xab", 0, 0, 1, 3);
  const auto p = ime_plan(w, want, true);
  const ImeView got = ime_view_of(ime_simulate(w, p));
  CHECK(got != want);                       // the overlay shows its caret inside
  CHECK(ime_view_lands(got, want, true));   // and that is accepted
  // A selection inside the composition, the caret past it: also accepted.
  CHECK(ime_view_lands(ime_view_of(ime_simulate(w, ime_plan(w, view("xab", 1, 3, 1, 3), true))),
                       view("xab", 1, 3, 1, 3), true));
  // But not other text or another region.
  CHECK(!ime_view_lands(got, view("xac", 0, 0, 1, 3), true));
  CHECK(!ime_view_lands(got, view("xab", 0, 0, 0, 3), true));
  // Each term on its own (everything else equal):
  //  - the caret: text and region agree, the caret is not where the plan clamps it;
  CHECK(!ime_view_lands(view("xab", 1, 1, 1, 3), view("xab", 3, 3, 1, 3), true));
  //  - the region: text and clamped caret agree, the region differs;
  CHECK(!ime_view_lands(view("xab", 2, 2, 2, 3), view("xab", 2, 2, 1, 3), true));
  //  - with an overlay, a composition the IME does not have;
  CHECK(!ime_view_lands(view("xab", 3, 3, 1, 3), view("xab", 3, 3), true));
  //  - a selection that differs while nobody composes.
  CHECK(!ime_view_lands(view("xab", 1, 3), view("xab", 3, 3), true));
  // Without an overlay the region is ignored, the selection is not.
  CHECK(ime_view_lands(view("xab", 3, 3), view("xab", 3, 3, 1, 3), false));
  CHECK(!ime_view_lands(view("xab", 2, 2), view("xab", 3, 3, 1, 3), false));
}

TEST_CASE("ime_plan: random states and edits always land (plain and composing, with and without overlay)")
{
  // Characters of 1, 2, 3 and 4 bytes, a space and a newline.
  const char* chars[] = { "a", "b", "\xc3\xa9", "\xe4\xb8\xad", "\xf0\x9f\x98\x80", " ", "\n" };
  std::mt19937 rng(12345);
  auto rnd = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
  // No newline in a single-line field's text (it cannot hold one).
  auto text_of = [&](int n, bool nl) {
    std::string s;
    for (int i = 0; i < n; ++i) s += chars[rnd(nl ? 7 : 6)];
    return s;
  };
  auto boundary = [&](const std::string& s) {
    std::vector<int> b;
    for (int i = 0; i <= static_cast<int>(s.size()); ++i)
      if (i == static_cast<int>(s.size()) || !ime_is_u8_cont(static_cast<unsigned char>(s[static_cast<size_t>(i)])))
        b.push_back(i);
    return b[static_cast<size_t>(rnd(static_cast<int>(b.size())))];
  };
  int failures = 0, cases = 0, entering = 0;
  for (int iter = 0; iter < 6000; ++iter) {
    const bool multiline = rnd(2) != 0;
    const bool overlay = rnd(2) != 0;
    ImeWidgetState w;
    w.text = text_of(rnd(8), multiline);
    w.cursor = boundary(w.text);
    w.anchor = rnd(3) == 0 ? boundary(w.text) : w.cursor;
    if (overlay && rnd(2)) {   // a widget without an overlay never composes
      w.composing = true;
      w.anchor = w.cursor;
      w.comp_text = text_of(rnd(4), multiline);
      w.comp_caret = boundary(w.comp_text);
    }
    // The target: a random edit of the IME's view (a newline only where the
    // field keeps one), maybe with a composing region and a caret anywhere.
    const ImeView from = ime_view_of(w);
    ImeView t;
    int a = boundary(from.text), b = boundary(from.text);
    if (a > b) std::swap(a, b);
    t.text = from.text.substr(0, static_cast<size_t>(a)) + text_of(rnd(3), multiline) +
             from.text.substr(static_cast<size_t>(b));
    t.sel_cursor = boundary(t.text);
    t.sel_anchor = rnd(3) == 0 ? boundary(t.text) : t.sel_cursor;
    if (rnd(2)) {
      int cs = boundary(t.text), ce = boundary(t.text);
      if (cs > ce) std::swap(cs, ce);
      if (ce > cs) {
        t.comp_start = cs;
        t.comp_end = ce;
        // A composition in a single-line field holds no newline.
        if (!multiline && t.text.substr(static_cast<size_t>(cs), static_cast<size_t>(ce - cs)).find('\n') !=
                              std::string::npos)
          t.comp_start = t.comp_end = -1;
      }
    }
    ++cases;
    if (overlay && !w.composing && t.composing() && t.text != w.text) ++entering;
    if (!lands(w, t, overlay, multiline)) ++failures;
  }
  CHECK(failures == 0);
  CHECK(cases == 6000);
  CHECK(entering > 300);   // entering a composition is well covered
}

TEST_CASE("ime_plan: entering a composition pins the undo state and moves the caret")
{
  // The caret elsewhere than where the composition goes, the text unchanged
  // around it: the plan must still move the committed caret (else the
  // overlay is drawn at the old caret).
  const ImeWidgetState w = ws("ab|cd");
  const ImeView t = view("kabcd", 1, 1, 0, 1);
  const auto p = ime_plan(w, t, true);
  CHECK(lands(w, t));
  // A selection the composition replaces: undo goes back to the selection,
  // anchor and cursor each where they were.
  const ImeWidgetState s = ws("a[bc]d");
  const ImeWidgetState after = ime_simulate(s, ime_plan(s, view("aQd", 2, 2, 1, 2), true));
  CHECK(after.pre_text == "abcd");
  CHECK(after.pre_anchor == 1);
  CHECK(after.pre_cursor == 3);
}

TEST_CASE("ime_relative_plan: a stale character / Backspace applies at today's caret")
{
  // A letter typed while a hardware key moved the caret: it lands at the new caret.
  ImeWidgetState w = ws("abc|");
  auto p = ime_relative_plan(ImeRelKind::Insert, "x", 0, 0, true, false);
  CHECK(ime_simulate(w, p).text == "abcx");
  w = ws("|abc");
  CHECK(ime_simulate(w, p).text == "xabc");
  // A newline in a MULTILINE is the Enter key.
  p = ime_relative_plan(ImeRelKind::Insert, "a\nb", 0, 0, true, false);
  CHECK(count_kind(p, ImeStepKind::Newline) == 1);
  CHECK(ime_simulate(ws("|"), p, true, true).text == "a\nb");
  p = ime_relative_plan(ImeRelKind::Insert, "a\nb", 0, 0, true, false, false);
  CHECK(ime_simulate(ws("|"), p, true, false).text == "a b");   // a single-line field: a space
  // deleteSurroundingText around a caret: Backspace / Delete per character.
  p = ime_relative_plan(ImeRelKind::Delete, {}, 2, 1, true, false);
  CHECK(ime_simulate(ws("ab\xf0\x9f\x98\x80|cd"), p).text == "ad");
  // ... but not around a selection, nor during a composition.
  CHECK(ime_relative_plan(ImeRelKind::Delete, {}, 1, 0, false, false).empty());
  CHECK(ime_relative_plan(ImeRelKind::Insert, "x", 0, 0, true, true).empty());
  CHECK(ime_relative_plan(ImeRelKind::None, "x", 0, 0, true, false).empty());
  p = ime_relative_plan(ImeRelKind::KeyBack, {}, 0, 0, false, false);
  CHECK(ime_simulate(ws("a[bc]"), p).text == "a");
}

// ---- Epochs and changes ------------------------------------------------------------

TEST_CASE("ime_edit_current: only the target widget in the current epoch")
{
  CHECK(ime_edit_current(7, 3, 7, 3));
  CHECK(!ime_edit_current(7, 3, 7, 2));    // made before the text changed under it
  CHECK(!ime_edit_current(7, 3, 8, 3));    // for another widget
  CHECK(!ime_edit_current(0, 3, 0, 3));    // no target
}

TEST_CASE("ime_classify: target, text, selection, nothing")
{
  const ImeView a = view("abc", 3, 3), b = view("abd", 3, 3), c = view("abc", 1, 1);
  CHECK(ime_classify(1, a, 2, a) == ImeChange::Target);
  CHECK(ime_classify(1, a, 0, a) == ImeChange::Target);
  CHECK(ime_classify(1, a, 1, b) == ImeChange::Text);
  CHECK(ime_classify(1, a, 1, c) == ImeChange::Selection);
  CHECK(ime_classify(1, a, 1, a) == ImeChange::None);
  CHECK(ime_classify(0, a, 0, b) == ImeChange::None);
}

// ---- EditorInfo -------------------------------------------------------------------

TEST_CASE("ime_editor_info: single line, multi line, grid cell, read-only, password")
{
  using namespace android_ime;
  // The Java SDK values (android.text.InputType / EditorInfo).
  CHECK(TYPE_CLASS_TEXT == 1u);
  CHECK(TYPE_TEXT_FLAG_MULTI_LINE == 0x20000u);
  CHECK(TYPE_TEXT_FLAG_NO_SUGGESTIONS == 0x80000u);
  CHECK(IME_FLAG_NO_EXTRACT_UI == 0x10000000u);
  CHECK(IME_FLAG_NO_FULLSCREEN == 0x2000000u);
  CHECK(IME_FLAG_NO_ENTER_ACTION == 0x40000000u);

  auto e = ime_editor_info(ImeFieldKind::SingleLine, false, false);
  CHECK(e.input_type == (TYPE_CLASS_TEXT | TYPE_TEXT_FLAG_NO_SUGGESTIONS));
  CHECK((e.ime_options & 0xFFu) == IME_ACTION_DONE);
  CHECK((e.ime_options & IME_FLAG_NO_FULLSCREEN) != 0u);
  CHECK((e.ime_options & IME_FLAG_NO_EXTRACT_UI) != 0u);
  CHECK(e.show_soft);
  e = ime_editor_info(ImeFieldKind::MultiLine, false, false);
  CHECK((e.input_type & TYPE_TEXT_FLAG_MULTI_LINE) != 0u);
  CHECK((e.ime_options & IME_FLAG_NO_ENTER_ACTION) != 0u);
  e = ime_editor_info(ImeFieldKind::GridCell, false, false);
  CHECK((e.input_type & TYPE_TEXT_FLAG_MULTI_LINE) == 0u);
  CHECK(e.show_soft);
  e = ime_editor_info(ImeFieldKind::SingleLine, true, false);
  CHECK(e.input_type == TYPE_NULL);
  CHECK(!e.show_soft);
  e = ime_editor_info(ImeFieldKind::SingleLine, false, true);
  CHECK(e.input_type == (TYPE_CLASS_TEXT | TYPE_TEXT_VARIATION_PASSWORD));
  e = ime_editor_info(ImeFieldKind::None, false, false);
  CHECK(e.input_type == 0u);
  CHECK(!e.show_soft);
}

// ---- Clipboard --------------------------------------------------------------------

TEST_CASE("android clipboard: get_text's contract (bytes with the NUL, size query, none)")
{
  char buf[8];
  CHECK(android_clip_copy_text(nullptr, 0, buf, 8) == 0);
  CHECK(android_clip_copy_text("abc", 3, nullptr, 0) == 4);
  CHECK(android_clip_copy_text("abc", 3, buf, 8) == 4);
  CHECK(std::string(buf) == "abc");
  // Truncated, still NUL-terminated; the return is the full need.
  CHECK(android_clip_copy_text("abcdefghij", 10, buf, 4) == 11);
  CHECK(std::string(buf) == "abc");
  CHECK(android_clip_copy_text("", 0, buf, 8) == 1);
}

TEST_CASE("android clipboard: what goes to ClipData and what stays in-process")
{
  DataItem it;
  it.set_format("text/plain", "bare", 4);
  it.set_format("text/plain;charset=utf-8", "tagged", 6);
  it.set_format("text/html", "<b>x</b>", 8);
  auto o = android_clip_out(it);
  CHECK(o.has_text);
  CHECK(o.text == "tagged");   // the charset-tagged form wins
  CHECK(o.has_html);
  CHECK(o.html == "<b>x</b>");
  CHECK(!o.others);
  it.set_format("application/x-neui-test", "\x01\x02", 2);
  CHECK(android_clip_out(it).others);
  DataItem empty;
  o = android_clip_out(empty);
  CHECK(!o.has_text);
  CHECK(!o.has_html);
}

TEST_CASE("android clipboard: our own clip is recognised by its serial and this process's nonce")
{
  const int64_t nonce = 0x5eed1234abcdLL;
  CHECK(android_clip_is_ours(5, nonce, 5, nonce));
  CHECK(!android_clip_is_ours(5, nonce, 6, nonce));
  CHECK(!android_clip_is_ours(5, nonce, 5, nonce + 1));   // another neui app's serial 5
  CHECK(!android_clip_is_ours(5, nonce, 5, 0));           // a clip with no nonce
  CHECK(!android_clip_is_ours(0, nonce, 0, nonce));       // nothing written yet
  CHECK(!android_clip_is_ours(5, 0, 5, 0));               // no nonce drawn
}
