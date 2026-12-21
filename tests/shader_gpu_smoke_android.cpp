// Android twin of tests/shader_gpu_smoke.cpp (plans/android-host.md, Stage 8):
// runs .nsl programs on the GPU through the real HWUI backend - AGSL in a
// RuntimeShader, recorded into the frame's RenderNodes and drawn by a
// HardwareRenderer, the production path - and holds every pixel against the
// CPU executor.
//
// The frames are drawn into an ImageReader instead of a window
// (org.neui.ShaderSmokeSurface), so the read-back is the hardware-rendered
// frame itself, alpha included (the renderer is translucent there), and is
// compared premultiplied, byte for byte.
//
// The bar is the one D2D met (plans/shader-effects.md, phase 4): every
// channel of every pixel within 1/255 of the CPU executor, nothing drawn
// outside the placement. A program the library sends to the GPU that misses
// it fails the test; a program it keeps on the CPU (agsl_cpu_reason) is
// reported with its reason and must be declined by the backend.
//
// Separating shader error from GPU noise: shader draws are axis-aligned,
// unantialiased rects on whole device px (no edge coverage for the GPU to
// rasterise), and every case is drawn three times; pixels that change
// between the repeats are counted as noise and reported, never excused.
//
// Also covered: two draws of one program in one frame, a pushed clip, the
// alpha stack, samplers (each edge mode, a 1:1 copy, a new content id, two
// bitmaps in one frame, an unbound sampler, more bitmaps than the cache
// keeps), a partial frame (the draw recorded into a patch node), a program
// destroyed while a retained display list still draws it, an off-screen
// context declining, and timings (report only).
//
// Run by tests/android/instrument_run.sh as an Instrumentation
// (tests/android/java/org/neui/test/ShaderGpuSmoke.java); the report comes
// back as its result and goes to logcat (tag neui-smoke).

#include <neui/neui.h>
#include "../backends/hwui/hwui_backend.h"
#include "shader/nsl.h"
#include "shader_layer.h"  // hosts/shared: the host's own path (shader_paint)

#include <android/log.h>
#include <jni.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace nsl = neui::nsl;

