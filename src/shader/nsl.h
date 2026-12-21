// neui shading language (.nsl): compiler + CPU executor.
//
// The language is specified in docs/shader-language.md; the design and its
// rationale in plans/shader-effects.md. This header is the internal C++ API
// the hosts build NEUI_API_SHADER on. Everything behind it lives in the
// neui-shader library (src/shader/), the only place shader arithmetic is
// compiled, always optimised and never FMA-contracted, so every platform
// produces the same bits.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace neui {
namespace nsl {

struct Program;  // compiled and immutable; share it freely

struct CompileResult {
  std::shared_ptr<const Program> program;  // null on error
  std::string error;                       // "<name>:<line>:<col>: error: <message>"
  int line = 0, col = 0;                   // of the error, 1-based
};

// Compiles .nsl source. `name` appears in the diagnostic ("<source>" if null).
CompileResult compile(const char* src, size_t len, const char* name = nullptr);

// A uniform as declared: `components` floats starting at `offset` in the
// uniform value array that execute() takes.
struct UniformDesc {
  std::string name;
  int components = 1;
  int offset = 0;
  float defaults[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

const std::vector<UniformDesc>& uniforms(const Program& p);
int uniform_components(const Program& p);  // total floats in the value array
// Writes every uniform's default into `values` (uniform_components floats).
void default_uniforms(const Program& p, float* values);

// A sampler2D uniform as declared, with the modes its #pragma neui sampler
// line sets. Samplers are not in uniforms(): they take a bitmap, not floats.
enum class Wrap : uint8_t { CLAMP, REPEAT, BORDER };
enum class Filter : uint8_t { LINEAR, NEAREST };
struct SamplerDesc {
  std::string name;
  Wrap wrap = Wrap::CLAMP;
  Filter filter = Filter::LINEAR;
};
constexpr int k_max_samplers = 4;

const std::vector<SamplerDesc>& samplers(const Program& p);

enum : uint32_t {
  NSL_READS_TIME = 1u << 0,  // reads neui_time: animates
  NSL_DITHER     = 1u << 1,  // #pragma neui dither
  NSL_CPU_ONLY   = 1u << 2,  // #pragma neui cpu_only
};
uint32_t flags(const Program& p);

struct Stats {
  int pixel_ops = 0;        // scalar operations per pixel
  int draw_ops = 0;         // operations evaluated once per draw (uniform-only work)
  int pixel_regs = 0;       // live scalar registers per pixel
  int transcendentals = 0;  // per-pixel sin / cos / exp2 / log2 / atan2
  int fetches = 0;          // per-pixel texel reads
};
Stats stats(const Program& p);

// neui_time for a clock reading in seconds: wrapped to [0, 3600) as the
// spec requires (negative readings wrap too; NaN and infinities give 0).
float wrap_time(double seconds);

// Value i of n evenly spaced from `from` to `to`, both ends exact (a
// filmstrip sweep). Here and not in the caller so no compiler contracts it.
float sweep_value(float from, float to, uint32_t i, uint32_t n);

// A bitmap bound to a sampler for one draw: premultiplied BGRA8 rows of
// `stride` bytes, with `scale` device px per logical px (its HiDPI factor).
// No pixels or an empty size is an unbound sampler, which reads as
// transparent black.
struct Texture {
  const uint8_t* bgra = nullptr;
  int w = 0, h = 0;
  size_t stride = 0;
  float scale = 1.0f;
};

// One draw of a shader layer.
struct Draw {
  float x = 0.0f, y = 0.0f;   // layer origin, logical px, translation included
  float w = 0.0f, h = 0.0f;   // layer size, logical px
  float scale = 1.0f;         // device px per logical px (display scale x resolution)
  float time = 0.0f;          // neui_time, already wrapped to [0, 3600)
  const float* uniforms = nullptr;  // uniform_components floats; null = defaults
  const Texture* textures = nullptr;  // one per samplers() entry; missing = unbound
  int texture_count = 0;
};

// The device pixels a draw covers: the bitmap is w x h and belongs at device
// position (x, y). Empty (w or h 0) when the layer is empty or too large.
struct Placement {
  int x = 0, y = 0, w = 0, h = 0;
};
Placement placement(const Draw& d);

// Largest bitmap side execute() accepts.
constexpr int k_max_bitmap_side = 16384;

// Runs the shader over every pixel of placement(d) and writes premultiplied
// BGRA8 rows of `stride` bytes into `bgra`. Returns false (and writes
// nothing) when the placement is empty.
bool execute(const Program& p, const Draw& d, uint8_t* bgra, size_t stride);

// ---- GPU executors -----------------------------------------------------------
//
// emit_hlsl() writes the pixel program, neui's math and the output rule as a
// ps_4_0 pixel shader for a zero-input Direct2D custom effect: entry `main`
// with SV_POSITION and SCENE_POSITION inputs, constant buffer b0. The effect
// is drawn over the device pixels placement() names, with SCENE_POSITION
// starting at 0 at their top-left. It outputs premultiplied colour already
// rounded to 8 bits as the CPU does (coverage, dithering included), times an
// opacity (k_gpu_opacity). Empty when the program must stay on the CPU
// (#pragma neui cpu_only, or more constants than a constant buffer holds).
std::string emit_hlsl(const Program& p);

// Floats in the constant buffer of one draw (a multiple of 4; 0 when
// emit_hlsl is empty).
size_t gpu_constant_count(const Program& p);

// Fills the constant buffer for draw `d`: the pixel grid of placement(d) and
// the values the pixel program loads, the draw program run here on the CPU.
// False (nothing written) when placement(d) is empty or the program has no
// GPU form.
bool gpu_constants(const Program& p, const Draw& d, float* out);

// The constant a backend multiplies its opacity (alpha stack) into: 1 as
// gpu_constants writes it.
constexpr size_t k_gpu_opacity = 6;

// emit_agsl() writes the same pixel program as AGSL for an Android
// RuntimeShader (API 33+), `half4 main(float2 xy)`, drawn over the device
// pixels placement() names with its local coordinates in device px, 0 at
// their top-left (pixel centres at +0.5). Uniforms the backend sets per draw:
//   float4 n_c[gpu_constant_count / 4]  the constant buffer gpu_constants fills,
//                                    float i at n_c[i / 4][i % 4] (opacity at
//                                    k_gpu_opacity, as above)
//   float2 n_k                       (+infinity, NaN): AGSL has no literal for
//                                    them; the infinity also drives the barrier
//                                    that keeps the GPU compiler from fusing or
//                                    reassociating (nsl_gpu.cpp)
//   per sampler i:
//     shader n_t<i>                  a BitmapShader over the bitmap (premultiplied
//                                    RGBA bytes), nearest filtering, bound with
//                                    setInputBuffer (no colour management); a 1 x 1
//                                    transparent one when unbound
//     float2 n_ts<i>                 the bitmap's size in texels; (0, 0) = unbound
// The output is premultiplied, already rounded to 8 bits as the CPU rounds.
// Empty when the program must stay on the CPU; agsl_cpu_reason() says why
// (empty when it has an AGSL form): #pragma neui cpu_only, too many draw
// values, integer bit operations (neui_hash / neui_noise), which AGSL cannot
// express, or a program too large to compile without a long stall
// (agsl_cost).
std::string emit_agsl(const Program& p);
std::string agsl_cpu_reason(const Program& p);

// The predicted first-use compile time of the AGSL form, in microseconds of
// the Android emulator's compiler (0 when the program has no GPU constants):
// the operations of the program with every helper call expanded (the GPU
// compiler inlines every function), each weighted by what it costs to compile
// - barriers, NaN tests, selects, branches, uniform reads, texel reads,
// samplers - fitted on cold compile times of 84 programs of 15 shapes
// (plans/android-host.md, "Stage 8 results"). HWUI compiles a RuntimeShader on
// its RenderThread inside the first frame that draws it, so this is a stall
// of that frame (once per program text: the device's shader cache keeps it
// across processes). Over k_agsl_max_cost the program stays on the CPU. The
// limit keeps the cold first frame within 250 ms on the emulator for every
// shape measured (the slowest under it: 245 ms); compile time grows faster
// than linearly with size, so a program far outside the measured shapes can
// still take longer. Other GPUs' compilers are not measured.
size_t agsl_cost(const Program& p);
constexpr size_t k_agsl_max_cost = 210000;
// The AGSL form whatever its cost (cold-compile measurements only; hosts use
// emit_agsl). Empty only when the program has no AGSL form at all.
std::string agsl_text(const Program& p);
// Draw values an AGSL program takes: 192 float4 uniforms (GLES 2 guarantees
// 224 fragment uniform vectors; the rest is left to Skia's own uniforms).
constexpr size_t k_agsl_max_constants = 192 * 4;

// Scales a coarse image up (a layer below resolution 1): the w x h
// premultiplied BGRA8 texels `src` (rows of w * 4 bytes) cover px
// [sx, sx + w) x [sy, sy + h) of a grid r / 65536 (below 1) times as dense as
// the output's. Each output px whose centre lies on them takes the bilinear
// sample there with texture2D's exact arithmetic (weights in 1/256, edge
// texels clamped, integers on the premultiplied bytes, rounded once), so the
// result is the same everywhere. Writes them to `dst`, dw x dh from px
// (dx, dy) of the output grid; false when empty, a side would pass
// k_max_bitmap_side, or the output origin would leave the int range.
bool upscale(const uint8_t* src, int w, int h, int sx, int sy, uint32_t r,
             std::vector<uint8_t>& dst, int& dx, int& dy, int& dw, int& dh);

// Test hook: the same draw through scalar kernels, one pixel at a time. Must
// produce exactly the bytes execute() does.
bool execute_scalar(const Program& p, const Draw& d, uint8_t* bgra, size_t stride);

// Test hook: evaluates main at n positions (xs[i], ys[i]) for draw d and
// writes its raw return values, 4 floats per position, before any clamping.
// `simd` selects the 64-lane SIMD kernels or the scalar ones.
void evaluate(const Program& p, const Draw& d, const float* xs, const float* ys, int n,
              float* out, bool simd);

}  // namespace nsl
}  // namespace neui
