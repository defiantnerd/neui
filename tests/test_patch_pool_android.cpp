// Tier-1 coverage for hosts/shared/android/patch_pool_android.h: the patch-node
// bookkeeping of the HWUI backend's partial repaint (plans/android-host.md,
// Stage 6). The emulator shows the pixels; the rules are pinned here, on every
// platform, against a pixel-grid model: base + live patches, composited in slot
// order, must equal a full repaint after every frame of a random sequence.

#include "neui_test.h"

#include "android/patch_pool_android.h"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

using namespace neui_detail;

namespace
{
  bool same(const DamageRect& a, const DamageRect& b)
  {
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
  }

  // Exhaustive reference for patch_rect_covered: every pixel of r in some cover rect.
  bool covered_by_pixels(const DamageRect& r, const std::vector<DamageRect>& cover)
  {
    for (int y = r.y; y < r.y + r.h; ++y)
      for (int x = r.x; x < r.x + r.w; ++x) {
        bool in = false;
        for (const auto& c : cover)
          if (x >= c.x && x < c.x + c.w && y >= c.y && y < c.y + c.h) { in = true; break; }
        if (!in) return false;
      }
    return true;
  }
}

// ---- Rect alignment -----------------------------------------------------------

TEST_CASE("patch_device_rect: whole logical px at a fractional density round outward")
{
  DamageRect r;
  // 10..30 x 4..9 logical at 2.625: 26.25..78.75 -> 26..79, 10.5..34.125 -> 10..35.
  REQUIRE(patch_device_rect(10, 4, 20, 9, 2.625f, 1080, 2400, r));
  CHECK(same(r, { 26, 10, 53, 25 }));
  // Integer density: exact.
  REQUIRE(patch_device_rect(10, 4, 20, 9, 2.0f, 1080, 2400, r));
  CHECK(same(r, { 20, 8, 40, 18 }));
  // Every device pixel the logical rect touches is inside, none it does not touch.
  for (float s : { 1.0f, 1.5f, 2.625f, 2.75f, 3.5f }) {
    for (int x = 0; x < 7; ++x) {
      REQUIRE(patch_device_rect(static_cast<float>(x), 3.0f, 5.0f, 2.0f, s, 4000, 4000, r));
      const double lx0 = x * static_cast<double>(s), lx1 = (x + 5) * static_cast<double>(s);
      CHECK(r.x <= lx0 && r.x + 1 > lx0);                 // first pixel touched
      CHECK(r.x + r.w >= lx1 && r.x + r.w - 1 < lx1);     // last pixel touched
    }
  }
}

TEST_CASE("patch_device_rect: clipped to the surface, nothing left = false")
{
  DamageRect r;
  REQUIRE(patch_device_rect(-4, -4, 20, 20, 2.0f, 100, 100, r));
  CHECK(same(r, { 0, 0, 32, 32 }));
  REQUIRE(patch_device_rect(45, 45, 20, 20, 2.0f, 100, 100, r));
  CHECK(same(r, { 90, 90, 10, 10 }));
  CHECK_FALSE(patch_device_rect(60, 0, 10, 10, 2.0f, 100, 100, r));   // right of it
  CHECK_FALSE(patch_device_rect(0, -20, 10, 10, 2.0f, 100, 100, r));  // above it
  CHECK_FALSE(patch_device_rect(0, 0, 0, 10, 2.0f, 100, 100, r));     // empty
  CHECK_FALSE(patch_device_rect(0, 0, -1, 10, 2.0f, 100, 100, r));
  const float nan = std::numeric_limits<float>::quiet_NaN();
  CHECK_FALSE(patch_device_rect(nan, 0, 10, 10, 2.0f, 100, 100, r));
  CHECK_FALSE(patch_device_rect(0, 0, std::numeric_limits<float>::infinity(), 10, 2.0f, 100, 100, r));
  // A bad scale counts as 1.
  REQUIRE(patch_device_rect(1, 2, 3, 4, nan, 100, 100, r));
  CHECK(same(r, { 1, 2, 3, 4 }));
  REQUIRE(patch_device_rect(1, 2, 3, 4, 0.0f, 100, 100, r));
  CHECK(same(r, { 1, 2, 3, 4 }));
}

