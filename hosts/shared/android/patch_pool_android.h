#pragma once

#include <cmath>
#include <cstdint>
#include <vector>

#include "../damage.h"

// Partial repaint on the GPU for the HWUI backend (backends/hwui/,
// plans/android-host.md decision 3 and Stage 6): the bookkeeping of the patch
// nodes, kept here with no JNI and no Android header so that it is Tier-1
// tested on every platform (tests/test_patch_pool_android.cpp, including a
// pixel-grid simulation against a full repaint).
//
// The frame's display list is a fixed tree, root = { base, patch[0..K-1] },
// drawn in that order. A full frame re-records `base` and empties every patch.
// A partial frame records only its damage - clipped to the damage rects,
// cleared there, the host's culled ops replayed - into one patch node, which
// HWUI draws over `base` and the patches below it. What is on screen at a
// device pixel is therefore the highest live patch that covers it, else base.
//
// That equals a full repaint as long as one invariant holds: of two live
// patches that share a pixel, the newer one has the higher slot. plan() keeps
// it by placing a new patch above every live patch it overlaps; patches it
// covers completely are emptied (nothing of them is visible any more), which
// frees their slots. Patches that do not overlap may sit in any order, which
// is what lets one knob animate in the same slot frame after frame.
//
// plan() refuses - and the backend's set_frame_damage returns false, so the
// host paints a full frame, which the renderer.h contract allows - when:
//   - no base is in place (no full frame yet, or the retained content was lost:
//     a frame that was recorded but not presented, a new surface, a resize, a
//     density change, a switch between GPU and software: see lost());
//   - no free slot lies above the patches the new one overlaps (pool full);
//   - the live patches that would stay besides the new one cover more than
//     k_patch_max_overdraw of the surface, or replay more than
//     k_patch_max_cost of what base replays: without EGL buffer age HWUI
//     redraws the whole tree every frame, so every live patch is drawn again
//     on top of base - pixels for the GPU, ops for the RenderThread. The
//     bounds keep that residue small (a frame costs at most base + the bound +
//     its own patch), and the full frame they force consolidates the pool.
//     The new patch itself is not bounded: the host already sends a frame
//     whose damage covers most of the surface as a full one.
//
// All rects here are DEVICE pixels of the surface (integers), produced by
// patch_device_rect from the host's damage (window units = logical px,
// rounded outward and clipped). The clip edges are whole device pixels, so no
// pixel is ever partly inside a patch: antialiasing at a clip edge cannot
// differ from a full repaint.

namespace neui_detail
{
  // Slots the Java side keeps (org.neui.NeuiSurfaceTarget.MAX_PATCHES). An
  // empty patch node costs nothing measurable (Stage 0: 31 empty of 32).
  constexpr int k_patch_slots_max = 32;
  // The default pool size and bounds, from the Stage 6 measurements
  // (plans/android-host.md, "Stage 6 results"): on the emulator HWUI redraws
  // every live patch each frame, so the RenderThread's time grows with what
  // they hold; 16 slots never ran out before a bound did.
  constexpr int    k_patch_slots_default = 16;
  constexpr double k_patch_max_overdraw  = 0.25;
  constexpr double k_patch_max_cost      = 0.5;