namespace {

int g_failures = 0;
std::string g_report;

void say(const char* fmt, ...)
{
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  __android_log_print(ANDROID_LOG_INFO, "neui-smoke", "%s", buf);
  g_report += buf;
  g_report += '\n';
}

void check(bool cond, const char* what)
{
  if (!cond) { say("FAIL: %s", what); ++g_failures; }
  else       { say("ok:   %s", what); }
}

struct Src { const char* name; const char* text; };

// The Windows smoke test's corpus, unchanged.
const Src k_corpus[] = {
  { "ring_glow", R"(
uniform float value = 0.65;
uniform vec4  accent = vec4(0.2, 0.7, 1.0, 1.0);
vec4 main(vec2 p) {
  vec2  c    = neui_size * 0.5;
  float r    = min(c.x, c.y) * 0.8;
  float d    = abs(length(p - c) - r);
  float ring = 1.0 - smoothstep(0.0, 1.5 * neui_px, d - 2.0);
  float glow = exp(-d * mix(0.6, 0.15, value));
  float a    = saturate(ring + glow * value);
  return vec4(accent.rgb, a * accent.a);
})" },
  { "plasma", R"(
uniform float t = 1.7;
vec4 main(vec2 p) {
  float ux = p.x / neui_size.x, uy = p.y / neui_size.y;
  float v1 = sin(ux * 10.0 + t);
  float v2 = sin(10.0 * (ux * sin(t / 2.0) + uy * cos(t / 3.0)) + t);
  float cx = ux + 0.5 * sin(t / 5.0);
  float cy = uy + 0.5 * cos(t / 3.0);
  float v3 = sin(sqrt(100.0 * (cx * cx + cy * cy) + 1.0) + t);
  float v = (v1 + v2 + v3) * 3.14159265;
  return vec4(sin(v) * 0.5 + 0.5, sin(v + 2.0943951) * 0.5 + 0.5, sin(v + 4.1887902) * 0.5 + 0.5, 1.0);
})" },
  { "fbm", R"(
vec4 main(vec2 p) {
  vec2 q = p / 24.0;
  float sum = 0.0;
  float amp = 0.5;
  for (int o = 0; o < 5; o++) {
    sum += amp * neui_noise(q);
    q = vec2(q.x * 2.03 + 1.7, q.y * 2.03 - 0.9);
    amp *= 0.5;
  }
  float t = smoothstep(0.3, 0.8, sum);
  return vec4(mix(0.08, 0.95, t), mix(0.10, 0.80, t), mix(0.16, 0.55, t), 1.0);
})" },
  { "synthetic", R"(
vec4 main(vec2 p) {
  float x = p.x * 0.013, y = p.y * 0.017, acc = 0.0;
  for (int i = 0; i < 15; i++) {
    float k1 = 0.3 + 0.05 * float(i);
    float k2 = 0.7 - 0.03 * float(i);
    float arg = x * k1 + y * k2;
    float s;
    float m = mod(float(i), 4.0);
    if (m == 0.0) s = sin(arg);
    else if (m == 1.0) s = atan(arg, y + 1.5);
    else if (m == 2.0) s = exp2(-abs(arg));
    else s = log2(abs(arg) + 1.0);
    x = x + s * 0.37;
    y = min(y * 0.93, x) + s;
    acc = acc + y;
  }
  return vec4(fract(acc), fract(x), fract(y), 1.0);
})" },
  { "dither", R"(
#pragma neui dither
vec4 main(vec2 p) {
  float g = p.x / neui_size.x;
  return vec4(g, g * 0.5, 1.0 - g, 0.4 + 0.6 * p.y / neui_size.y);
})" },
  { "knob", R"(
uniform float value = 0.37;
uniform vec4  accent = vec4(0.25, 0.66, 0.96, 1.0);
vec4 over(vec4 top, vec4 bottom) {
  float a = top.a + bottom.a * (1.0 - top.a);
  vec3 c = (top.rgb * top.a + bottom.rgb * (bottom.a * (1.0 - top.a))) / max(a, 1e-6);
  return vec4(c, a);
}
vec4 main(vec2 p) {
  vec2  c  = neui_size * 0.5;
  float R  = min(c.x, c.y);
  vec2  d  = p - c;
  float r  = length(d);
  float aa = neui_px;
  float ang   = atan(d.x, -d.y);
  float sweep = -2.3561945 + value * 4.712389;
  float range = 1.0 - step(2.3561945, abs(ang));
  float lit   = range * (1.0 - step(sweep, ang));
  float ring_d = abs(r - R * 0.80) - R * 0.065;
  float ring   = 1.0 - smoothstep(-aa, aa, ring_d);
  float glow   = exp(-max(ring_d, 0.0) / (R * 0.07)) * lit * 0.55;
  vec4 col = vec4(accent.rgb, glow * accent.a);
  col = over(vec4(mix(vec3(0.17, 0.19, 0.23), accent.rgb, lit), ring * range), col);
  float body_r = R * 0.62;
  vec3  body   = mix(vec3(0.22, 0.24, 0.29), vec3(0.08, 0.09, 0.11), d.y / body_r * 0.5 + 0.5);
  col = over(vec4(body, 1.0 - smoothstep(-aa, aa, r - body_r)), col);
  vec2  tip = c + vec2(sin(sweep), -cos(sweep)) * (body_r * 0.70);
  return over(vec4(accent.rgb, 1.0 - smoothstep(-aa, aa, length(p - tip) - R * 0.07)), col);
})" },
  // Live shaders of examples/shader_example.cpp (the ones that do not sample).
  { "ex_glow_knob", R"(
uniform float value = 0.5;
uniform vec4  accent = vec4(0.25, 0.66, 0.96, 1.0);
vec4 over(vec4 top, vec4 bottom) {
  float a = top.a + bottom.a * (1.0 - top.a);
  vec3 c = (top.rgb * top.a + bottom.rgb * (bottom.a * (1.0 - top.a))) / max(a, 1e-6);
  return vec4(c, a);
}
vec4 main(vec2 p) {
  vec2  c  = neui_size * 0.5;
  float R  = min(c.x, c.y);
  vec2  d  = p - c;
  float r  = length(d);
  float aa = neui_px;
  float ang   = atan(d.x, -d.y);
  float a0    = -2.3561945;
  float sweep = a0 + value * 4.712389;
  float range = 1.0 - step(2.3561945, abs(ang));
  float lit   = range * (1.0 - step(sweep, ang));
  float ring_r = R * 0.80;
  float ring_w = R * 0.065;
  float ring_d = abs(r - ring_r) - ring_w;
  float ring   = 1.0 - smoothstep(-aa, aa, ring_d);
  float glow   = exp(-max(ring_d, 0.0) / (R * 0.07)) * lit * 0.55;
  vec4 col = vec4(accent.rgb, glow * accent.a);
  col = over(vec4(mix(vec3(0.17, 0.19, 0.23), accent.rgb, lit), ring * range), col);
  float body_r = R * 0.62;
  float shade  = d.y / body_r * 0.5 + 0.5;
  vec3  body   = mix(vec3(0.22, 0.24, 0.29), vec3(0.08, 0.09, 0.11), shade);
  col = over(vec4(body, 1.0 - smoothstep(-aa, aa, r - body_r)), col);
  vec2  tip = c + vec2(sin(sweep), -cos(sweep)) * (body_r * 0.70);
  float dot_a = 1.0 - smoothstep(-aa, aa, length(p - tip) - R * 0.07);
  return over(vec4(accent.rgb, dot_a), col);
})" },
  { "ex_plasma_anim", R"(
float rounded(vec2 p, float r) {
  vec2 q = abs(p - neui_size * 0.5) - (neui_size * 0.5 - vec2(r));
  float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
  return 1.0 - smoothstep(-neui_px * 0.5, neui_px * 0.5, d);
}
vec4 main(vec2 p) {
  float t = neui_time * 1.5;
  vec2 u = p / neui_size.y * 4.0;
  float v = sin(u.x + t) + sin((u.y + t) * 0.5) + sin((u.x + u.y + t) * 0.5);
  vec2 c = u + vec2(sin(t * 0.33), cos(t * 0.5)) * 5.0;
  v += sin(sqrt(dot(c, c) + 1.0) + t);
  v *= 3.14159;
  vec3 col = vec3(sin(v), sin(v + 2.094), sin(v + 4.189)) * 0.5 + 0.5;
  return vec4(col, rounded(p, 10.0));
})" },
  { "ex_ring_component", "uniform float value = 0.5;\nuniform vec4 accent = vec4(1.0);\nvec4 main(vec2 p) {\n  vec2 c = neui_size * 0.5;\n  vec2 d = p - c;\n  float R = min(c.x, c.y) * 0.78;\n  float ang = atan(d.x, -d.y);\n  float lit = step(abs(ang), 2.3561945) * step(ang, -2.3561945 + value * 4.712389);\n  float ring = 1.0 - smoothstep(-neui_px, neui_px, abs(length(d) - R) - R * 0.10);\n  float disc = 1.0 - smoothstep(-neui_px, neui_px, length(d) - R * 0.62);\n  vec3 col = mix(vec3(0.20, 0.22, 0.27), accent.rgb, lit);\n  return vec4(mix(col, vec3(0.13, 0.14, 0.17), disc), max(ring, disc));\n}\n" },
  { "ex_marble", R"(
vec4 main(vec2 p) {
  vec2  u = p / neui_size.y * 3.0;
  float n = 0.0;
  float amp = 0.5;
  for (int i = 0; i < 5; i++) {
    n += neui_noise(u) * amp;
    u = u * 2.03 + vec2(1.7, 9.2);
    amp *= 0.5;
  }
  float vein = abs(sin(p.x / neui_size.y * 6.0 + n * 9.0));
  return vec4(vec3(vein), 1.0);
})" },
};

// Every built-in of docs/shader-language.md §9 that the corpus above does not
// evaluate per pixel, and the operators, each feeding the output through an
// amplifying fract so that a last-bit difference shows. The list and the
// shader that covers each is in plans/android-host.md ("Stage 8 results").
const Src k_coverage[] = {
  { "cov_trig_a", R"(
vec4 main(vec2 p) {
  float x = p.x * 0.173 - 7.1, y = p.y * 0.131 - 3.3;
  float c = cos(x) + cos(y * 3.7 - 40.0);
  float t = tan(x * 0.37);
  return vec4(fract(c * 37.0), fract(t * 11.0), 0.5, 1.0);
})" },
  { "cov_trig_b", R"(
vec4 main(vec2 p) {
  float x = p.x * 0.0173 - 0.71, y = p.y * 0.0131 - 0.33;
  float u = clamp(x * 1.2, -1.0, 1.0);
  float a = asin(u * 0.999) + acos(clamp(y, -1.0, 1.0) * 0.997) + atan(x * 3.0) + radians(degrees(x * 0.01));
  return vec4(fract(a * 53.0), 0.5, 0.5, 1.0);
})" },
  { "cov_exp_a", R"(
vec4 main(vec2 p) {
  float x = p.x * 0.031 + 0.07, y = p.y * 0.043 + 0.11;
  float e = exp(x - 1.7) + log(y);
  return vec4(fract(e * 97.0), 0.5, 0.5, 1.0);
})" },
  { "cov_exp_b", R"(
vec4 main(vec2 p) {
  float x = p.x * 0.031 + 0.07, y = p.y * 0.043 + 0.11;
  float w = pow(x, y * 1.3) + inversesqrt(x + 0.01);
  return vec4(fract(w * 89.0), 0.5, 0.5, 1.0);
})" },
  { "cov_exp_c", R"(
vec4 main(vec2 p) {
  float x = p.x * 0.031 + 0.07, y = p.y * 0.043 + 0.11;
  float e = exp2(-x) + log2(x + y) + sqrt(y);
  return vec4(fract(e * 97.0), 0.5, 0.5, 1.0);
})" },
  { "cov_cmp", R"(
vec4 main(vec2 p) {
  float x = floor(p.x * 0.5), y = floor(p.y * 0.5);
  float a = (x <= y ? 1.0 : 0.0) + (x != y ? 2.0 : 0.0) + (x >= 20.0 ? 4.0 : 0.0) + (x > y * 1.5 ? 8.0 : 0.0);
  float b = (x == 7.0 || y == 9.0) ? 1.0 : 0.0;
  b += (!(x < 30.0) && y > 10.0) ? 2.0 : 0.0;
  float s = sign(p.x - 50.25) + sign(p.y - 30.0) + step(41.5, p.x);
  float v = 0.0;
  if (p.x < 30.0) v = 0.25; else if (p.y < 20.0) v = 0.5; else v = 0.75;
  for (int i = 0; i < 8; i++) { if (v * 40.0 > p.y) break; v += 0.11; }
  return vec4(a / 16.0, b / 4.0 + s / 32.0, fract(v * 3.0), 1.0);
})" },
  { "cov_misc", R"(
vec4 main(vec2 p) {
  vec3 a = vec3(p.x * 0.1, p.y * 0.07, 1.3), b = vec3(-0.4, p.x * 0.013, p.y * 0.021 + 0.2);
  vec3 c = cross(a, b), r = reflect(normalize(a), normalize(b + vec3(0.01)));
  float d = dot(a, b) + length(c) + distance(a.xy, b.yz);
  float m = mod(p.x * 1.7, 5.3) + ceil(p.y * 0.3) + fract(-p.x * 0.11) + abs(p.y - 33.3);
  float k = mix(0.2, 0.9, saturate(p.x / neui_size.x)) + smoothstep(10.0, 70.0, p.x) + min(p.x, p.y) - max(p.x * 0.5, 7.0);
  return vec4(fract(d * 7.0 + r.x), fract(m * 5.0), fract(k * 3.0 + r.y + r.z), 1.0);
})" },
};

// NaN and infinity, statically visible cases (spec §10: IEEE through the
// arithmetic, NaN maps to 0 at the output, comparisons with NaN false).
const Src k_nan[] = {
// The review's probes (rounds 1 and 2): infinities, literal zeros, NaN
// through vectors, min / max in both orders, the sign of zero, functions of
// infinities, same-operand folds; and != / min / max with one NaN operand.
#define NSL_ISN "float isn(float v) { return v != v ? 1.0 : 0.0; }\n"
  { "R2_inf_distinct", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y0 = floor(p.y * 0.25) - 8.0;
  float i = 1.0 / x, j = 2.0 / x;
  return vec4(isn(i - j), isn(i / j), isn(i * y0), 1.0);
})" },
  { "R2_inf_fns", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float i = 1.0 / x;
  return vec4(isn(mod(i, 3.0)), isn(fract(i)), isn(i + (-2.0 / x)), 1.0);
})" },
  { "R2_nan_self", NSL_ISN R"(
vec4 main(vec2 p) {
  float z = sqrt(p.x - 40.0);
  return vec4(isn(z - z), isn(z / z), isn(z * (floor(p.y * 0.25) - 8.0)), 1.0);
})" },
  { "R2_uniform_zero", NSL_ISN R"(
uniform float zero = 0.0;
vec4 main(vec2 p) {
  float z = sqrt(p.x - 40.0);
  return vec4(isn(z * zero), z * zero + 0.6, 0.3, 1.0);
})" },
  // x + (-x) for equal values (one is folded to 0 by the GPU
  // compiler for an infinite or NaN x, also when the two are separate
  // expressions it can prove equal), x / (-x); a -0.0 literal keeping its
  // sign; +-1 literals whose fold would cancel an infinity.
  { "R3_inf_neg_add", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float i1 = 1.0 / x, i2 = 1.0 / x;
  float z = sqrt(p.y - 30.0);
  return vec4(isn(i1 + (-i2)), isn(-i1 + i2) * 0.5 + isn(z + (-z)) * 0.25, isn(i1 / (-i2)) * 0.5 + isn(-z / z) * 0.25, 1.0);
})" },
  { "R3_negzero_literal", R"(
vec4 main(vec2 p) {
  float m = (floor(p.y) + 1.0) * -0.0;
  float n = -0.0 * (floor(p.x) + 1.0);
  return vec4(1.0 / m < 0.0 ? 1.0 : 0.25, 1.0 / n > 0.0 ? 0.75 : 0.125, (m + -0.0) * 1e30 + 0.5, 1.0);
})" },
  { "R3_one_literal", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float i = 1.0 / x;
  float z = sqrt(p.y - 30.0);
  return vec4(isn(i * 1.0 - i), isn(i + i * -1.0) * 0.5 + isn(z * 1.0 - z) * 0.25, isn(i / 1.0 - i) * 0.5 + isn(-1.0 * i + i) * 0.25, 1.0);
})" },
  // Equalities the compiler finds after canonicalising negation and abs
  // ((-i) * (-y) as i * y, abs(-i) as abs(i)): without the barrier on
  // negation and abs results these fold, 255 levels on the infinite column.
  { "P_negmul", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn((-i) * (-y) - i * y), 0.5, 0.25, 1.0);
})" },
  { "P_addneg_sub", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn((i + (-y)) - (i - y)), 0.5, 0.25, 1.0);
})" },
  { "P_subneg_add", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn((i - (-y)) - (i + y)), 0.5, 0.25, 1.0);
})" },
  { "P_negsub", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn(((-i) - (-y)) - (y - i)), 0.5, 0.25, 1.0);
})" },
  { "P_negmul_lit", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn((-i) * 1.5 - i * (-1.5)), 0.5, 0.25, 1.0);
})" },
  { "P_abs_neg", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn(abs(-i) - abs(i)), 0.5, 0.25, 1.0);
})" },
  { "P_abs_neg_div", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn(abs(-i) / abs(i)), 0.5, 0.25, 1.0);
})" },
  { "P_swap_sub", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn((i - y) + (y - i)), 0.5, 0.25, 1.0);
})" },
  { "P_max_comm", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn(max(i, y) - max(y, i)), 0.5, 0.25, 1.0);
})" },
  { "P_negneg_mul", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn((-i) * (-i) - i * i), 0.5, 0.25, 1.0);
})" },
  { "P_neg_sq_div", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn(((-i) * (-i)) / (i * i)), 0.5, 0.25, 1.0);
})" },
  { "P_neg_floor", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn(floor(-(-i)) - floor(i)), 0.5, 0.25, 1.0);
})" },
  { "P_negmul_one", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn((-i) * y + i * y), 0.5, 0.25, 1.0);
})" },
  { "P_atan_opp", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  float v = atan(i, -i);
  return vec4(isn(v), fract(abs(v) * 0.125), 0.25, 1.0);
})" },
  { "P_atan_abs", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  float v = atan(abs(i), i);
  return vec4(isn(v), fract(abs(v) * 0.125), 0.25, 1.0);
})" },
  { "P_atan_ctl", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  float v = atan(i, i);
  return vec4(isn(v), fract(abs(v) * 0.125), 0.25, 1.0);
})" },
  { "P_ctl_same", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  float v = i * y - y * i;
  return vec4(isn(v), fract(abs(v) * 0.125), 0.25, 1.0);
})" },
  // x + c and x - (-c) for a literal c: the compiler merges them (found by
  // the generated expressions); min(x, x), a select with equal arms and
  // floor(floor(x)) against x / floor(x).
  { "R3_addlit", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  return vec4(isn((i + (-2.5)) - (i - 2.5)), isn((y + i - 0.5) / (i + y + (-0.5))),
              isn(atan(i + 2.0, i - (-2.0))), 1.0);
})" },
  { "R3_same_arms", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  float s = y < 3.0 ? i : i;
  return vec4(isn(min(i, i) - i), isn(s - i), isn(floor(floor(i)) - floor(i)), 1.0);
})" },
  // More probes (comparison results as numbers, selects, min / max, clamp,
  // step, the helpers): a comparison's 0 / 1 multiplied into an infinity or
  // a NaN must stay NaN (0 * inf); the select / min / max forms are exact on
  // this compiler without special treatment.
  { "Q_sel_sub", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (p.y > 20.0 ? i : y) - i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_sel_div", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (p.y > 20.0 ? i : y) / i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_sel_atan", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = atan(p.y > 20.0 ? i : y, i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_sel_swapped", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (p.y > 20.0 ? i : y) - (p.y <= 20.0 ? y : i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_sel_not", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (p.y > 20.0 ? i : y) - (!(p.y > 20.0) ? y : i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_max_sub", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = max(i, y) - i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_max_div", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = max(i, y) / i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_min_negsub", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = min(-i, y) + i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_min_neg2", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = min(-i, y) - (-i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_atan_max", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = atan(max(i, y), i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_clamp_sub", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = clamp(y, -3.0, i) - i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_step_mul", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = step(20.0, p.y) * i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_cmp_mul", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = float(p.y > 20.0) * i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_step_mul_nan", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = step(40.0, p.y) * z;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_cmp_add", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (i * 0.0 * 0.0 + float(p.y > 20.0)) - i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_mix", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = mix(i, y, step(20.0, p.y));
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_sign", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = sign(i) * abs(i) - i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_fract", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = fract(i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_floor_sub", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = i - floor(i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_mod", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = mod(i, 3.0);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_mod2", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = mod(y, i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_sqrt_two", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = sqrt(big) * sqrt(big * 3.0);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_sqrt_inf", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = sqrt(i) * sqrt(i) - i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_sqrt_sq", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = sqrt(i * i) - abs(i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_assoc", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (i + y) + (-i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_assoc2", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (i + 1.5) - i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_distrib", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (i * y + i * 2.0) - i * (y + 2.0);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_halfdouble", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = i * 0.5 * 2.0 - i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_addsub", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (i - 0.5 + 0.5) - i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_exp", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = exp(y * 40.0) - exp(y * 40.0);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_log", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = log(i) - log(i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_pow", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = pow(abs(y) + 1.0, i) - pow(abs(y) + 1.0, i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_sincos", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = sin(i) + cos(i) * 0.0;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_length", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = length(v) - length(v.xy);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_dot", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = dot(v, v.yx) - dot(v.yx, v);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_swizzle", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = v.x - v.yx.y;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_cmp_self", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = float(i == i) + float(z == z) * 2.0 + float(i >= i) * 4.0;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_minmax_pair", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (min(i, y) + max(i, y)) - (i + y);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_abs_max", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = abs(i) - max(i, -i);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_cmp_split", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (i * float(y > 0.0) + i * float(y <= 0.0)) - i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_sel_mul", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = (p.y > 20.0 ? 2.0 : 0.5) * i - (p.y > 20.0 ? i * 2.0 : i * 0.5);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_max_self_sum", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = max(i, y) - max(y, max(i, y));
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q_floor_cmp", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = floor(i) - (i == floor(i) ? i : floor(i));
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q2_exp2_zero", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float e = exp2(y - 300.0) * i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q2_exp2_zero_nan", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float e = exp2(y - 300.0) * z;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q2_cmp_mul_nan", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float e = float(p.y > 40.0) * z;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q2_cmp_mul_r", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float e = i * float(p.y > 20.0);
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q2_not_mul", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float e = float(!(p.y > 20.0)) * i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q2_and_mul", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float e = float(p.y > 20.0 && p.x > 10.0) * i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q2_eq_mul", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float e = float(y == 3.0) * i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q2_cmp_sel_ctl", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float e = (p.y > 20.0 ? 1.0 : 0.0) * i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q2_cmp_add_negzero", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float e = 1.0 / ((-0.0 * (y + 100.0)) + float(p.y > 20.0));
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "Q2_cmp_sub", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float e = i * 0.0 + (float(p.y > 20.0) - float(p.y > 20.0)) * i;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "R_mix_clamp_step", R"(
vec4 main(vec2 p) {
  float z = sqrt(p.x - 40.0);
  return vec4(mix(0.2, 0.9, z), clamp(z, 0.0, 1.0), step(0.5, z), smoothstep(0.0, 4.0, z) + 0.25);
})" },
  { "R_abs_sign_floor_fract", R"(
vec4 main(vec2 p) {
  float z = sqrt(p.x - 40.0);
  return vec4(abs(z) * 0.2, sign(z) * 0.5 + 0.5, floor(z) * 0.2 + 0.1, fract(z) + 0.25);
})" },
  { "R_vec", R"(
vec4 main(vec2 p) {
  float z = sqrt(p.x - 40.0);
  vec2 v = vec2(z, 1.0);
  vec2 n = normalize(vec2(floor(p.x) - 48.0, floor(p.y) - 32.0));
  return vec4(length(v) * 0.2, normalize(v).y, dot(v, vec2(0.0, 0.7)), n.x * 0.5 + 0.5 + n.y * 0.25);
})" },
  { "R_inf", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 32.0;
  float i = 1.0 / x;
  return vec4(isn(i - i) * 0.5 + isn(i * y) * 0.25, isn(i * 0.0) * 0.5 + isn(i / i) * 0.25, -i, i * 0.5 + 0.5);
})" },
  { "R_literal_zero", NSL_ISN R"(
vec4 main(vec2 p) {
  float z = sqrt(p.x - 40.0);
  float i = 1.0 / (floor(p.y) - 32.0);
  return vec4(isn(z * 0.0), z * 0.0 + 0.6, isn(0.0 * i) * 0.5 + 0.25, 0.0 * z + 1.0);
})" },
  { "R_neginf", NSL_ISN R"(
vec4 main(vec2 p) {
  float l = log(max(floor(p.x) - 48.0, 0.0));
  return vec4(-(l * 2.0), (l + 1.0) < -1e30 ? 1.0 : 0.25, isn(l - l) * 0.5 + isn(l + 1.0) * 0.25, 1.0);
})" },
  { "R_minmax_order", R"(
vec4 main(vec2 p) {
  float z = sqrt(p.x - 40.0);
  return vec4(min(z, 0.3) + max(0.6, z) * 0.5, min(0.3, z), max(z, 0.6), max(0.5, min(1.0, z)));
})" },
  { "R_alpha_nan", R"(
vec4 main(vec2 p) {
  float z = sqrt(p.x - 40.0);
  float a = p.y < 32.0 ? z : 0.5;
  return vec4(0.8, z, 0.3 + z * 0.0, a);
})" },
  { "R_negzero_div", R"(
vec4 main(vec2 p) {
  float nz = (48.0 - floor(p.x)) * 0.0;
  float q = 1.0 / nz;
  float m = -(p.y - p.y);
  return vec4(q > 0.0 ? 1.0 : 0.25, q, 1.0 / m, 1.0);
})" },
  // The review's R_special_fns, split in two to fit under the compile-cost
  // limit (whole, it is kept on the CPU).
  { "R_special_fns_a", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float i = 1.0 / x;
  float r = isn(atan(i, i)) * 0.5 + isn(sin(i)) * 0.25 + isn(cos(i)) * 0.125;
  return vec4(r, 0.5, 0.5, 1.0);
})" },
  { "R_special_fns_b", NSL_ISN R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float i = 1.0 / x;
  float g = exp(-abs(i)) + isn(exp(i - i)) * 0.5;
  float b = pow(max(x, 0.0), 0.0) * 0.5 + pow(max(x, 0.0), -1.0) * 0.001 + isn(log(i)) * 0.25;
  return vec4(0.5, g, b, 1.0);
})" },
  { "nan_ne_minmax_one_operand", R"(
vec4 main(vec2 p) {
  float s = sqrt(p.x - 40.0);
  float n = s != 0.5 ? 1.0 : 0.0;
  float m = 0.5 != s ? 1.0 : 0.0;
  return vec4(n * 0.5 + m * 0.25, min(s, 0.4) + min(0.3, s), max(s, 0.2) + max(0.1, s) * 0.5, 1.0);
})" },
  { "nan_pow_negative", R"(
vec4 main(vec2 p) {
  float x = p.x / neui_size.x * 2.0 - 1.0;
  return vec4(pow(x, 2.0), 0.5, pow(x, 0.5), 1.0);
})" },
  { "nan_acos_asin_range", R"(
vec4 main(vec2 p) {
  float u = p.x / neui_size.x * 4.0 - 2.0;
  return vec4(acos(u), asin(u), 0.5, 1.0);
})" },
  { "nan_sqrt_compare", R"(
vec4 main(vec2 p) {
  float s = sqrt(p.x - 40.0);
  return vec4(s < 3.0 ? 1.0 : 0.0, s >= 3.0 ? 1.0 : 0.0, s != s ? 1.0 : 0.0, 1.0);
})" },
  { "nan_sinc_at_zero", R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  return vec4(sin(x) / x, 0.5, 0.5, 1.0);
})" },
  { "nan_log_nonpositive", R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  return vec4(log(x) * 0.1 + 0.5, log2(x) * 0.1 + 0.5, 0.5, 1.0);
})" },
  { "nan_div_zero", R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0;
  float y = floor(p.y) - 32.0;
  return vec4(1.0 / x, x / y, y / y, 1.0);
})" },
  { "nan_mod_zero_alpha", R"(
vec4 main(vec2 p) {
  float z = floor(p.y) - 20.0;
  float m = mod(p.x, z);
  return vec4(0.8, 0.4, 0.2, mod(p.x, z) / 9.0 + (z == 0.0 ? 0.0 : 0.3) + 0.0 * m);
})" },
};