TEST_CASE("patch_device_rects: off-surface rects are left out")
{
  const float d[] = { 0, 0, 10, 10,   500, 500, 10, 10,   20, 0, 5, 5 };
  auto v = patch_device_rects(d, 3, 2.0f, 100, 100);
  REQUIRE_EQ(v.size(), static_cast<size_t>(2));
  CHECK(same(v[0], { 0, 0, 20, 20 }));
  CHECK(same(v[1], { 40, 0, 10, 10 }));
  CHECK(patch_device_rects(nullptr, 3, 2.0f, 100, 100).empty());
  CHECK(patch_device_rects(d, 0, 2.0f, 100, 100).empty());
}

// ---- Coverage / overlap ---------------------------------------------------------

TEST_CASE("patch_rect_covered: agrees with a per-pixel check")
{
  std::mt19937 rng(7);
  std::uniform_int_distribution<int> pos(0, 20), size(0, 12), count(0, 4);
  int covered = 0;
  for (int i = 0; i < 4000; ++i) {
    DamageRect r{ pos(rng), pos(rng), size(rng) + 1, size(rng) + 1 };
    std::vector<DamageRect> cover;
    const int n = count(rng);
    for (int k = 0; k < n; ++k) cover.push_back({ pos(rng), pos(rng), size(rng), size(rng) });
    // Bias towards covering: sometimes a cover that contains r, split in two.
    if (i % 5 == 0) {
      const int cut = r.y + r.h / 2;
      cover.push_back({ r.x - 1, r.y, r.w + 1, cut - r.y });
      cover.push_back({ r.x, cut, r.w + 2, r.y + r.h - cut });
    }
    const bool want = covered_by_pixels(r, cover);
    covered += want ? 1 : 0;
    if (patch_rect_covered(r, cover) != want) {
      CHECK(false);
      break;
    }
  }
  CHECK(covered > 500);   // the case mix really exercises both answers
  CHECK(patch_rect_covered({ 0, 0, 0, 5 }, {}));   // an empty rect is covered
  CHECK_FALSE(patch_rect_covered({ 0, 0, 1, 1 }, {}));
}

TEST_CASE("patch_rects_overlap: a shared pixel, not a shared edge")
{
  CHECK(patch_rects_overlap({ { 0, 0, 10, 10 } }, { { 9, 9, 5, 5 } }));
  CHECK_FALSE(patch_rects_overlap({ { 0, 0, 10, 10 } }, { { 10, 0, 5, 5 } }));
  CHECK_FALSE(patch_rects_overlap({ { 0, 0, 10, 10 } }, { { 0, 10, 5, 5 } }));
  CHECK(patch_rects_overlap({ { 50, 50, 1, 1 }, { 0, 0, 10, 10 } }, { { 5, 5, 1, 1 } }));
  CHECK_FALSE(patch_rects_overlap({}, { { 5, 5, 1, 1 } }));
}

// ---- The pool -------------------------------------------------------------------

TEST_CASE("PatchPool: no base, no partial frame")
{
  PatchPool p(4);
  PatchPool::Plan plan;
  CHECK_EQ(p.plan({ { 0, 0, 10, 10 } }, 100, 100, plan), PatchPool::refuse_no_base);
  p.base_recorded();
  CHECK_EQ(p.plan({ { 0, 0, 10, 10 } }, 100, 100, plan), PatchPool::plan_ok);
  p.lost();
  CHECK_EQ(p.plan({ { 0, 0, 10, 10 } }, 100, 100, plan), PatchPool::refuse_no_base);
  // Zero slots = partial frames off, also after a full frame.
  PatchPool off(0);
  off.base_recorded();
  CHECK_FALSE(off.ready());
  CHECK_EQ(off.plan({ { 0, 0, 10, 10 } }, 100, 100, plan), PatchPool::refuse_no_base);
  // Clamped to the Java side's node count.
  PatchPool big(1000);
  CHECK_EQ(big.slots(), k_patch_slots_max);
  PatchPool neg(-3);
  CHECK_EQ(neg.slots(), 0);
}