  // A damage rect in window units (x, y, w, h: logical px at 96 DPI; the
  // display scale is the backend's) as whole device pixels: rounded OUTWARD
  // (every pixel the rect touches), clipped to the w x h surface. False when
  // nothing of it is on the surface.
  //
  // Outward is safe because the host only ever damages a widget's footprint
  // plus a margin (Session::invalidate_widget_rect, 4 logical px) and culls by
  // the same margin: the fringe a rounding adds holds only pixels that are
  // repainted identically (background, widgets the cull kept), never a culled
  // widget's pixels.
  inline bool patch_device_rect(float x, float y, float w, float h, float scale,
                                int surface_w, int surface_h, DamageRect& out)
  {
    if (!(scale > 0.0f) || !std::isfinite(scale)) scale = 1.0f;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h)) return false;
    if (!(w > 0.0f) || !(h > 0.0f)) return false;
    double x0 = std::floor(static_cast<double>(x) * scale);
    double y0 = std::floor(static_cast<double>(y) * scale);
    double x1 = std::ceil((static_cast<double>(x) + w) * scale);
    double y1 = std::ceil((static_cast<double>(y) + h) * scale);
    if (x0 < 0.0) x0 = 0.0;
    if (y0 < 0.0) y0 = 0.0;
    if (x1 > surface_w) x1 = surface_w;
    if (y1 > surface_h) y1 = surface_h;
    if (x1 <= x0 || y1 <= y0) return false;
    out = { static_cast<int>(x0), static_cast<int>(y0),
            static_cast<int>(x1 - x0), static_cast<int>(y1 - y0) };
    return true;
  }

  // The damage list the host handed to set_frame_damage (x, y, w, h
  // quadruples) as device rects; rects wholly off the surface are left out.
  inline std::vector<DamageRect> patch_device_rects(const float* xywh, int count, float scale,
                                                    int surface_w, int surface_h)
  {
    std::vector<DamageRect> out;
    if (!xywh || count <= 0) return out;
    out.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
      DamageRect r;
      if (patch_device_rect(xywh[i * 4], xywh[i * 4 + 1], xywh[i * 4 + 2], xywh[i * 4 + 3],
                            scale, surface_w, surface_h, r))
        out.push_back(r);
    }
    return out;
  }

  // Does any rect of `a` share a pixel with any rect of `b`?
  inline bool patch_rects_overlap(const std::vector<DamageRect>& a, const std::vector<DamageRect>& b)
  {
    for (const auto& r : a)
      for (const auto& s : b)
        if (damage_rects_near(r, s, 0)) return true;
    return false;
  }

  // Is every pixel of `r` inside the union of `cover`? (Rect subtraction: what
  // is left of r after taking each cover rect away, at most four pieces per
  // step.)
  inline bool patch_rect_covered(const DamageRect& r, const std::vector<DamageRect>& cover)
  {
    if (damage_rect_empty(r)) return true;
    std::vector<DamageRect> left{ r }, next;
    for (const auto& c : cover) {
      next.clear();
      for (const auto& p : left) {
        if (!damage_rects_near(p, c, 0)) { next.push_back(p); continue; }
        const int px1 = p.x + p.w, py1 = p.y + p.h, cx1 = c.x + c.w, cy1 = c.y + c.h;
        // Above and below c (full width of p), then left and right of c in
        // the band c shares with p.
        if (c.y > p.y) next.push_back({ p.x, p.y, p.w, c.y - p.y });
        if (cy1 < py1) next.push_back({ p.x, cy1, p.w, py1 - cy1 });
        const int by0 = c.y > p.y ? c.y : p.y;
        const int by1 = cy1 < py1 ? cy1 : py1;
        if (c.x > p.x) next.push_back({ p.x, by0, c.x - p.x, by1 - by0 });
        if (cx1 < px1) next.push_back({ cx1, by0, px1 - cx1, by1 - by0 });
      }
      left.swap(next);
      if (left.empty()) return true;
    }
    return left.empty();
  }

  inline bool patch_rects_covered(const std::vector<DamageRect>& rs, const std::vector<DamageRect>& cover)
  {
    for (const auto& r : rs)
      if (!patch_rect_covered(r, cover)) return false;
    return true;
  }

  class PatchPool
  {
  public:
    enum Verdict
    {
      plan_ok = 0,
      refuse_no_base,     // no full frame in place (yet, or since the content was lost)
      refuse_pool_full,   // no free slot above the patches the new one overlaps
      refuse_overdraw,    // the live patches would cover too much of the surface
      refuse_cost,        // the live patches already replay too many ops
    };

    struct Slot
    {
      bool                    live = false;
      std::vector<DamageRect> rects;
      int64_t                 area = 0;
      int64_t                 cost = 0;   // what its display list replays (commit's `cost`)
    };

    struct Plan
    {
      int                     slot = -1;      // the node to record into; -1 = nothing on the surface
      uint32_t                empty_mask = 0; // slots to empty (covered by this patch); never `slot`
      DamageRect              bounds{};       // the patch node's bounds (union of rects)
      std::vector<DamageRect> rects;          // the clip
    };

    explicit PatchPool(int slots = k_patch_slots_default) { set_slots(slots); }

    // The overdraw bound as a fraction of the surface (k_patch_max_overdraw
    // by default; > 0).
    void set_max_overdraw(double f) { if (f > 0.0) _max_overdraw = f; }
    double max_overdraw() const { return _max_overdraw; }

    // 0 = partial frames off. Clamped to [0, k_patch_slots_max]. Changing the
    // size loses the content (the next frame is full).
    void set_slots(int n)
    {
      if (n < 0) n = 0;
      if (n > k_patch_slots_max) n = k_patch_slots_max;
      _slots.assign(static_cast<size_t>(n), Slot{});
      _ready = false;
    }
    int  slots() const { return static_cast<int>(_slots.size()); }
    bool ready() const { return _ready; }
    const Slot& slot(int i) const { return _slots[static_cast<size_t>(i)]; }

    // The bound on what the live patches replay, as a fraction of what base
    // replays (k_patch_max_cost by default; > 0).
    void set_max_cost(double f) { if (f > 0.0) _max_cost = f; }
    double max_cost() const { return _max_cost; }

    // A full frame was presented: base holds it, every patch node is empty.
    // `cost`: what base replays (any measure the commits use too - the
    // backend passes command-buffer ints).
    void base_recorded(int64_t cost = 0)
    {
      for (auto& s : _slots) s = Slot{};
      _ready = !_slots.empty();
      _base_cost = cost;
    }

    // What is on the surface is no longer known to be base + the live patches
    // (a frame recorded but not presented, a new surface, a size or density
    // change, a switch of renderer): the next frame must be full.
    void lost() { _ready = false; }

    int live_count() const
    {
      int n = 0;
      for (const auto& s : _slots) n += s.live ? 1 : 0;
      return n;
    }

    int64_t live_area() const
    {
      int64_t a = 0;
      for (const auto& s : _slots) a += s.live ? s.area : 0;
      return a;
    }

    // Decides a partial frame for `rects` (device px, already clipped to the
    // surface). plan_ok: `out` says where to record it. Nothing changes here;
    // commit(out) once the frame has been presented.
    Verdict plan(const std::vector<DamageRect>& rects, int surface_w, int surface_h, Plan& out) const
    {
      out = Plan{};
      if (!_ready || _slots.empty()) return refuse_no_base;
      out.rects = rects;
      if (rects.empty()) return plan_ok;   // nothing on the surface: no patch
      DamageRect b{};
      for (const auto& r : rects) b = damage_rect_union(b, r);
      out.bounds = b;
      uint32_t covered = 0;
      int highest_overlap = -1;
      int64_t area_after = 0, cost_after = 0;   // what stays live besides the new patch
      for (int i = 0; i < slots(); ++i) {
        const Slot& s = _slots[static_cast<size_t>(i)];
        if (!s.live) continue;
        if (patch_rects_covered(s.rects, rects)) { covered |= 1u << i; continue; }
        area_after += s.area;
        cost_after += s.cost;
        if (patch_rects_overlap(s.rects, rects)) highest_overlap = i;
      }
      int pick = -1;
      for (int i = highest_overlap + 1; i < slots(); ++i) {
        if (!_slots[static_cast<size_t>(i)].live || (covered & (1u << i))) { pick = i; break; }
      }
      if (pick < 0) return refuse_pool_full;
      const double surface = static_cast<double>(surface_w > 0 ? surface_w : 1) *
                             static_cast<double>(surface_h > 0 ? surface_h : 1);
      if (static_cast<double>(area_after) > _max_overdraw * surface) return refuse_overdraw;
      // What stays live besides the new patch is replayed again every frame
      // HWUI redraws the whole tree (no buffer age): bounded by what base
      // replays, so a frame never costs much more than a full one would.
      if (_base_cost > 0 && static_cast<double>(cost_after) > _max_cost * static_cast<double>(_base_cost))
        return refuse_cost;
      out.slot = pick;
      out.empty_mask = covered & ~(1u << pick);
      return plan_ok;
    }

    // The planned frame was presented; `cost`: what its patch replays.
    void commit(const Plan& p, int64_t cost = 0)
    {
      if (p.slot < 0) return;
      for (int i = 0; i < slots(); ++i)
        if (p.empty_mask & (1u << i)) _slots[static_cast<size_t>(i)] = Slot{};
      Slot& s = _slots[static_cast<size_t>(p.slot)];
      s.live = true;
      s.rects = p.rects;
      s.area = 0;
      for (const auto& r : p.rects) s.area += damage_rect_area(r);
      s.cost = cost;
    }

    int64_t live_cost() const
    {
      int64_t c = 0;
      for (const auto& s : _slots) c += s.live ? s.cost : 0;
      return c;
    }

  private:
    std::vector<Slot> _slots;
    bool              _ready = false;
    double            _max_overdraw = k_patch_max_overdraw;
    double            _max_cost = k_patch_max_cost;
    int64_t           _base_cost = 0;
  };

} // namespace neui_detail