// Division and square root on random operand pairs (L7 of the review): the
// operands come from the pixel position through sin / exp2 (exact on both
// executors), spread over many binades; the output exposes the quotient's
// low mantissa bits (its mantissa scaled to [1, 2), times 2^22, 2^19, 2^15).
// Inside the correction's range [1e-20, 1e30] they must match; "outside" is
// report only (the GPU's own division stands there), and so is a chain
// through the denormal range (the GPU flushes denormals to zero, the CPU
// keeps them).
#define NSL_BITS R"(
vec3 bits(float q) {
  float m = q / exp2(floor(log2(abs(q))));
  return vec3(fract(m * 4194304.0), fract(m * 524288.0), fract(m * 32768.0));
}
)"
const Src k_bits[] = {
  // sqrt of values beyond 1e30: the GPU's own sqrt stands there (not
  // corrected), so the result is reported, not asserted.
  { "Q_sqrt_outside_range", NSL_ISN R"(
float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0) + min(abs(e), 1.0) * 0.0625; }
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x, z = sqrt(p.y - 30.0);
  float big = p.x * 1e33;
  vec2 v = vec2(i, y);
  float e = sqrt(big) * sqrt(big) - big;
  return vec4(cls(e), isn(e), fract(abs(e) * 0.125), 1.0);
}
)" },
  { "div_bits", NSL_BITS R"(
vec4 main(vec2 p) {
  float a = exp2(sin(p.x * 12.9898 + p.y * 78.233) * 30.0) * (1.0 + fract(p.x * 0.618));
  float b = exp2(cos(p.x * 4.1414 - p.y * 9.123) * 30.0) * (1.0 + fract(p.y * 0.382));
  return vec4(bits(a / b), 1.0);
})" },
  { "sqrt_bits", NSL_BITS R"(
vec4 main(vec2 p) {
  float a = exp2(sin(p.x * 3.9898 + p.y * 7.233) * 60.0) * (1.0 + fract(p.x * 0.618 + p.y * 0.1));
  return vec4(bits(sqrt(a)), 1.0);
})" },
  { "denormal_chain", R"(
vec4 main(vec2 p) {
  float t = p.x / neui_size.x + 0.01;
  return vec4(t * 1e-30 * 1e-10 * 1e30 * 1e10, 0.5, 0.5, 1.0);
})" },
  { "div_bits_outside_range", NSL_BITS R"(
vec4 main(vec2 p) {
  float a = exp2(sin(p.x * 12.9898 + p.y * 78.233) * 70.0) * (1.0 + fract(p.x * 0.618));
  float b = exp2(cos(p.x * 4.1414 - p.y * 9.123) * 70.0) * (1.0 + fract(p.y * 0.382));
  return vec4(bits(a / b), 1.0);
})" },
};

// Programs that sample bitmaps: the Windows test's four, and the example's
// three (with bitmaps like the ones it bakes).
const Src k_textured[] = {
  // A texel read outside a border sampler is 0; times an infinity it must
  // stay NaN (0 * inf), not fold to 0.
  { "tex_border_times_inf", R"(
#pragma neui sampler t border nearest
uniform sampler2D t;
float isn(float v) { return v != v ? 1.0 : 0.0; }
vec4 main(vec2 p) {
  float i = 1.0 / (floor(p.x) - 48.0);
  float o = texture2D(t, vec2(-1.0, -1.0)).r;
  return vec4(isn(o * i), isn(i * texture2D(t, vec2(2.0, 0.5)).g), 0.25, 1.0);
})" },
  // One channel each, so that linear filtering and every edge mode run on
  // the GPU under the compile-cost limit (a full RGBA linear read is over it;
  // repeat is tested with nearest, linear with clamp).
  { "tex_linear_r", R"(
uniform sampler2D img;
vec4 main(vec2 p) { return vec4(texture2D(img, p / neui_size * 1.3 - 0.1).r, 0.5, 0.25, 1.0); })" },
  { "tex_repeat_g", R"(
#pragma neui sampler img repeat nearest
uniform sampler2D img;
vec4 main(vec2 p) { return vec4(0.5, texture2D(img, p / neui_size * 2.7 - 0.4).g, 0.25, 1.0); })" },
  { "tex_border_a", R"(
#pragma neui sampler img border nearest
uniform sampler2D img;
vec4 main(vec2 p) { return vec4(0.5, 0.25, 0.75, texture2D(img, p / neui_size * 1.6 - 0.3).a); })" },
  { "tex_copy", R"(
uniform sampler2D img;
vec4 main(vec2 p) { return texture2D(img, p / neui_size); })" },
  { "tex_nearest", R"(
#pragma neui sampler img nearest
uniform sampler2D img;
vec4 main(vec2 p) { return texture2D(img, p / neui_size); })" },
  { "tex_repeat", R"(
#pragma neui sampler img repeat
uniform sampler2D img;
vec4 main(vec2 p) {
  vec2 uv = (p - neui_size * 0.5) / neui_size * 1.6 + 0.5;
  return mix(texture2D(img, uv), texture2D(img, uv.yx * 3.0), 0.25);
})" },
  { "tex_border_two", R"(
#pragma neui sampler a border nearest
uniform sampler2D a;
uniform sampler2D b;
vec4 main(vec2 p) {
  vec2 uv = (p / neui_size - 0.25) * 2.0;
  vec4 lit = texture2D(b, p / neui_size * 0.5 + neui_texel(b) * 0.5);
  return texture2D(a, uv) * 0.5 + lit * vec4(0.5, 0.25, 0.75, 0.5);
})" },
  { "ex_lit_knob", R"(
uniform sampler2D normals;
uniform float value  = 0.5;
uniform vec4  accent = vec4(0.25, 0.66, 0.96, 1.0);
vec4 main(vec2 p) {
  vec2  c = neui_size * 0.5;
  float R = min(c.x, c.y);
  vec2  d = p - c;
  float a  = (value - 0.5) * 4.712389;
  float ca = cos(a), sa = sin(a);
  vec2  q  = vec2(ca * d.x + sa * d.y, ca * d.y - sa * d.x);
  vec3  n  = texture2D(normals, q / (2.0 * R) + 0.5).xyz * 2.0 - 1.0;
  n.xy = vec2(ca * n.x - sa * n.y, sa * n.x + ca * n.y);
  vec3  l    = normalize(vec3(-0.5, -0.7, 1.0));
  float diff = saturate(dot(n, l));
  float spec = pow(saturate(dot(reflect(-l, n), vec3(0.0, 0.0, 1.0))), 32.0);
  vec3  col  = vec3(0.16, 0.17, 0.20) + vec3(0.55) * diff + vec3(0.6) * spec;
  vec2  tip  = c + vec2(sa, -ca) * R * 0.7;
  col = mix(col, accent.rgb, 1.0 - smoothstep(-neui_px, neui_px, length(p - tip) - R * 0.08));
  return vec4(col, 1.0 - smoothstep(R - neui_px, R, length(d)));
})" },
  { "ex_water", R"(
#pragma neui sampler noise repeat
uniform sampler2D noise;
uniform vec4 deep    = vec4(0.05, 0.08, 0.20, 1.0);
uniform vec4 shallow = vec4(0.10, 0.55, 0.65, 1.0);
vec4 main(vec2 p) {
  vec2  drift = vec2(6.0, 2.5) * neui_time;
  float a = texture2D(noise, (p + drift) / 128.0).r;
  float b = texture2D(noise, (p * 0.5 - drift.yx) / 128.0).r;
  float n = a * 0.6 + b * 0.4;
  return vec4(mix(deep.rgb, shallow.rgb, smoothstep(0.3, 0.7, n)), 1.0);
})" },
  { "ex_meter", R"(
#pragma neui sampler palette nearest
uniform sampler2D palette;
uniform float level = 0.7;
vec4 main(vec2 p) {
  float t   = 1.0 - p.y / neui_size.y;
  vec3  col = texture2D(palette, vec2(t, 0.5)).rgb;
  float lit = step(t, level);
  float seg = step(0.25, fract(p.y / 6.0));
  return vec4(col * mix(0.2, 1.0, lit), seg);
})" },
};

// A deterministic premultiplied BGRA bitmap with transparent texels.
struct Bitmap {
  uint32_t w = 0, h = 0;
  std::vector<uint8_t> px;
};

Bitmap make_bitmap(uint32_t w, uint32_t h, uint32_t seed)
{
  Bitmap b;
  b.w = w;
  b.h = h;
  b.px.resize(size_t(w) * h * 4);
  uint32_t s = seed;
  for (size_t i = 0; i < b.px.size(); i += 4) {
    s = s * 1664525u + 1013904223u;
    const uint32_t a = (s >> 24) % 5u == 0 ? 0u : (s >> 24);
    for (int c = 0; c < 3; ++c) {
      s = s * 1664525u + 1013904223u;
      b.px[i + size_t(c)] = uint8_t((s >> 16) % (a + 1u));
    }
    b.px[i + 3] = uint8_t(a);
  }
  return b;
}

// A bitmap baked by the CPU executor (as the example bakes its textures).
Bitmap bake(const char* src, uint32_t w, uint32_t h)
{
  Bitmap b;
  nsl::CompileResult r = nsl::compile(src, std::strlen(src), "bake");
  if (!r.program) return b;
  nsl::Draw d;
  d.w = float(w);
  d.h = float(h);
  b.w = w;
  b.h = h;
  b.px.resize(size_t(w) * h * 4);
  nsl::execute(*r.program, d, b.px.data(), size_t(w) * 4);
  return b;
}

const char* const k_normal_bake = R"(
vec4 main(vec2 p) {
  vec2  d = (p - neui_size * 0.5) / (neui_size * 0.5);
  float r = length(d);
  float slope = 0.35 * r + 0.05 * sin(r * 80.0) + 1.6 * smoothstep(0.84, 0.98, r);
  vec3  n = normalize(vec3(normalize(d) * slope, 1.0));
  return vec4(n * 0.5 + 0.5, 1.0);
})";
const char* const k_ramp = R"(
vec4 main(vec2 p) {
  float t = p.x / neui_size.x;
  vec3  c = mix(vec3(0.20, 0.80, 0.30), vec3(0.95, 0.85, 0.20), smoothstep(0.45, 0.70, t));
  return vec4(mix(c, vec3(0.95, 0.25, 0.20), smoothstep(0.80, 0.90, t)), 1.0);
})";

neui_shader_texture_desc_t desc_of(const Bitmap& b, uint64_t id)
{
  neui_shader_texture_desc_t d = {};
  d.bgra = b.px.data();
  d.width_px = b.w;
  d.height_px = b.h;
  d.stride = size_t(b.w) * 4;
  d.content_id = id;
  return d;
}

nsl::Texture texture_of(const neui_shader_texture_desc_t& d, float scale = 1.0f)
{
  nsl::Texture t;
  t.bgra = d.bgra;
  t.w = int(d.width_px);
  t.h = int(d.height_px);
  t.stride = d.stride;
  t.scale = scale;
  return t;
}

// ---- The surface: org.neui.ShaderSmokeSurface ---------------------------------

JNIEnv*   g_env = nullptr;
jobject   g_surface = nullptr;
jmethodID m_read = nullptr, m_drain = nullptr;
jbyteArray g_rgba = nullptr;
neui_render_backend_t* g_be = nullptr;
int g_w = 0, g_h = 0;

// How long read_frame waits for a frame: 2 s, and 120 s in the compile
// measurements (a cold compile can take seconds; with the short wait a slow
// compile was cut off and its rest billed to the next program).
long g_read_ms = 2000;
jmethodID m_read_within = nullptr;

// The frame the backend presented last, as premultiplied BGRA.
bool read_frame(std::vector<uint8_t>& out)
{
  out.assign(size_t(g_w) * g_h * 4, 0);
  if (!g_env->CallBooleanMethod(g_surface, m_read_within, g_rgba, jlong(g_read_ms)) || g_env->ExceptionCheck()) {
    g_env->ExceptionClear();
    return false;
  }
  g_env->GetByteArrayRegion(g_rgba, 0, jsize(out.size()), reinterpret_cast<jbyte*>(out.data()));
  for (size_t i = 0; i < out.size(); i += 4) std::swap(out[i], out[i + 2]);
  return true;
}