TEST_CASE("PatchPool: the same region again reuses its slot (the covered patch goes)")
{
  PatchPool p(4);
  p.base_recorded();
  PatchPool::Plan plan;
  for (int i = 0; i < 50; ++i) {
    REQUIRE_EQ(p.plan({ { 10, 10, 20, 20 } }, 100, 100, plan), PatchPool::plan_ok);
    CHECK_EQ(plan.slot, 0);
    CHECK_EQ(plan.empty_mask, 0u);   // the slot it reuses is re-recorded, not emptied
    p.commit(plan);
    CHECK_EQ(p.live_count(), 1);
  }
  // A larger patch covering it empties slot 0 and takes it.
  REQUIRE_EQ(p.plan({ { 0, 0, 40, 40 } }, 100, 100, plan), PatchPool::plan_ok);
  CHECK_EQ(plan.slot, 0);
  p.commit(plan);
  // A smaller one inside goes ABOVE it (it overlaps, does not cover).
  REQUIRE_EQ(p.plan({ { 10, 10, 5, 5 } }, 100, 100, plan), PatchPool::plan_ok);
  CHECK_EQ(plan.slot, 1);
  p.commit(plan);
  CHECK_EQ(p.live_count(), 2);
  // One covering both empties both and takes the lowest.
  REQUIRE_EQ(p.plan({ { 0, 0, 50, 50 } }, 100, 100, plan), PatchPool::plan_ok);
  CHECK_EQ(plan.slot, 0);
  CHECK_EQ(plan.empty_mask, 2u);
  p.commit(plan);
  CHECK_EQ(p.live_count(), 1);
}

TEST_CASE("PatchPool: disjoint patches fill the pool, then a full frame")
{
  PatchPool p(3);
  p.base_recorded();
  PatchPool::Plan plan;
  for (int i = 0; i < 3; ++i) {
    REQUIRE_EQ(p.plan({ { i * 10, 0, 5, 5 } }, 1000, 1000, plan), PatchPool::plan_ok);
    CHECK_EQ(plan.slot, i);
    p.commit(plan);
  }
  CHECK_EQ(p.plan({ { 50, 0, 5, 5 } }, 1000, 1000, plan), PatchPool::refuse_pool_full);
  // ... but a region covering an existing patch still fits (its slot frees).
  CHECK_EQ(p.plan({ { 10, 0, 5, 5 } }, 1000, 1000, plan), PatchPool::plan_ok);
  CHECK_EQ(plan.slot, 1);
  p.base_recorded();
  CHECK_EQ(p.live_count(), 0);
  CHECK_EQ(p.plan({ { 50, 0, 5, 5 } }, 1000, 1000, plan), PatchPool::plan_ok);
  CHECK_EQ(plan.slot, 0);
}

TEST_CASE("PatchPool: a patch overlapping the top one needs a slot above it")
{
  PatchPool p(3);
  p.base_recorded();
  PatchPool::Plan plan;
  p.plan({ { 0, 0, 10, 10 } }, 100, 100, plan);  p.commit(plan);   // slot 0
  p.plan({ { 20, 0, 10, 10 } }, 100, 100, plan); p.commit(plan);   // slot 1
  p.plan({ { 40, 0, 10, 10 } }, 100, 100, plan); p.commit(plan);   // slot 2
  // Overlaps slot 2 without covering it: nothing above 2 is free.
  CHECK_EQ(p.plan({ { 45, 5, 10, 10 } }, 100, 100, plan), PatchPool::refuse_pool_full);
  // Overlaps slot 0 only: slot 1 / 2 are taken, still nothing free above 0.
  CHECK_EQ(p.plan({ { 5, 5, 10, 10 } }, 100, 100, plan), PatchPool::refuse_pool_full);
}

TEST_CASE("PatchPool: live patches past the overdraw bound force a full frame")
{
  PatchPool p(8);
  CHECK_EQ(p.max_overdraw(), k_patch_max_overdraw);
  p.set_max_overdraw(0.5);
  p.set_max_overdraw(-1.0);   // ignored
  CHECK_EQ(p.max_overdraw(), 0.5);
  p.base_recorded();
  PatchPool::Plan plan;
  // 100 x 100 surface, bound 50 % = 5000 px of patches that stay live
  // besides the new one: five 20 x 40 patches (4000 px) fit, each placed
  // while the others stayed under it; then 6 x 800 = 4800 still fits, a
  // seventh (5600 besides it) does not.
  for (int i = 0; i < 6; ++i) {
    REQUIRE_EQ(p.plan({ { (i % 4) * 25, (i / 4) * 50, 20, 40 } }, 100, 100, plan), PatchPool::plan_ok);
    p.commit(plan);
  }
  CHECK_EQ(p.live_area(), static_cast<int64_t>(4800));
  CHECK_EQ(p.plan({ { 50, 50, 20, 40 } }, 100, 100, plan), PatchPool::plan_ok);   // 4800 besides it
  p.commit(plan);
  CHECK_EQ(p.plan({ { 75, 50, 20, 40 } }, 100, 100, plan), PatchPool::refuse_overdraw);   // 5600
  // A patch replacing (covering) two of them leaves 4000 besides it.
  CHECK_EQ(p.plan({ { 0, 0, 45, 40 } }, 100, 100, plan), PatchPool::plan_ok);
  // A single patch larger than the bound is fine on its own (the host sends
  // a frame whose damage covers most of the surface as a full one) ...
  p.base_recorded();
  REQUIRE_EQ(p.plan({ { 0, 0, 100, 59 } }, 100, 100, plan), PatchPool::plan_ok);
  p.commit(plan);
  // ... but what does not cover it must then go full.
  CHECK_EQ(p.plan({ { 0, 70, 10, 10 } }, 100, 100, plan), PatchPool::refuse_overdraw);
  CHECK_EQ(p.plan({ { 0, 0, 100, 60 } }, 100, 100, plan), PatchPool::plan_ok);
}