void drain()
{
  g_env->CallVoidMethod(g_surface, m_drain);
  g_env->ExceptionClear();
}

// ---- Comparison ------------------------------------------------------------------

// Per channel |GPU - CPU|: 0, 1, 2, 3-4, 5-8, over 8.
struct Stats {
  long total = 0, spill = 0, noise = 0;
  long hist[6] = { 0, 0, 0, 0, 0, 0 };
  int maxd = 0;
  void add(const Stats& o)
  {
    total += o.total; spill += o.spill; noise += o.noise;
    for (int i = 0; i < 6; ++i) hist[i] += o.hist[i];
    maxd = std::max(maxd, o.maxd);
  }
  // The bar on this image: exact (D2D's 1/255 is not needed here and is not
  // used: a class that cannot be exact stays on the CPU).
  bool ok() const { return total > 0 && maxd == 0 && spill == 0; }
};

int bucket(int d) { return d <= 2 ? d : d <= 4 ? 3 : d <= 8 ? 4 : 5; }

// Diagnostics (NEUI_SMOKE_DIAG): the draw being compared, so a mismatch can
// print the CPU's raw outputs at that pixel.
const nsl::Program* g_diag_prog = nullptr;
const nsl::Draw* g_diag_draw = nullptr;
int g_diag_left = 0;

void diag(int lx, int ly, const uint8_t* g, const uint8_t* c)
{
  if (!g_diag_prog || !g_diag_draw || g_diag_left <= 0) return;
  --g_diag_left;
  const nsl::Draw& d = *g_diag_draw;
  const nsl::Placement pl = nsl::placement(d);
  const float fx = d.x * d.scale - std::floor(d.x * d.scale), fy = d.y * d.scale - std::floor(d.y * d.scale);
  const float xs = ((float(lx) + 0.5f) - fx) / d.scale, ys = ((float(ly) + 0.5f) - fy) / d.scale;
  float out[4];
  nsl::evaluate(*g_diag_prog, d, &xs, &ys, 1, out, false);
  say("  diag px (%d,%d) of %dx%d p=(%.9g, %.9g): gpu bgra %d %d %d %d cpu %d %d %d %d raw rgba %.9g %.9g %.9g %.9g",
      lx, ly, pl.w, pl.h, double(xs), double(ys), g[0], g[1], g[2], g[3], c[0], c[1], c[2], c[3], double(out[0]),
      double(out[1]), double(out[2]), double(out[3]));
}

Stats compare(const std::vector<uint8_t>& target, const std::vector<uint8_t>& cpu, const nsl::Placement& pl,
              bool check_rest = true)
{
  Stats s;
  for (int y = 0; y < g_h; ++y)
    for (int x = 0; x < g_w; ++x) {
      const uint8_t* g = &target[(size_t(y) * g_w + x) * 4];
      const int lx = x - pl.x, ly = y - pl.y;
      if (lx < 0 || ly < 0 || lx >= pl.w || ly >= pl.h) {
        if (check_rest && (g[0] | g[1] | g[2] | g[3])) ++s.spill;
        continue;
      }
      const uint8_t* c = &cpu[(size_t(ly) * size_t(pl.w) + size_t(lx)) * 4];
      int d = 0;
      for (int k = 0; k < 4; ++k) d = std::max(d, std::abs(int(g[k]) - int(c[k])));
      if (d) diag(lx, ly, g, c);
      ++s.total;
      ++s.hist[bucket(d)];
      s.maxd = std::max(s.maxd, d);
    }
  return s;
}

// Pixels that differ between two read-backs of the same frame content.
long frame_noise(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
{
  long n = 0;
  for (size_t i = 0; i < a.size(); i += 4)
    if (std::memcmp(&a[i], &b[i], 4) != 0) ++n;
  return n;
}

struct Case {
  const char* name = "";
  bool report_only = false;  // a class documented as not exact: reported, not asserted
  std::shared_ptr<const nsl::Program> prog;
  void* gpu = nullptr;
  std::string reason;                           // why it stays on the CPU (empty: GPU)
  std::vector<neui_shader_texture_desc_t> tex;  // a program that samples: its bitmaps
};

std::vector<uint8_t> cpu_image(const nsl::Program& p, const nsl::Draw& d, nsl::Placement& pl)
{
  pl = nsl::placement(d);
  std::vector<uint8_t> px(size_t(pl.w) * size_t(pl.h) * 4);
  nsl::execute(p, d, px.data(), size_t(pl.w) * 4);
  return px;
}

bool gpu_draw(neui_render_ctx_t ctx, const Case& c, const nsl::Draw& d)
{
  const nsl::Placement pl = nsl::placement(d);
  std::vector<float> cb(nsl::gpu_constant_count(*c.prog));
  if (!nsl::gpu_constants(*c.prog, d, cb.data())) return false;
  if (!c.tex.empty())
    return g_be->draw_shader_program_textured(ctx, c.gpu, pl.x, pl.y, uint32_t(pl.w), uint32_t(pl.h), cb.data(),
                                              uint32_t(cb.size()), c.tex.data(), uint32_t(c.tex.size()));
  return g_be->draw_shader_program(ctx, c.gpu, pl.x, pl.y, uint32_t(pl.w), uint32_t(pl.h), cb.data(),
                                   uint32_t(cb.size()));
}

bool present_ok(neui_render_ctx_t ctx)
{
  return neui_hwui_backend::last_present_status(ctx) == neui_hwui_backend::present_ok;
}

// Draws one frame (`draw` records into it) three times and reads each back:
// the comparison uses the first, the other two count the pixels the GPU drew
// differently from one rendering to the next.
// A frame HWUI reports dropped is drawn again, as the platform does (at
// most twice); every retry is reported.
template <typename F>
bool frame3(neui_render_ctx_t ctx, F draw, std::vector<uint8_t>& out, long& noise)
{
  std::vector<uint8_t> again;
  noise = 0;
  for (int r = 0, tries = 0; r < 3; ++r) {
    g_be->begin_frame(ctx, 0x00000000u);
    if (!draw()) { g_be->end_frame(ctx); say("  frame: a draw was declined"); return false; }
    g_be->end_frame(ctx);
    const int st = neui_hwui_backend::last_present_status(ctx);
    if (st == neui_hwui_backend::present_dropped && tries < 2) {
      ++tries;
      say("  frame: presented as dropped, drawn again");
      --r;
      continue;
    }
    if (st != neui_hwui_backend::present_ok) { say("  frame: present status %d", st); return false; }
    if (!read_frame(r == 0 ? out : again)) { say("  frame: no image arrived"); return false; }
    if (r) noise = std::max(noise, frame_noise(out, again));
  }
  return true;
}

std::string g_table;

// NEUI_SMOKE_REPORT_ONLY (-e report_only 1; the CMake option
// NEUI_ANDROID_SHADER_SMOKE_REPORT_ONLY, set by CI): the GPU-against-CPU pixel
// comparisons are printed but not asserted - for a GPU where bit-exactness was
// never measured (CI's software-rendered emulator). Every other check still
// counts. Said loudly at the start and the end of the run, never silent.
bool report_only()
{
  static const bool on = [] {
    const char* v = std::getenv("NEUI_SMOKE_REPORT_ONLY");
    return v && *v && std::strcmp(v, "0") != 0;   // "-e report_only 0" is off
  }();
  return on;
}

void row(const char* what, const Stats& s, bool expect_ok = true)
{
  char buf[256];
  const double t = s.total ? 100.0 / double(s.total) : 0.0;
  std::snprintf(buf, sizeof buf, "| %-30s | %7ld | %3d | %7.3f%% | %6.3f%% | %6.3f%% | %6.3f%% | %5ld | %5ld | %s |",
                what, s.total, s.maxd, double(s.hist[1]) * t, double(s.hist[2]) * t,
                double(s.hist[3] + s.hist[4]) * t, double(s.hist[5]) * t, s.spill, s.noise,
                s.ok() ? "ok" : (expect_ok ? (report_only() ? "FAIL (report-only)" : "FAIL") : "over the bar"));
  say("%s", buf);
  g_table += buf;
  g_table += '\n';
  if (expect_ok && !s.ok() && !report_only()) ++g_failures;
}

void header()
{
  const char* h =
    "| case                           |  pixels | max |  = 1/255 |  2/255 | 3-8/255 |  > 8/255 | spill | noise | result |\n"
    "|---|---|---|---|---|---|---|---|---|---|";
  say("%s", h);
  g_table += h;
  g_table += '\n';
}

bool make_case(const Src& s, Case& c)
{
  nsl::CompileResult r = nsl::compile(s.text, std::strlen(s.text), s.name);
  if (!r.program) { say("FAIL: %s", r.error.c_str()); ++g_failures; return false; }
  c.name = s.name;
  c.prog = r.program;
  c.reason = nsl::agsl_cpu_reason(*c.prog);
  const std::string agsl = nsl::emit_agsl(*c.prog);
  if (!c.reason.empty()) {
    check(agsl.empty(), "a program kept on the CPU has no AGSL form");
    say("CPU      %-18s %s", s.name, c.reason.c_str());
    return true;
  }
  const auto t0 = std::chrono::steady_clock::now();
  c.gpu = g_be->create_shader_program(NEUI_SHADER_LANG_AGSL, agsl.data(), agsl.size());
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  if (!c.gpu) {
    say("FAIL: %s did not compile as AGSL (logcat tag neui has the error)\n%s", s.name, agsl.c_str());
    ++g_failures;
    return false;
  }
  say("compiled %-18s %6.2f ms, %zu constants, %zu sampler(s), %zu chars of AGSL", s.name, ms,
      nsl::gpu_constant_count(*c.prog), nsl::samplers(*c.prog).size(), agsl.size());
  return true;
}

// NEUI_SMOKE_EXPERIMENT=<file>: compile the AGSL in <file> (a device path),
// draw it over 16 x 1 px with n_c = the file's companion constants (none:
// 0, 1, 2, ...), and print the pixels. A probe of what the GPU does.
void experiment(neui_render_ctx_t ctx, const char* path)
{
  FILE* f = std::fopen(path, "rb");
  if (!f) { say("experiment: cannot read %s", path); return; }
  std::string src;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) src.append(buf, n);
  std::fclose(f);
  void* prog = g_be->create_shader_program(NEUI_SHADER_LANG_AGSL, src.data(), src.size());
  if (!prog) { say("experiment: does not compile"); return; }
  float c[16];
  for (int i = 0; i < 16; ++i) c[i] = 0.0f;
  c[NEUI_SHADER_OPACITY_INDEX] = 1.0f;
  std::vector<uint8_t> px;
  g_be->begin_frame(ctx, 0);
  g_be->draw_shader_program(ctx, prog, 0, 0, 16, 1, c, 16);
  g_be->end_frame(ctx);
  read_frame(px);
  for (int i = 0; i < 16; ++i)
    say("experiment px %2d: r %3d g %3d b %3d a %3d", i, px[i * 4 + 2], px[i * 4 + 1], px[i * 4], px[i * 4 + 3]);
  g_be->destroy_shader_program(prog);
}

// ---- Cold compile times (NEUI_SMOKE_COMPILE, report only) ----------------------
//
// HWUI compiles a RuntimeShader's GPU program on the RenderThread the first
// time a frame draws it, inside that frame. This mode measures that stall per
// program size: each program is new to the process and to the device's
// shader cache (a per-run constant in its text), drawn once over 64 x 64 px;
// the time is end_frame to the image's arrival, minus the same for a second
// frame of the same program (warm). Prints agsl_cost, AGSL size and both.

std::string probe_body(const char* kind, int n, unsigned seed)
{
  char head[160];
  std::snprintf(head, sizeof head, "vec4 main(vec2 p) {\n  float v = p.x * 0.01 + %u.0e-9;\n", seed);
  std::string s = head;
  for (int i = 0; i < n; ++i) {
    char b[400];
    const float k = 1.0f + 0.01f * float(i);
    if (!std::strcmp(kind, "trig"))
      std::snprintf(b, sizeof b, "  v = sin(v * %.3f + p.x) + cos(v * 0.9 + p.y);\n", double(k));
    else if (!std::strcmp(kind, "all"))
      std::snprintf(b, sizeof b,
                    "  v = sin(v * %.3f) + cos(v) + atan(v, p.y + 1.0) + sqrt(abs(v) + 1.0) + exp2(-abs(v))"
                    " + log2(abs(v) + 1.0) + v / (p.x + 1.0);\n", double(k));
    else if (!std::strcmp(kind, "div"))
      std::snprintf(b, sizeof b, "  v = v / (p.x + %.3f) + p.y / (v + 2.0);\n", double(k));
    else
      std::snprintf(b, sizeof b, "  v = v * %.4f + p.x * 0.5 - v * 0.25 + p.y;\n", double(k));
    s += b;
  }
  s += "  return vec4(fract(v), fract(v * 3.0), 0.5, 1.0);\n}\n";
  return s;
}

// Op-cost calibration shapes (NEUI_SMOKE_OPCAL): n lines of one kind each.
std::string opcal_body(const char* kind, int n, unsigned seed)
{
  char head[200];
  std::snprintf(head, sizeof head,
                "uniform float k = 0.37;\nvec4 main(vec2 p) {\n  float v = p.x * 0.01 + %u.0e-9, w = p.y * 0.013 + 1.5;\n",
                seed);
  std::string s = head;
  if (!std::strcmp(kind, "tex")) s = "uniform sampler2D img;\n" + s;
  if (!std::strcmp(kind, "texn")) s = "#pragma neui sampler nimg nearest repeat\nuniform sampler2D nimg;\n" + s;
  for (int i = 0; i < n; ++i) {
    char b[300];
    const double c = 1.0 + 0.01 * i;
    const std::string K = kind;
    if (K == "add") std::snprintf(b, sizeof b, "  v = v + w * %.3f;\n", c);
    else if (K == "loadadd") std::snprintf(b, sizeof b, "  v = v + sin(k * %.3f);\n", c);
    else if (K == "div") std::snprintf(b, sizeof b, "  v = v / (w + %.3f);\n", c);
    else if (K == "sqrt") std::snprintf(b, sizeof b, "  v = sqrt(v + %.3f);\n", c);
    else if (K == "sin") std::snprintf(b, sizeof b, "  v = sin(v + %.3f);\n", c);
    else if (K == "exp2") std::snprintf(b, sizeof b, "  v = exp2(v * -%.3f);\n", c);
    else if (K == "log2") std::snprintf(b, sizeof b, "  v = log2(v + %.3f);\n", c + 1.0);
    else if (K == "atan") std::snprintf(b, sizeof b, "  v = atan(v, w + %.3f);\n", c);
    else if (K == "minmax") std::snprintf(b, sizeof b, "  v = min(max(v, w * %.3f), p.x);\n", c);
    else if (K == "cmp") std::snprintf(b, sizeof b, "  v = v < w * %.3f ? w : p.x - v;\n", c);
    else if (K == "floorabs") std::snprintf(b, sizeof b, "  v = abs(floor(-v)); v = -floor(abs(v)) + %.3f;\n", c);
    else if (K == "neg") std::snprintf(b, sizeof b, "  v = -(v * %.3f); w = -(w - v); v = -v - w;\n", c);
    else if (K == "sel")
      std::snprintf(b, sizeof b, "  v = v > w ? (w > p.x ? p.y : w) : (v == p.y ? p.x : -v); w = w >= v ? v * %.3f : -w;\n", c);
    else if (K == "mixed")
      std::snprintf(b, sizeof b, "  v = floor(v) + (v < w ? abs(w) : -w); w = min(w, v) * %.3f;\n", c);
    else if (K == "branch")
      std::snprintf(b, sizeof b, "  if (v < w) v = w; else w = v; if (v != %.3f) v = -v; if (w <= v) w = p.x; else v = p.y;\n", c);
    else if (K == "tex")
      std::snprintf(b, sizeof b, "  v = v + texture2D(img, vec2(v * %.3f, p.y * 0.01)).r;\n", c);
    else if (K == "texn")
      std::snprintf(b, sizeof b, "  v = v + texture2D(nimg, vec2(v * %.3f, p.y * 0.01)).g;\n", c);
    else std::snprintf(b, sizeof b, "  v = ((v + w) * %.3f - p.x) * (w - v) + p.y;\n", c);  // "nest"
    s += b;
  }
  s += "  return vec4(fract(v), fract(w), 0.5, 1.0);\n}\n";
  return s;
}

// Counts of the emitted operation kinds in main (for fitting the op weights).
std::string op_mix(const std::string& agsl)
{
  const std::string m = agsl.substr(agsl.find("half4 main("));
  auto count = [&](const char* t) {
    size_t n = 0;
    for (size_t i = m.find(t); i != std::string::npos; i = m.find(t, i + 1)) ++n;
    return n;
  };
  char buf[400];
  std::snprintf(buf, sizeof buf, "b=%zu div=%zu sqrt=%zu sin=%zu cos=%zu exp2=%zu log2=%zu atan=%zu nan=%zu abs=%zu floor=%zu neg=%zu c=%zu",
                count("n_b("), count("n_div("), count("n_sqrt("), count("n_sin("), count("n_cos("), count("n_exp2("),
                count("n_log2("), count("n_atan2("), count("n_nan("), count("abs("), count("floor("), count("= -r"),
                count("n_c["));
  return buf;
}

void opcal_table(neui_render_ctx_t ctx)
{
  neui_hwui_backend::set_scale(ctx, 1.0f);
  const unsigned seed = unsigned(std::chrono::steady_clock::now().time_since_epoch().count() / 1000) % 1000000u;
  const char* kinds[] = { "add", "loadadd", "div", "sqrt", "sin", "exp2", "log2", "atan", "minmax", "cmp", "floorabs",
                          "nest", "sel", "mixed", "branch", "neg" };
  const int sizes[] = { 20, 60 };
  say("| shape | lines | pixel ops | agsl_cost | cold ms | mix |");
  say("|---|---|---|---|---|---|");
  unsigned idx = 0;
  auto run = [&](const std::string& name, const std::string& src, int lines) {
    nsl::CompileResult r = nsl::compile(src.data(), src.size(), name.c_str());
    if (!r.program) { say("%s: %s", name.c_str(), r.error.c_str()); return; }
    const std::string agsl = nsl::agsl_text(*r.program);
    if (agsl.empty()) { say("%s: no AGSL form (%s)", name.c_str(), nsl::agsl_cpu_reason(*r.program).c_str()); return; }
    void* prog = g_be->create_shader_program(NEUI_SHADER_LANG_AGSL, agsl.data(), agsl.size());
    if (!prog) { say("%s: not made", name.c_str()); return; }
    Case c;
    c.prog = r.program;
    c.gpu = prog;
    static const Bitmap bm = make_bitmap(32, 32, 31u);
    for (size_t k = 0; k < nsl::samplers(*r.program).size(); ++k) c.tex.push_back(desc_of(bm, 900 + k));
    nsl::Draw d;
    d.w = d.h = 64.0f;
    std::vector<uint8_t> px;
    drain();
    g_be->begin_frame(ctx, 0);
    gpu_draw(ctx, c, d);
    const auto t0 = std::chrono::steady_clock::now();
    g_be->end_frame(ctx);
    read_frame(px);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    say("| %s | %d | %d | %zu | %.1f | %s |", name.c_str(), lines, nsl::stats(*r.program).pixel_ops,
        nsl::agsl_cost(*r.program), ms, op_mix(agsl).c_str());
    g_be->destroy_shader_program(prog);
  };
  if (std::getenv("NEUI_SMOKE_LIMIT")) {
    // Every shape at the largest size the library still sends to the GPU:
    // the validation of k_agsl_max_cost (each must stay within the budget).
    const char* all[] = { "add", "loadadd", "div", "sqrt", "sin", "exp2", "log2", "atan", "minmax", "cmp",
                          "floorabs", "nest", "sel", "mixed", "branch", "neg", "tex", "texn" };
    for (const char* k : all) {
      int lo = 0;
      for (int n = 1; n <= 2000; n = n < 8 ? n + 1 : n + n / 8) {
        const std::string src = opcal_body(k, n, 0);
        nsl::CompileResult r = nsl::compile(src.data(), src.size(), k);
        if (!r.program || nsl::emit_agsl(*r.program).empty()) break;
        lo = n;
      }
      if (lo == 0) { say("%s: not even one line fits", k); continue; }
      run(std::string(k) + "_limit_x" + std::to_string(lo), opcal_body(k, lo, seed + idx++), lo);
    }
    return;
  }
  if (const char* sweep = std::getenv("NEUI_SMOKE_SWEEP")) {  // -e sweep <kind>: sizes 5..200
    for (int n : { 5, 10, 15, 20, 25, 30, 35, 40, 50, 60, 70, 80, 90, 100, 120, 150, 200 })
      run(std::string(sweep) + "x" + std::to_string(n), opcal_body(sweep, n, seed + idx++), n);
    return;
  }
  for (const char* k : kinds)
    for (int n : sizes) run(std::string(k) + "x" + std::to_string(n), opcal_body(k, n, seed + idx++), n);
  // Larger: where the arithmetic and cheap shapes reach the limit.
  for (int n : { 150, 230 }) run("addx" + std::to_string(n), opcal_body("add", n, seed + idx++), n);
  for (int n : { 150, 230 }) run("loadaddx" + std::to_string(n), opcal_body("loadadd", n, seed + idx++), n);
  for (int n : { 100, 140 }) run("nestx" + std::to_string(n), opcal_body("nest", n, seed + idx++), n);
  for (int n : { 300, 600 }) run("floorabsx" + std::to_string(n), opcal_body("floorabs", n, seed + idx++), n);
}


// ---- Generated expressions ---------------------------------------------------
// The GPU compiler folds x - x, x / x, x + (-x) and the like after it has
// merged equal expressions and canonicalised negation and abs - wrong for an
// infinity or a NaN. Hand-written probes found the patterns one at a time;
// this check generates them: a random tree T over {neg, abs, +, -, *, /, atan}
// of values that are infinite in a column (i), NaN in a band (z) or zero in a
// row (y), an algebraically equal T' made by random rewrites (commuting,
// -(-x), a - b as a + (-b), (-a) * (-b), abs(-x), -(a - b) as b - a ...), and
// one of T - T', T / T', T + (-T'), atan(T, T'), atan(T, -T'),
// atan(abs(T), T') - or, one time in four, an unrelated pair. Three
// expressions per program, each classified per channel (NaN, sign, huge,
// magnitude), compared with the CPU executor at 1x, max 0 asserted.
// NEUI_SMOKE_GEN_SEED / NEUI_SMOKE_GEN_COUNT change the seed / program count.
struct GenRng {
  uint32_t s;
  uint32_t next() { s = s * 1664525u + 1013904223u; return s >> 8; }
  int pick(int n) { return int(next() % uint32_t(n)); }
};

struct GenNode {
  char op;  // 'l' leaf, 'n' neg, 'a' abs, '+', '-', '*', '/', 't' atan,
            // '<' / 'g' / '=' float(a < b) / float(a >= b) / float(a == b),
            // 's' step(a, b), '?' a > b ? a : b
  std::string leaf;
  std::shared_ptr<GenNode> a, b;
};
using GenP = std::shared_ptr<GenNode>;

GenP gen_leaf(GenRng& r)
{
  static const char* const leaves[] = { "i", "i", "y", "z", "1.5", "-0.5", "2.0", "i", "1.0", "-1.0" };
  auto n = std::make_shared<GenNode>();
  n->op = 'l';
  n->leaf = leaves[r.pick(10)];
  return n;
}

GenP gen_un(char op, GenP x) { auto n = std::make_shared<GenNode>(); n->op = op; n->a = x; return n; }
GenP gen_bin(char op, GenP x, GenP y) { auto n = std::make_shared<GenNode>(); n->op = op; n->a = x; n->b = y; return n; }

GenP gen_tree(GenRng& r, int depth)
{
  if (depth <= 0 || r.pick(4) == 0) return gen_leaf(r);
  static const char ops[] = { 'n', 'a', '+', '-', '*', '/', 't', '*', '+', '<', 'g', '=', 's', '?' };
  const char op = ops[r.pick(14)];
  if (op == 'n' || op == 'a') return gen_un(op, gen_tree(r, depth - 1));
  return gen_bin(op, gen_tree(r, depth - 1), gen_tree(r, depth - 1));
}

// An algebraically equal tree (equal for finite values; the CPU's IEEE
// result is what the GPU must match either way).
GenP gen_rewrite(GenRng& r, const GenP& t)
{
  if (t->op == 'l') return r.pick(5) == 0 ? gen_un('n', gen_un('n', t)) : t;
  GenP a = gen_rewrite(r, t->a);
  GenP b = t->b ? gen_rewrite(r, t->b) : nullptr;
  const int k = r.pick(4);
  switch (t->op) {
    case 'n':
      if (a->op == '-' && k == 0) return gen_bin('-', a->b, a->a);   // -(p - q) = q - p
      return gen_un('n', a);
    case 'a': return k == 0 ? gen_un('a', gen_un('n', a)) : gen_un('a', a);
    case '+':
      if (k == 0) return gen_bin('+', b, a);
      if (k == 1) return gen_bin('-', a, gen_un('n', b));
      return gen_bin('+', a, b);
    case '-':
      if (k == 0) return gen_bin('+', a, gen_un('n', b));
      if (k == 1) return gen_un('n', gen_bin('-', b, a));
      return gen_bin('-', a, b);
    case '*':
      if (k == 0) return gen_bin('*', b, a);
      if (k == 1) return gen_bin('*', gen_un('n', a), gen_un('n', b));
      return gen_bin('*', a, b);
    case '/':
      if (k == 0) return gen_bin('/', gen_un('n', a), gen_un('n', b));
      if (k == 1 && b->op == 'l' && (b->leaf == "2.0" || b->leaf == "-0.5")) {
        // x / 2 = x * 0.5 and x / -0.5 = x * -2, exactly.
        auto c = std::make_shared<GenNode>();
        c->op = 'l';
        c->leaf = b->leaf == "2.0" ? "0.5" : "-2.0";
        return gen_bin('*', a, c);
      }
      return gen_bin('/', a, b);
    case 't': return gen_bin('t', a, b);
    default: return gen_bin(t->op, a, b);  // comparisons, step, select
  }
}

std::string gen_text(const GenP& t)
{
  switch (t->op) {
    case 'l': return t->leaf[0] == '-' ? "(" + t->leaf + ")" : t->leaf;
    case 'n': return "(-" + gen_text(t->a) + ")";
    case 'a': return "abs(" + gen_text(t->a) + ")";
    case 't': return "atan(" + gen_text(t->a) + ", " + gen_text(t->b) + ")";
    case '<': return "float(" + gen_text(t->a) + " < " + gen_text(t->b) + ")";
    case 'g': return "float(" + gen_text(t->a) + " >= " + gen_text(t->b) + ")";
    case '=': return "float(" + gen_text(t->a) + " == " + gen_text(t->b) + ")";
    case 's': return "step(" + gen_text(t->a) + ", " + gen_text(t->b) + ")";
    case '?': {
      const std::string x = gen_text(t->a), y = gen_text(t->b);
      return "(" + x + " > " + y + " ? " + x + " : " + y + ")";
    }
    default: return "(" + gen_text(t->a) + " " + t->op + " " + gen_text(t->b) + ")";
  }
}

std::string gen_expr(GenRng& r)
{
  GenP t = gen_tree(r, 1 + r.pick(3));
  GenP u = r.pick(4) == 0 ? gen_tree(r, 1 + r.pick(2)) : gen_rewrite(r, t);
  const std::string a = gen_text(t), b = gen_text(u);
  // A comparison mask (0 or 1) times a value that may be infinite or NaN:
  // 0 * inf is NaN, not 0.
  const std::string m = "float(" + gen_text(gen_tree(r, 1)) + (r.pick(2) ? " < " : " >= ") + gen_text(gen_tree(r, 1)) + ")";
  switch (r.pick(9)) {
    case 6: return m + " * " + a;
    case 7: return b + " * " + m + " + " + a;
    case 8: return "step(" + a + ", " + b + ") * " + gen_text(gen_tree(r, 1));
    case 0: return a + " - " + b;
    case 1: return a + " / " + b;
    case 2: return a + " + (-" + b + ")";
    case 3: return "atan(" + a + ", " + b + ")";
    case 4: return "atan(" + a + ", -" + b + ")";
    default: return "atan(abs(" + a + "), " + b + ")";
  }
}