TEST_CASE("PatchPool: live patches that replay more than the bound force a full frame")
{
  PatchPool p(8);
  CHECK_EQ(p.max_cost(), k_patch_max_cost);
  p.set_max_cost(0.5);
  p.set_max_cost(0.0);   // ignored
  CHECK_EQ(p.max_cost(), 0.5);
  p.base_recorded(1000);   // base replays 1000
  PatchPool::Plan plan;
  // Disjoint patches of 200 each: the live ones may replay up to 500.
  for (int i = 0; i < 3; ++i) {
    REQUIRE_EQ(p.plan({ { i * 10, 0, 5, 5 } }, 1000, 1000, plan), PatchPool::plan_ok);
    p.commit(plan, 200);
  }
  CHECK_EQ(p.live_cost(), static_cast<int64_t>(600));
  CHECK_EQ(p.plan({ { 50, 0, 5, 5 } }, 1000, 1000, plan), PatchPool::refuse_cost);
  // Replacing (covering) one of them leaves 400 live besides it: fine.
  CHECK_EQ(p.plan({ { 10, 0, 5, 5 } }, 1000, 1000, plan), PatchPool::plan_ok);
  // A full frame resets it; no base cost known = no bound.
  p.base_recorded();
  for (int i = 0; i < 6; ++i) {
    REQUIRE_EQ(p.plan({ { i * 10, 0, 5, 5 } }, 1000, 1000, plan), PatchPool::plan_ok);
    p.commit(plan, 10000);
  }
}

TEST_CASE("PatchPool: damage entirely off the surface is a partial frame with no patch")
{
  PatchPool p(2);
  p.base_recorded();
  PatchPool::Plan plan;
  CHECK_EQ(p.plan({}, 100, 100, plan), PatchPool::plan_ok);
  CHECK_EQ(plan.slot, -1);
  p.commit(plan);
  CHECK_EQ(p.live_count(), 0);
}

// ---- The model ---------------------------------------------------------------------
//
// A W x H grid of "pixels". `truth` is what a full repaint shows. A frame
// changes truth only inside its damage (or everywhere, for a full frame), as the
// host's partial repaint does. The renderer side keeps base + K patch nodes;
// the screen is base with every live patch drawn over it in slot order, each
// only inside its own rects. After every frame screen == truth.
//
// Events beyond plain frames: the content lost (a frame recorded but not
// presented, a new surface) - the backend then calls lost() and the next frame
// is full; and a frame whose patch WAS recorded into its node but is then not
// presented - the node already holds it, the pool is not told (commit not
// called), lost() is: the model checks that this, too, ends in a full frame.

namespace
{
  struct Model
  {
    int W, H;
    std::vector<int> truth, base;
    struct Node { bool has = false; std::vector<DamageRect> rects; std::vector<int> px; };
    std::vector<Node> nodes;

    Model(int w, int h, int k) : W(w), H(h), truth(w * h, 0), base(w * h, 0), nodes(k) {}

    bool inside(const std::vector<DamageRect>& rs, int x, int y) const
    {
      for (const auto& r : rs)
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return true;
      return false;
    }

    std::vector<int> screen() const
    {
      std::vector<int> s = base;
      for (const auto& n : nodes) {
        if (!n.has) continue;
        for (int y = 0; y < H; ++y)
          for (int x = 0; x < W; ++x)
            if (inside(n.rects, x, y)) s[y * W + x] = n.px[y * W + x];
      }
      return s;
    }
  };
}