void generated_check(neui_render_ctx_t ctx)
{
  neui_hwui_backend::set_scale(ctx, 1.0f);
  const char* sv = std::getenv("NEUI_SMOKE_GEN_SEED");
  const char* cv = std::getenv("NEUI_SMOKE_GEN_COUNT");
  GenRng r{ sv ? uint32_t(std::strtoul(sv, nullptr, 10)) : 20261221u };
  const int programs = cv ? std::atoi(cv) : 120;
  int ran = 0, cpu = 0, failed = 0;
  long pixels = 0;
  for (int k = 0; k < programs; ++k) {
    std::string src =
      "float isn(float v) { return v != v ? 1.0 : 0.0; }\n"
      "float cls(float e) { return isn(e) * 0.5 + (e < 0.0 ? 0.25 : 0.0) + (abs(e) > 1e30 ? 0.125 : 0.0)"
      " + min(abs(e), 1.0) * 0.0625; }\n"
      "vec4 main(vec2 p) {\n"
      "  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;\n"
      "  float i = 1.0 / x, z = sqrt(p.y - 30.0);\n";
    std::string e[3];
    for (auto& s : e) s = gen_expr(r);
    src += "  return vec4(cls(" + e[0] + "), cls(" + e[1] + "), cls(" + e[2] + "), 1.0);\n}\n";
    char name[32];
    std::snprintf(name, sizeof name, "gen_%03d", k);
    nsl::CompileResult cr = nsl::compile(src.data(), src.size(), name);
    if (!cr.program) { say("FAIL: generated %s does not compile: %s", name, cr.error.c_str()); ++g_failures; continue; }
    Case c;
    c.name = name;
    c.prog = cr.program;
    if (!nsl::agsl_cpu_reason(*c.prog).empty()) { ++cpu; continue; }
    const std::string agsl = nsl::emit_agsl(*c.prog);
    c.gpu = g_be->create_shader_program(NEUI_SHADER_LANG_AGSL, agsl.data(), agsl.size());
    if (!c.gpu) { say("FAIL: generated %s: no GPU program", name); ++g_failures; continue; }
    nsl::Draw d;
    d.x = 3.0f; d.y = 2.0f; d.w = 96.0f; d.h = 64.0f; d.scale = 1.0f;
    nsl::Placement pl;
    const std::vector<uint8_t> cpu_px = cpu_image(*c.prog, d, pl);
    long noise = 0;
    std::vector<uint8_t> px;
    if (!frame3(ctx, [&] { return gpu_draw(ctx, c, d); }, px, noise)) {
      say("FAIL: generated %s not drawn", name);
      ++g_failures;
    } else {
      Stats st = compare(px, cpu_px, pl);
      pixels += st.total;
      ++ran;
      if (!st.ok()) {
        ++failed;
        if (!report_only()) ++g_failures;
        say("FAIL: generated %s differs (max %d):\n  r: %s\n  g: %s\n  b: %s", name, st.maxd, e[0].c_str(),
            e[1].c_str(), e[2].c_str());
      }
    }
    g_be->destroy_shader_program(c.gpu);
  }
  say("generated expressions: %d programs (%d expressions) compared on the GPU, %d over the cost limit "
      "(CPU, skipped), %d differ, %ld pixels",
      ran, ran * 3, cpu, failed, pixels);
  check(ran >= programs * 3 / 4, "most generated programs run on the GPU");
}

void compile_table(neui_render_ctx_t ctx)
{
  neui_hwui_backend::set_scale(ctx, 1.0f);
  unsigned seed = unsigned(std::chrono::steady_clock::now().time_since_epoch().count() / 1000) % 1000000u;
  if (const char* e = std::getenv("NEUI_SMOKE_SEED")) seed = unsigned(std::atoi(e));  // same text as a run before
  struct P { std::string name, src; };
  std::vector<P> progs;
  for (const Src& c : k_corpus) progs.push_back({ c.name, c.text });
  for (const Src& c : k_textured) progs.push_back({ c.name, c.text });
  for (const Src& c : k_coverage) progs.push_back({ c.name, c.text });
  const size_t n_named = progs.size();
  const Bitmap bm = make_bitmap(64, 64, 99u);
  const char* kinds[] = { "arith", "div", "trig", "all" };
  const int sizes[] = { 1, 2, 4, 8, 16 };
  for (const char* k : kinds)
    for (int n : sizes) {
      if (!std::strcmp(k, "all") && n > 8) continue;  // measured by review: x16 3.8 s
      progs.push_back({ std::string(k) + "x" + std::to_string(n), probe_body(k, n, seed) });
    }
  say("| program | agsl_cost | AGSL chars | pixel ops | cold first frame ms | warm frame ms |");
  say("|---|---|---|---|---|---|");
  int idx = 0;
  for (P& pr : progs) {
    // Unique per run: the corpus gets the seed through a renamed uniform default.
    std::string src = pr.src;
    if (idx < int(n_named)) {
      // A literal that survives into the AGSL text: (p.x + k) - k.
      char extra[120];
      std::snprintf(extra, sizeof extra, "vec4 main(vec2 p) {\n  p.x = (p.x + %u.0e-9) - %u.0e-9;",
                    seed + unsigned(idx), seed + unsigned(idx));
      const size_t at = src.find("vec4 main(vec2 p) {");
      if (at != std::string::npos) src.replace(at, std::strlen("vec4 main(vec2 p) {"), extra);
    }
    ++idx;
    nsl::CompileResult r = nsl::compile(src.data(), src.size(), pr.name.c_str());
    if (!r.program) { say("%s: %s", pr.name.c_str(), r.error.c_str()); continue; }
    // Draw it regardless of the limit: this measures where the limit belongs.
    // Over the limit too: this measures where the limit belongs.
    const bool over = nsl::agsl_cost(*r.program) > nsl::k_agsl_max_cost;
    const std::string agsl = nsl::agsl_text(*r.program);
    if (agsl.empty()) continue;
    void* prog = g_be->create_shader_program(NEUI_SHADER_LANG_AGSL, agsl.data(), agsl.size());
    if (!prog) { say("%s: not made", pr.name.c_str()); continue; }
    Case c;
    c.prog = r.program;
    c.gpu = prog;
    for (size_t k = 0; k < nsl::samplers(*r.program).size(); ++k) c.tex.push_back(desc_of(bm, 500 + k));
    nsl::Draw d;
    d.w = d.h = 64.0f;
    double ms[2] = { 0, 0 };
    std::vector<uint8_t> px;
    for (int k = 0; k < 2; ++k) {
      drain();
      g_be->begin_frame(ctx, 0);
      gpu_draw(ctx, c, d);
      const auto t0 = std::chrono::steady_clock::now();
      g_be->end_frame(ctx);
      read_frame(px);
      ms[k] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
    say("| %s | %zu%s | %zu | %d | %.1f | %.1f |", pr.name.c_str(), nsl::agsl_cost(*r.program), over ? " (CPU)" : "",
        agsl.size(), nsl::stats(*r.program).pixel_ops, ms[0], ms[1]);
    g_be->destroy_shader_program(prog);
  }
}

// ---- Warming a program off the frame (NEUI_SMOKE_WARMUP, report only) -------
//
// Whether the first-use compile can be taken off the frame path as D2D does
// (CPU image until the GPU program is ready): the program is drawn once on a
// throwaway HardwareRenderer (ShaderSmokeSurface.warm, not waiting for the
// draw), then a cheap frame of the real target is presented at once. HWUI
// has one RenderThread per process; if the cheap frame waits for the warm-up
// draw, the stall is only moved, not removed.
void warmup_experiment(neui_render_ctx_t ctx)
{
  neui_hwui_backend::set_scale(ctx, 1.0f);
  jclass sc = g_env->GetObjectClass(g_surface);
  jmethodID warm = g_env->GetStaticMethodID(sc, "warm", "(Ljava/lang/String;II)J");
  jmethodID done = g_env->GetStaticMethodID(sc, "warmDone", "()V");
  const unsigned seed = unsigned(std::chrono::steady_clock::now().time_since_epoch().count() / 1000) % 1000000u;
  std::vector<uint8_t> px;
  say("| program | warm-up call ms | next cheap frame of the target, end_frame to image ms | that frame alone (baseline) ms | program's own first frame after it ms |");
  say("|---|---|---|---|---|");
  int idx = 0;
  for (const Src& c : k_corpus) {
    std::string src = c.text;
    char extra[120];
    std::snprintf(extra, sizeof extra, "vec4 main(vec2 p) {\n  p.x = (p.x + %u.0e-9) - %u.0e-9;", seed + unsigned(idx),
                  seed + unsigned(idx));
    ++idx;
    const size_t at = src.find("vec4 main(vec2 p) {");
    if (at != std::string::npos) src.replace(at, std::strlen("vec4 main(vec2 p) {"), extra);
    nsl::CompileResult r = nsl::compile(src.data(), src.size(), c.name);
    if (!r.program) continue;
    const std::string agsl = nsl::emit_agsl(*r.program);
    if (agsl.empty()) continue;
    // Baseline: a cheap frame.
    auto cheap = [&]() {
      drain();
      g_be->begin_frame(ctx, 0);
      g_be->fill_rect(ctx, 0, 0, 8, 8, 0xFF00FF00u);
      const auto t0 = std::chrono::steady_clock::now();
      g_be->end_frame(ctx);
      read_frame(px);
      return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    };
    const double base = cheap();
    {
      jstring js = g_env->NewStringUTF(agsl.c_str());
      const jlong ns = g_env->CallStaticLongMethod(sc, warm, js, jint(nsl::gpu_constant_count(*r.program)),
                                                   jint(nsl::samplers(*r.program).size()));
      g_env->DeleteLocalRef(js);
      if (g_env->ExceptionCheck()) { g_env->ExceptionDescribe(); g_env->ExceptionClear(); continue; }
      const double after = cheap();
      void* prog = g_be->create_shader_program(NEUI_SHADER_LANG_AGSL, agsl.data(), agsl.size());
      Case cs;
      cs.prog = r.program;
      cs.gpu = prog;
      nsl::Draw d;
      d.w = d.h = 64.0f;
      drain();
      g_be->begin_frame(ctx, 0);
      gpu_draw(ctx, cs, d);
      const auto t0 = std::chrono::steady_clock::now();
      g_be->end_frame(ctx);
      read_frame(px);
      const double own = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      say("| %s | %.1f | %.1f | %.1f | %.1f |", c.name, double(ns) / 1e6, after, base, own);
      if (prog) g_be->destroy_shader_program(prog);
    }
  }
  g_env->CallStaticVoidMethod(sc, done);
}

void run_smoke(int sdk)
{
  g_be = neui_hwui_backend::get_backend();
  check(g_be && g_be->create_shader_program && g_be->draw_shader_program && g_be->draw_shader_program_textured &&
            g_be->shader_program_language,
        "the backend has the GPU shader slots");
  if (!g_be || !g_be->shader_program_language) return;
  check(g_be->shader_program_language() == NEUI_SHADER_LANG_AGSL, "the backend's shader language is AGSL");

  // The wrong language is refused everywhere.
  check(g_be->create_shader_program(NEUI_SHADER_LANG_HLSL_D2D, "x", 1) == nullptr, "HLSL is refused");

  if (sdk < 33) {
    nsl::CompileResult r = nsl::compile(k_corpus[0].text, std::strlen(k_corpus[0].text), "x");
    const std::string agsl = nsl::emit_agsl(*r.program);
    check(g_be->create_shader_program(NEUI_SHADER_LANG_AGSL, agsl.data(), agsl.size()) == nullptr,
          "below API 33 every program is declined (CPU executor)");
    say("SKIP: API %d has no RuntimeShader", sdk);
    return;
  }

  // The window context: a NeuiSurfaceTarget over an ImageReader.
  jclass sc = g_env->GetObjectClass(g_surface);
  jfieldID f_target = g_env->GetFieldID(sc, "target", "Lorg/neui/NeuiSurfaceTarget;");
  jobject target = g_env->NewGlobalRef(g_env->GetObjectField(g_surface, f_target));
  neui_render_ctx_t ctx = g_be->create_context(target, uint32_t(g_w), uint32_t(g_h));
  check(ctx != nullptr, "create_context over the test surface");
  if (!ctx) return;
  std::vector<uint8_t> target_px;

  // A first frame binds the renderer.
  g_be->begin_frame(ctx, 0x00000000u);
  g_be->end_frame(ctx);
  check(present_ok(ctx) && read_frame(target_px), "a first frame reaches the ImageReader");
  check(neui_hwui_backend::last_frame_hardware(ctx), "recorded into a hardware-accelerated canvas");
  if (std::getenv("NEUI_SMOKE_WARMUP")) {
    warmup_experiment(ctx);
    g_be->destroy_context(ctx);
    g_env->DeleteGlobalRef(target);
    return;
  }
  if (std::getenv("NEUI_SMOKE_OPCAL")) {
    g_read_ms = 120000;
    opcal_table(ctx);
    g_be->destroy_context(ctx);
    g_env->DeleteGlobalRef(target);
    return;
  }
  if (std::getenv("NEUI_SMOKE_COMPILE")) {
    g_read_ms = 120000;
    compile_table(ctx);
    g_be->destroy_context(ctx);
    g_env->DeleteGlobalRef(target);
    return;
  }
  if (std::getenv("NEUI_SMOKE_GEN_ONLY")) {
    generated_check(ctx);
    g_be->destroy_context(ctx);
    g_env->DeleteGlobalRef(target);
    return;
  }
  if (const char* e = std::getenv("NEUI_SMOKE_EXPERIMENT")) {
    experiment(ctx, e);
    g_be->destroy_context(ctx);
    g_env->DeleteGlobalRef(target);
    return;
  }

  if (report_only())
    say("REPORT-ONLY (NEUI_ANDROID_SHADER_SMOKE_REPORT_ONLY): GPU pixels against the CPU are printed, not asserted");
  generated_check(ctx);

  std::vector<Case> cases, textured;
  for (const Src& s : k_corpus) {
    Case c;
    if (make_case(s, c)) cases.push_back(c);
  }
  for (const Src& s : k_coverage) {
    Case c;
    if (make_case(s, c)) cases.push_back(c);
  }
  for (const Src& s : k_nan) {
    Case c;
    if (make_case(s, c)) cases.push_back(c);
  }
  for (const Src& s : k_bits) {
    Case c;
    const bool report = std::strstr(s.name, "outside") != nullptr || std::strstr(s.name, "denormal") != nullptr;
    if (make_case(s, c)) {
      c.report_only = report;
      cases.push_back(c);
    }
  }
  // Over the compile-cost limit (agsl_cost): the library keeps it on the CPU.
  const std::string big = probe_body("all", 4, 0u);
  const Src big_src = { "big_over_limit", big.c_str() };
  {
    Case c;
    if (make_case(big_src, c)) {
      check(!c.reason.empty() && c.reason.find("too large") != std::string::npos,
            "a program over the compile-cost limit stays on the CPU");
      cases.push_back(c);
    }
  }
  // Bitmaps: two random ones (ids 1, 2), and the example's baked textures.
  const Bitmap bm_a = make_bitmap(13, 9, 0x9E3779B9u), bm_b = make_bitmap(37, 23, 12345u);
  const Bitmap normals = bake(k_normal_bake, 128, 128), ramp = bake(k_ramp, 256, 1);
  const Bitmap tile = make_bitmap(128, 128, 4242u);
  for (const Src& s : k_textured) {
    Case c;
    if (!make_case(s, c)) continue;
    if (!std::strcmp(s.name, "ex_lit_knob")) c.tex.push_back(desc_of(normals, 20));
    else if (!std::strcmp(s.name, "ex_water")) c.tex.push_back(desc_of(tile, 21));
    else if (!std::strcmp(s.name, "ex_meter")) c.tex.push_back(desc_of(ramp, 22));
    else {
      c.tex.push_back(desc_of(bm_a, 1));
      if (nsl::samplers(*c.prog).size() > 1) c.tex.push_back(desc_of(bm_b, 2));
    }
    textured.push_back(c);
  }
  // The sampler special cases below need a GPU program that returns whole
  // texels: tex_nearest (tex_copy, the linear one, is over the cost limit).
  const Case* tex0 = nullptr;
  for (const Case& c : textured)
    if (!std::strcmp(c.name, "tex_nearest") && c.gpu) tex0 = &c;
  check(tex0 != nullptr, "tex_nearest runs on the GPU (the sampler special cases use it)");

  say("");
  header();
  const float scales[] = { 1.0f, 1.5f, 2.0f, 2.625f };
  const float origins[][2] = { { 3.0f, 2.0f }, { 3.5f, 2.25f }, { 2.2f, 1.7f } };
  const float lw = 96.0f, lh = 64.0f;
  std::vector<Stats> per_case(cases.size()), per_tex(textured.size());
  for (float s : scales) {
    neui_hwui_backend::set_scale(ctx, s);
    for (size_t k = 0; k < cases.size(); ++k) {
      const Case& c = cases[k];
      if (!c.gpu) continue;
      Stats all;
      for (const auto& o : origins) {
        nsl::Draw d;
        d.x = o[0]; d.y = o[1]; d.w = lw; d.h = lh; d.scale = s; d.time = 1.3f;
        nsl::Placement pl;
        const std::vector<uint8_t> cpu = cpu_image(*c.prog, d, pl);
        long noise = 0;
        if (!frame3(ctx, [&] { return gpu_draw(ctx, c, d); }, target_px, noise)) {
          say("FAIL: %s not drawn or not read back", c.name);
          ++g_failures;
          continue;
        }
        g_diag_prog = c.prog.get();
        g_diag_draw = &d;
        g_diag_left = std::getenv("NEUI_SMOKE_DIAG") ? 3 : 0;
        Stats st = compare(target_px, cpu, pl);
        g_diag_prog = nullptr;
        st.noise = noise;
        all.add(st);
      }
      char what[64];
      std::snprintf(what, sizeof what, "%s @%.3gx", c.name, double(s));
      row(what, all, !c.report_only);
      per_case[k].add(all);
    }

    // Two draws of one program in one frame, different uniforms and places.
    {
      const Case& c = cases[0];  // ring_glow
      float u1[5] = { 0.2f, 0.2f, 0.7f, 1.0f, 1.0f }, u2[5] = { 0.9f, 1.0f, 0.3f, 0.1f, 1.0f };
      nsl::Draw a, b;
      a.x = 1.0f; a.y = 1.0f; a.w = 48.0f; a.h = 48.0f; a.scale = s; a.uniforms = u1;
      b = a; b.x = 55.5f; b.uniforms = u2;
      nsl::Placement pa, pb;
      const std::vector<uint8_t> ca = cpu_image(*c.prog, a, pa), cbm = cpu_image(*c.prog, b, pb);
      long noise = 0;
      Stats st;
      if (frame3(ctx, [&] { return gpu_draw(ctx, c, a) && gpu_draw(ctx, c, b); }, target_px, noise)) {
        st = compare(target_px, ca, pa, false);
        st.add(compare(target_px, cbm, pb, false));
        st.noise = noise;
      }
      char what[64];
      std::snprintf(what, sizeof what, "two draws, one frame @%.3gx", double(s));
      row(what, st);
    }

    // A pushed clip: only its inside is drawn.
    {
      const Case& c = cases[1];  // plasma
      nsl::Draw d;
      d.x = 4.0f; d.y = 4.0f; d.w = lw; d.h = lh; d.scale = s;
      nsl::Placement pl;
      std::vector<uint8_t> cpu = cpu_image(*c.prog, d, pl);
      // On whole device px at every scale tested (8 logical px = 21 at 2.625).
      const float cx = 24.0f, cy = 8.0f, cw = 40.0f, ch = 32.0f;
      // The clip's device edges; a pixel is inside when its centre is.
      for (int y = 0; y < pl.h; ++y)
        for (int x = 0; x < pl.w; ++x) {
          const float gx = float(pl.x + x) + 0.5f, gy = float(pl.y + y) + 0.5f;
          if (gx < cx * s || gx > (cx + cw) * s || gy < cy * s || gy > (cy + ch) * s)
            std::memset(&cpu[(size_t(y) * size_t(pl.w) + size_t(x)) * 4], 0, 4);
        }
      long noise = 0;
      Stats st;
      if (frame3(ctx, [&] {
            g_be->push_clip(ctx, cx, cy, cw, ch);
            const bool ok = gpu_draw(ctx, c, d);
            g_be->pop_clip(ctx);
            return ok;
          }, target_px, noise)) {
        st = compare(target_px, cpu, pl);
        st.noise = noise;
      }
      char what[64];
      std::snprintf(what, sizeof what, "pushed clip @%.3gx", double(s));
      row(what, st);
    }

    // The alpha stack: half opacity (the CPU image's bytes halved, rounded).
    {
      const Case& c = cases[0];
      nsl::Draw d;
      d.x = 4.0f; d.y = 4.0f; d.w = lw; d.h = lh; d.scale = s;
      nsl::Placement pl;
      std::vector<uint8_t> cpu = cpu_image(*c.prog, d, pl);
      for (uint8_t& v : cpu) v = uint8_t(std::lround(v * 0.5));
      long noise = 0;
      Stats st;
      if (frame3(ctx, [&] {
            g_be->push_alpha(ctx, 0.5f);
            const bool ok = gpu_draw(ctx, c, d);
            g_be->pop_alpha(ctx);
            return ok;
          }, target_px, noise)) {
        st = compare(target_px, cpu, pl);
        st.noise = noise;
      }
      char what[64];
      std::snprintf(what, sizeof what, "alpha 0.5 @%.3gx", double(s));
      row(what, st);
    }

    // Programs that sample, at every origin.
    for (size_t k = 0; k < textured.size(); ++k) {
      const Case& c = textured[k];
      if (!c.gpu) continue;
      std::vector<nsl::Texture> tx;
      for (const auto& td : c.tex) tx.push_back(texture_of(td));
      Stats all;
      for (const auto& o : origins) {
        nsl::Draw d;
        d.x = o[0]; d.y = o[1]; d.w = lw; d.h = lh; d.scale = s; d.time = 2.7f;
        d.textures = tx.data();
        d.texture_count = int(tx.size());
        nsl::Placement pl;
        const std::vector<uint8_t> cpu = cpu_image(*c.prog, d, pl);
        long noise = 0;
        if (!frame3(ctx, [&] { return gpu_draw(ctx, c, d); }, target_px, noise)) {
          say("FAIL: %s not drawn or not read back", c.name);
          ++g_failures;
          continue;
        }
        Stats st = compare(target_px, cpu, pl);
        st.noise = noise;
        all.add(st);
      }
      char what[64];
      std::snprintf(what, sizeof what, "%s @%.3gx", c.name, double(s));
      row(what, all);
      per_tex[k].add(all);
    }

    // A bitmap drawn 1:1 at its own scale, on whole device px: exact.
    if (tex0) {
      const Case& c = *tex0;
      const Bitmap big = make_bitmap(uint32_t(std::lround(80.0f * s)), uint32_t(std::lround(60.0f * s)), 777u);
      Case one = c;
      one.tex = { desc_of(big, 10 + uint64_t(s * 1000.0f)) };
      const nsl::Texture t = texture_of(one.tex[0], s);
      nsl::Draw d;
      d.x = 8.0f; d.y = 8.0f; d.w = 80.0f; d.h = 60.0f; d.scale = s;  // whole device px at every scale
      d.textures = &t;
      d.texture_count = 1;
      nsl::Placement pl;
      const std::vector<uint8_t> cpu = cpu_image(*c.prog, d, pl);
      long noise = 0;
      Stats st;
      if (frame3(ctx, [&] { return gpu_draw(ctx, one, d); }, target_px, noise)) {
        st = compare(target_px, cpu, pl);
        st.noise = noise;
      }
      char what[64];
      std::snprintf(what, sizeof what, "copy 1:1 @%.3gx", double(s));
      row(what, st);
      check(st.maxd == 0, "a 1:1 copy is exact on the GPU");
    }

    // New pixels under a new id; two bitmaps in one frame; an unbound sampler.
    if (tex0) {
      const Case& c = *tex0;
      Bitmap changed = bm_a;
      for (size_t i = 0; i < changed.px.size(); i += 4) changed.px[i + 3] = changed.px[i + 1] = 255;
      Case next = c;
      next.tex = { desc_of(changed, 3) };
      Case none = c;
      none.tex = { neui_shader_texture_desc_t{} };
      const nsl::Texture t = texture_of(next.tex[0]);
      nsl::Draw d;
      d.x = 4.0f; d.y = 4.0f; d.w = lw; d.h = lh; d.scale = s;
      d.textures = &t;
      d.texture_count = 1;
      nsl::Placement pl;
      const std::vector<uint8_t> cpu = cpu_image(*c.prog, d, pl);
      long noise = 0;
      Stats st;
      g_be->begin_frame(ctx, 0x00000000u);
      gpu_draw(ctx, c, d);
      g_be->end_frame(ctx);
      read_frame(target_px);
      if (frame3(ctx, [&] { return gpu_draw(ctx, next, d); }, target_px, noise)) {
        st = compare(target_px, cpu, pl);
        st.noise = noise;
      }
      char what[64];
      std::snprintf(what, sizeof what, "new content id @%.3gx", double(s));
      row(what, st);

      const nsl::Texture ta = texture_of(c.tex[0]);
      nsl::Draw a = d, b = d;
      a.w = b.w = 48.0f;
      a.textures = &ta;
      b.x = 55.5f;
      nsl::Placement pa, pb;
      const std::vector<uint8_t> ca = cpu_image(*c.prog, a, pa), cbm = cpu_image(*c.prog, b, pb);
      Stats st2;
      if (frame3(ctx, [&] { return gpu_draw(ctx, c, a) && gpu_draw(ctx, next, b); }, target_px, noise)) {
        st2 = compare(target_px, ca, pa, false);
        st2.add(compare(target_px, cbm, pb, false));
        st2.noise = noise;
      }
      std::snprintf(what, sizeof what, "two bitmaps, one frame @%.3gx", double(s));
      row(what, st2);

      d.textures = nullptr;
      d.texture_count = 0;
      const std::vector<uint8_t> clear = cpu_image(*c.prog, d, pl);
      Stats st3;
      if (frame3(ctx, [&] { return gpu_draw(ctx, none, d); }, target_px, noise)) {
        st3 = compare(target_px, clear, pl);
        st3.noise = noise;
      }
      std::snprintf(what, sizeof what, "unbound sampler @%.3gx", double(s));
      row(what, st3);
    }
  }

  // More bitmaps than the backend keeps (32 MiB): every draw still samples
  // its own pixels.
  if (tex0) {
    neui_hwui_backend::set_scale(ctx, 1.0f);
    Stats st;
    for (uint32_t k = 0; k < 12; ++k) {  // 12 x 4 MiB
      const Bitmap bm = make_bitmap(1024, 1024, 1000u + k);
      Case c = *tex0;
      c.tex = { desc_of(bm, 100 + k) };
      const nsl::Texture t = texture_of(c.tex[0]);
      nsl::Draw d;
      d.w = d.h = 64.0f;
      d.textures = &t;
      d.texture_count = 1;
      nsl::Placement pl;
      const std::vector<uint8_t> cpu = cpu_image(*c.prog, d, pl);
      long noise = 0;
      if (frame3(ctx, [&] { return gpu_draw(ctx, c, d); }, target_px, noise)) {
        Stats one = compare(target_px, cpu, pl);
        one.noise = noise;
        st.add(one);
      }
    }
    row("12 bitmaps of 4 MiB", st);
  }

  // ---- A partial frame, and a program destroyed under a retained node -------
  if (cases.size() > 1 && cases[0].gpu && cases[1].gpu) {
    neui_hwui_backend::set_scale(ctx, 1.0f);
    const Case& ring = cases[0];
    const Case& plasma = cases[1];
    nsl::Draw a, b;
    a.x = 2.0f; a.y = 2.0f; a.w = 96.0f; a.h = 64.0f; a.scale = 1.0f;
    b = a; b.x = 120.0f;
    nsl::Placement pa, pb;
    const std::vector<uint8_t> ca = cpu_image(*ring.prog, a, pa), cbm = cpu_image(*plasma.prog, b, pb);
    // Full frame: ring at a, and 400 small rects below everything else, so
    // base is the expensive node and the patch pool's cost bound lets the
    // partial frames below through (patch_pool_android.h).
    g_be->begin_frame(ctx, 0x00000000u);
    gpu_draw(ctx, ring, a);
    for (int i = 0; i < 400; ++i) g_be->fill_rect(ctx, float(i % 100) * 3.0f, 200.0f + float(i / 100) * 3.0f, 2.0f, 2.0f, 0xFF336699u);
    g_be->end_frame(ctx);
    read_frame(target_px);
    // Partial frame: plasma at b, damage = b's rect (and the host clears it).
    const float dmg[4] = { b.x, b.y, b.w, b.h };
    const bool partial = g_be->set_frame_damage(ctx, dmg, 1);
    check(partial, "set_frame_damage accepts a partial frame after a full one");
    g_be->begin_frame(ctx, 0x00000000u);
    g_be->push_clip(ctx, b.x, b.y, b.w, b.h);
    gpu_draw(ctx, plasma, b);
    g_be->pop_clip(ctx);
    g_be->end_frame(ctx);
    check(present_ok(ctx) && read_frame(target_px), "the partial frame is presented");
    Stats st = compare(target_px, ca, pa, false);
    st.add(compare(target_px, cbm, pb, false));
    row("partial frame (patch node)", st);

    // The ring's program goes while base still draws it: another partial
    // frame elsewhere must still show the ring, from base's display list.
    void* ring_gpu = cases[0].gpu;
    cases[0].gpu = nullptr;
    g_be->destroy_shader_program(ring_gpu);
    jclass rt = g_env->FindClass("java/lang/Runtime");
    jmethodID get_rt = g_env->GetStaticMethodID(rt, "getRuntime", "()Ljava/lang/Runtime;");
    jmethodID gc = g_env->GetMethodID(rt, "gc", "()V");
    jobject runtime = g_env->CallStaticObjectMethod(rt, get_rt);
    for (int i = 0; i < 3; ++i) {
      g_env->CallVoidMethod(runtime, gc);
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    jclass ss = g_env->GetObjectClass(g_surface);
    jmethodID live = g_env->GetStaticMethodID(ss, "liveShaderPrograms", "()J");
    const long before = long(g_env->CallStaticLongMethod(ss, live));
    nsl::Draw b2 = b;
    b2.uniforms = nullptr;
    const float dmg2[4] = { b.x, b.y + 80.0f, b.w, b.h };
    b2.y = b.y + 80.0f;
    nsl::Placement pb2;
    const std::vector<uint8_t> cb2 = cpu_image(*plasma.prog, b2, pb2);
    check(g_be->set_frame_damage(ctx, dmg2, 1), "a second partial frame");
    g_be->begin_frame(ctx, 0x00000000u);
    gpu_draw(ctx, plasma, b2);
    g_be->end_frame(ctx);
    check(present_ok(ctx) && read_frame(target_px), "presented after the program went");
    Stats st2 = compare(target_px, ca, pa, false);
    row("destroyed program, base keeps it", st2);
    Stats st3 = compare(target_px, cbm, pb, false);
    st3.add(compare(target_px, cb2, pb2, false));
    row("two patches over base", st3);
    say("programs alive in Java after the destroy: %ld (of %zu made)", before, cases.size() + textured.size());
  }

  // ---- The host's own path, an opaque background, the cost limit -----------
  // shader_paint (hosts/shared/shader_layer.h) as a SHADER layer and draw()
  // call it: ShaderCache makes the program in the language the backend names,
  // places the layer on the device grid and draws it - or the CPU image.
  {
    jclass ss = g_env->GetObjectClass(g_surface);
    jmethodID live = g_env->GetStaticMethodID(ss, "liveShaderPrograms", "()J");
    neui_detail::ShaderCache cache;
    neui_painter pnt{ g_be, ctx, nullptr, nullptr, 1.0f, nullptr };
    auto host_case = [&](const Case& c, float scale, uint32_t clear, bool expect_gpu, const char* what) {
      neui_hwui_backend::set_scale(ctx, scale);
      neui_detail::ShaderAsset sa;
      sa.program = c.prog;
      sa.uid = neui_detail::next_shader_uid();
      const long before = long(g_env->CallStaticLongMethod(ss, live));
      nsl::Draw d;
      d.x = 8.0f; d.y = 8.0f; d.w = 64.0f; d.h = 48.0f; d.scale = scale;  // whole device px at 1 and 2.625
      nsl::Placement pl;
      std::vector<uint8_t> cpu = cpu_image(*c.prog, d, pl);
      std::vector<uint8_t> want;
      bool drew = false;
      // The expected frame: the CPU image blended over the background by the
      // backend's own bitmap draw (1:1 on whole device px), as the CPU path
      // draws it.
      void* bmp = g_be->create_bitmap(ctx, uint32_t(pl.w), uint32_t(pl.h), cpu.data(), scale);
      g_be->begin_frame(ctx, clear);
      g_be->draw_bitmap(ctx, bmp, 0, 0, 0, 0, float(pl.x) / scale, float(pl.y) / scale, float(pl.w) / scale,
                        float(pl.h) / scale, 0xFFFFFFFFu);
      g_be->end_frame(ctx);
      read_frame(want);
      g_be->destroy_bitmap(ctx, bmp);
      g_be->begin_frame(ctx, clear);
      drew = neui_detail::shader_paint(&pnt, sa, cache, d.x, d.y, d.w, d.h, 1.0f, 0.0f, nullptr);
      g_be->end_frame(ctx);
      read_frame(target_px);
      const long after = long(g_env->CallStaticLongMethod(ss, live));
      Stats st;
      long diff = 0;
      int maxd = 0;
      for (size_t i = 0; i < target_px.size(); i += 4) {
        int dd = 0;
        for (int k = 0; k < 4; ++k) dd = std::max(dd, std::abs(int(target_px[i + k]) - int(want[i + k])));
        diff += dd != 0;
        maxd = std::max(maxd, dd);
      }
      st.total = long(target_px.size() / 4);
      st.maxd = maxd;
      st.hist[0] = st.total - diff;
      st.hist[1] = diff;
      say("%s: drawn %d, programs %ld -> %ld, %ld px differ from the CPU image's frame", what, drew ? 1 : 0, before,
          after, diff);
      row(what, st);
      check(drew, "shader_paint drew it");
      check(expect_gpu ? after == before + 1 : after == before,
            expect_gpu ? "shader_paint made one GPU program" : "no GPU program made (CPU image)");
    };
    if (!cases.empty() && cases[0].reason.empty()) {
      host_case(cases[0], 1.0f, 0x00000000u, true, "host path, GPU @1x");
      host_case(cases[0], 2.625f, 0x00000000u, true, "host path, GPU @2.625x");
      host_case(cases[0], 1.0f, 0xFF336699u, true, "host path over opaque @1x");
    }
    for (const Case& c : cases)
      if (!std::strcmp(c.name, "big_over_limit")) host_case(c, 1.0f, 0xFF336699u, false, "host path, over the limit");
    cache.clear(g_be);
  }

  // ---- Failures: a program that does not compile, a draw that fails -------
  {
    neui_hwui_backend::set_scale(ctx, 1.0f);
    const char bad_src[] = "half4 main(float2 xy) { return undefined_thing; }";
    check(g_be->create_shader_program(NEUI_SHADER_LANG_AGSL, bad_src, sizeof bad_src - 1) == nullptr,
          "AGSL that does not compile: no program (the host draws the CPU image)");
    // Compiles, but lacks the uniforms the backend sets: the draw throws on
    // the Java side. The frame is not presented and the program stays on the
    // CPU from then on.
    const char odd_src[] = "uniform float4 n_c[2];\nhalf4 main(float2 xy) { return half4(n_c[0]); }";
    void* odd = g_be->create_shader_program(NEUI_SHADER_LANG_AGSL, odd_src, sizeof odd_src - 1);
    check(odd != nullptr, "a program without n_k is made");
    if (odd) {
      float k[8] = { 0, 0, 16, 16, 1, 0, 1, 0 };
      g_be->begin_frame(ctx, 0x00000000u);
      const bool recorded = g_be->draw_shader_program(ctx, odd, 0, 0, 16, 16, k, 8);
      g_be->end_frame(ctx);
      check(recorded, "its first draw is recorded");
      check(neui_hwui_backend::last_present_status(ctx) == neui_hwui_backend::present_dropped,
            "a frame whose shader draw failed is not presented (repainted)");
      g_be->begin_frame(ctx, 0x00000000u);
      check(!g_be->draw_shader_program(ctx, odd, 0, 0, 16, 16, k, 8),
            "the program that failed is declined from then on (CPU image)");
      g_be->end_frame(ctx);
      check(present_ok(ctx), "the next frame is presented");
      g_be->destroy_shader_program(odd);
    }
  }

  // An off-screen context never takes a GPU program (software canvas).
  {
    neui_render_ctx_t off = g_be->create_offscreen_context(64, 64, 1.0f);
    const Case* c = nullptr;
    for (const Case& k : cases) if (k.gpu) { c = &k; break; }
    if (off && c) {
      nsl::Draw d;
      d.w = d.h = 16.0f;
      g_be->begin_frame(off, 0);
      check(!gpu_draw(off, *c, d), "an off-screen context declines a GPU draw");
      g_be->end_frame(off);
    }
    if (off) g_be->destroy_context(off);
  }

  // ---- Timing, report only --------------------------------------------------
  {
    neui_hwui_backend::set_scale(ctx, 1.0f);
    const Case* pl_case = cases.size() > 1 && cases[1].gpu ? &cases[1] : nullptr;
    if (pl_case) {
      nsl::Draw d;
      d.w = d.h = 240.0f;
      const int frames = 60;
      drain();
      const auto t0 = std::chrono::steady_clock::now();
      for (int i = 0; i < frames; ++i) {
        g_be->begin_frame(ctx, 0x00000000u);
        gpu_draw(ctx, *pl_case, d);
        g_be->end_frame(ctx);
        drain();
      }
      read_frame(target_px);
      const double gpu_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
      std::vector<uint8_t> px(240 * 240 * 4);
      const auto t1 = std::chrono::steady_clock::now();
      for (int i = 0; i < 20; ++i) nsl::execute(*pl_case->prog, d, px.data(), 240 * 4);
      const double cpu_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count() / 20;
      say("plasma 240x240 px per frame (present + sync, end to end): GPU %.3f ms, CPU executor %.3f ms", gpu_ms,
          cpu_ms);
    }
  }

  // ---- The GPU path going away under a recorded frame (last: the surface
  // keeps its CPU producer from here on) --------------------------------------
  // A frame whose shader draw was recorded for the GPU, then drawn in
  // software (the fallback came in between - forced here through the
  // target's software switch): the replay cannot draw the RuntimeShader, the
  // frame is reported not presented (so the platform repaints in full), and
  // the next frame's shader draws are declined (the host draws the CPU
  // executor's image).
  if (cases.size() > 1 && cases[1].gpu) {
    neui_hwui_backend::set_scale(ctx, 1.0f);
    jclass tc = g_env->FindClass("org/neui/NeuiSurfaceTarget");
    jfieldID f_sw = tc ? g_env->GetStaticFieldID(tc, "forceSoftware", "Z") : nullptr;
    if (f_sw) {
      nsl::Draw d;
      d.w = 64.0f; d.h = 48.0f;
      g_be->begin_frame(ctx, 0x00000000u);
      const bool drew = gpu_draw(ctx, cases[1], d);
      g_env->SetStaticBooleanField(tc, f_sw, JNI_TRUE);
      g_be->end_frame(ctx);
      check(drew, "the draw was recorded for the GPU");
      check(neui_hwui_backend::last_present_status(ctx) == neui_hwui_backend::present_dropped,
            "drawn in software after all: reported not presented");
      g_be->begin_frame(ctx, 0x00000000u);
      check(!gpu_draw(ctx, cases[1], d), "on the software path the next frame's GPU draw is declined");
      g_be->end_frame(ctx);
      check(present_ok(ctx), "the software frame is presented");
      g_env->SetStaticBooleanField(tc, f_sw, JNI_FALSE);
    } else {
      g_env->ExceptionClear();
      check(false, "NeuiSurfaceTarget.forceSoftware found");
    }
  }

  // ---- Summary per shader ----------------------------------------------------
  say("");
  say("Summary over every scale and origin:");
  g_table.clear();
  header();
  for (size_t k = 0; k < cases.size(); ++k) {
    if (!cases[k].reason.empty()) {
      say("| %-30s | CPU: %s |", cases[k].name, cases[k].reason.c_str());
      continue;
    }
    row(cases[k].name, per_case[k], !cases[k].report_only);
  }
  for (size_t k = 0; k < textured.size(); ++k) {
    if (!textured[k].reason.empty()) {
      say("| %-30s | CPU: %s |", textured[k].name, textured[k].reason.c_str());
      continue;
    }
    row(textured[k].name, per_tex[k]);
  }
  // row() counted failures again; the per-scale rows already did (neither
  // counts in report-only mode).
  for (size_t k = 0; k < cases.size() && !report_only(); ++k)
    if (cases[k].reason.empty() && !cases[k].report_only && !per_case[k].ok()) --g_failures;
  for (size_t k = 0; k < textured.size() && !report_only(); ++k)
    if (textured[k].reason.empty() && !per_tex[k].ok()) --g_failures;

  for (Case& c : cases) if (c.gpu) g_be->destroy_shader_program(c.gpu);
  for (Case& c : textured) if (c.gpu) g_be->destroy_shader_program(c.gpu);
  g_be->destroy_context(ctx);
  g_env->DeleteGlobalRef(target);
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*)
{
  JNIEnv* env = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
  if (!neui_hwui_backend::jni_init(env)) return JNI_ERR;
  return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT jstring JNICALL Java_org_neui_test_ShaderGpuSmoke_nativeRun(JNIEnv* env, jclass,
                                                                               jobject surface, jint sdk)
{
  g_failures = 0;
  g_report.clear();
  g_env = env;
  g_surface = surface;
  jclass c = env->GetObjectClass(surface);
  m_read = env->GetMethodID(c, "read", "([B)Z");
  m_drain = env->GetMethodID(c, "drain", "()V");
  m_read_within = env->GetMethodID(c, "readWithin", "([BJ)Z");
  g_w = env->GetIntField(surface, env->GetFieldID(c, "width", "I"));
  g_h = env->GetIntField(surface, env->GetFieldID(c, "height", "I"));
  g_rgba = static_cast<jbyteArray>(env->NewGlobalRef(env->NewByteArray(g_w * g_h * 4)));
  run_smoke(sdk);
  env->DeleteGlobalRef(g_rgba);
  char tail[96];
  const char* ro = report_only() ? " - REPORT-ONLY: GPU pixel rows not asserted" : "";
  if (g_failures) std::snprintf(tail, sizeof tail, "SMOKE FAILED (%d)%s", g_failures, ro);
  else std::snprintf(tail, sizeof tail, "SMOKE OK%s", ro);
  say("%s", tail);
  return env->NewStringUTF(g_report.c_str());
}