static int run_model(uint32_t seed, int K, int W, int H, int frames, int& partial_out,
                     int& full_out, int& refused_out)
{
  std::mt19937 rng(seed);
  Model m(W, H, K);
  PatchPool pool(K);
  int next_value = 1;
  int failures = 0;
  partial_out = full_out = refused_out = 0;
  auto full_frame = [&]() {
    for (auto& v : m.truth) v = next_value++;
    m.base = m.truth;
    for (auto& n : m.nodes) n = Model::Node{};
    pool.base_recorded(1000);
    ++full_out;
  };
  full_frame();
  std::uniform_int_distribution<int> pct(0, 99);
  std::vector<DamageRect> prev;
  for (int f = 0; f < frames; ++f) {
    const int ev = pct(rng);
    if (ev < 3) { full_frame(); continue; }
    if (ev < 6) { pool.lost(); continue; }   // content lost (new surface, ...)
    // Damage: 1-4 rects, often small (a widget), sometimes at an edge,
    // sometimes repeating the previous one (an animating knob).
    std::vector<DamageRect> rects;
    if (!prev.empty() && pct(rng) < 35) {
      rects = prev;
    } else {
      const int n = 1 + pct(rng) % 4;
      for (int k = 0; k < n; ++k) {
        int w = 1 + pct(rng) % (W / 3), h = 1 + pct(rng) % (H / 3);
        int x = pct(rng) % W - 2, y = pct(rng) % H - 2;
        if (pct(rng) < 15) x = W - w;   // right edge
        if (pct(rng) < 15) y = 0;       // top edge
        DamageRect r;
        // Through the same clip the backend applies (scale 1).
        if (patch_device_rect(static_cast<float>(x), static_cast<float>(y),
                              static_cast<float>(w), static_cast<float>(h), 1.0f, W, H, r))
          rects.push_back(r);
      }
    }
    prev = rects;
    // The scene changes inside the damage only.
    const int v = next_value++;
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x)
        if (m.inside(rects, x, y)) m.truth[y * W + x] = v * 31 + x + y * 7;
    PatchPool::Plan plan;
    if (pool.plan(rects, W, H, plan) != PatchPool::plan_ok) {
      ++refused_out;
      full_frame();   // the host paints a full frame of the same state
      // (full_frame re-randomises truth: also a valid "state", and it keeps
      // the pixels distinct so a stale one is always caught)
    } else {
      // Record: the node gets the damage, the covered nodes are emptied.
      if (plan.slot >= 0) {
        for (int i = 0; i < K; ++i)
          if (plan.empty_mask & (1u << i)) m.nodes[static_cast<size_t>(i)] = Model::Node{};
        Model::Node& n = m.nodes[static_cast<size_t>(plan.slot)];
        n.has = true;
        n.rects = plan.rects;
        n.px = m.truth;   // only the pixels inside rects are ever read
      }
      const bool presented = pct(rng) >= 4;   // ~4 %: recorded but dropped
      if (presented) { pool.commit(plan, pct(rng) * 3); ++partial_out; }
      else {
        pool.lost();
        // The platform repaints in full at the next vsync (the backend's
        // pool refuses until then): the same state, a full frame.
        PatchPool::Plan again;
        if (pool.plan({ { 0, 0, 1, 1 } }, W, H, again) != PatchPool::refuse_no_base) ++failures;
        m.base = m.truth;
        for (auto& nd : m.nodes) nd = Model::Node{};
        pool.base_recorded(1000);
        ++full_out;
      }
    }
    if (m.screen() != m.truth) { ++failures; break; }
    // The pool's live set is exactly the model's non-empty nodes.
    for (int i = 0; i < K; ++i)
      if (pool.slot(i).live != m.nodes[static_cast<size_t>(i)].has) { ++failures; break; }
  }
  return failures;
}

TEST_CASE("PatchPool model: base + patches equal a full repaint after every frame")
{
  int total_partial = 0, total_full = 0, total_refused = 0;
  for (int K : { 1, 2, 4, 8, 16, 32 }) {
    for (uint32_t seed = 1; seed <= 40; ++seed) {
      int partial = 0, full = 0, refused = 0;
      const int fails = run_model(seed * 977u + static_cast<uint32_t>(K), K, 48, 36, 300,
                                  partial, full, refused);
      if (fails) {
        std::printf("  model failed: K=%d seed=%u\n", K, seed);
        CHECK(false);
        return;
      }
      total_partial += partial;
      total_full += full;
      total_refused += refused;
    }
  }
  CHECK(true);
  // The sequences really mix the cases.
  CHECK(total_partial > 10000);
  CHECK(total_refused > 500);
  CHECK(total_full > total_refused);
}
