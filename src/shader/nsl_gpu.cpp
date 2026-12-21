// .nsl GPU form: the pixel program as an HLSL ps_4_0 pixel shader for a
// zero-input Direct2D custom effect (plans/shader-effects.md, "GPU
// executors"). The draw program stays on the CPU: gpu_constants()
// (nsl_exec.cpp) runs it and passes its values in the constant buffer, so
// everything evaluated once per draw is bit-identical to the CPU path.
//
// The shader reproduces the CPU executor operation for operation: neui's own
// polynomials and hash (not the GPU's intrinsics), the spec's pixel grid,
// coverage, rounding and dithering. Every variable is `precise`, so the
// compiler does not fuse a*b+c or reorder; what remains different is the
// GPU's division, sqrt and denormal handling, which the fidelity contract
// allows for (docs/shader-language.md section 12).

#include "nsl_ir.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace neui {
namespace nsl {
namespace {

using namespace detail;

// A float as an exact HLSL expression: the literal's bits.
std::string H(float f) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "asfloat(0x%08xu)", static_cast<unsigned>(bits(f)));
  return buf;
}

std::string reg(uint16_t r) { return "r" + std::to_string(r); }

// The constant buffer as HLSL: float index i is c[i / 4].xyzw[i % 4].
std::string cb(int i) {
  static const char k_comp[] = "xyzw";
  return "c[" + std::to_string(i / 4) + "]." + k_comp[i % 4];
}

// neui's math (nsl_math.h), in HLSL. The constants are the same floats.
std::string helpers(uint32_t used) {
  std::string s;
  auto uses = [&](Op op) { return (used & (1u << op)) != 0; };
  const std::string INF = H(k_inf), NAN_ = H(k_nan);

  if (uses(OP_SIN) || uses(OP_COS)) {
    s += "void n_reduce(float x, out float r, out int q) {\n"
         "  precise float k = floor(x * " + H(0.636619772f) + " + 0.5);\n"
         "  precise float rr = ((x - k * " + H(1.5703125f) + ") - k * " + H(4.837512969970703125e-4f) +
         ") - k * " + H(7.54978995489188216e-8f) + ";\n"
         "  precise float m = k - 4.0 * floor(k * 0.25);\n"
         "  m = isnan(m) ? 0.0 : m;\n"
         "  r = rr;\n"
         "  q = (int)m;\n"
         "}\n"
         "float n_sin_poly(float r) {\n"
         "  precise float z = r * r;\n"
         "  precise float v = ((" + H(-1.9515295891e-4f) + " * z + " + H(8.3321608736e-3f) + ") * z - " +
         H(1.6666654611e-1f) + ") * z * r + r;\n"
         "  return v;\n"
         "}\n"
         "float n_cos_poly(float r) {\n"
         "  precise float z = r * r;\n"
         "  precise float v = ((" + H(2.443315711809948e-5f) + " * z - " + H(1.388731625493765e-3f) + ") * z + " +
         H(4.166664568298827e-2f) + ") * z * z - 0.5 * z + 1.0;\n"
         "  return v;\n"
         "}\n";
  }
  if (uses(OP_SIN))
    s += "float n_sin(float x) {\n"
         "  float r; int q; n_reduce(x, r, q);\n"
         "  precise float v = (q & 1) != 0 ? n_cos_poly(r) : n_sin_poly(r);\n"
         "  return (q & 2) != 0 ? -v : v;\n"
         "}\n";
  if (uses(OP_COS))
    s += "float n_cos(float x) {\n"
         "  float r; int q; n_reduce(x, r, q);\n"
         "  precise float v = (q & 1) != 0 ? n_sin_poly(r) : n_cos_poly(r);\n"
         "  return ((q + 1) & 2) != 0 ? -v : v;\n"
         "}\n";
  if (uses(OP_EXP2))
    s += "float n_exp2(float x) {\n"
         "  precise float xc = x < -126.0 ? -126.0 : x;\n"
         "  xc = xc > " + H(127.99999f) + " ? " + H(127.99999f) + " : xc;\n"
         "  xc = isnan(xc) ? 0.0 : xc;\n"
         "  precise float n = floor(xc + 0.5);\n"
         "  precise float f = xc - n;\n"
         "  precise float p = " + H(1.535336188319500e-4f) + ";\n"
         "  p = p * f + " + H(1.339887440266574e-3f) + ";\n"
         "  p = p * f + " + H(9.618437357674640e-3f) + ";\n"
         "  p = p * f + " + H(5.550332471162809e-2f) + ";\n"
         "  p = p * f + " + H(2.402264791363012e-1f) + ";\n"
         "  p = p * f + " + H(6.931472028550421e-1f) + ";\n"
         "  p = p * f + 1.0;\n"
         "  int ni = (int)n;\n"
         "  precise float sc = asfloat((uint)((ni < 128 ? ni : 127) + 127) << 23);\n"
         "  precise float r = p * sc;\n"
         "  r = ni == 128 ? r * 2.0 : r;\n"
         "  r = x < -126.0 ? 0.0 : r;\n"
         "  r = x >= 128.0 ? " + INF + " : r;\n"
         "  return isnan(x) ? x : r;\n"
         "}\n";
  if (uses(OP_LOG2))
    s += "float n_log2(float x) {\n"
         "  bool den = x < " + H(1.17549435e-38f) + ";\n"
         "  precise float xs = den ? x * 8388608.0 : x;\n"
         "  uint u = asuint(xs);\n"
         "  int e = (int)((u >> 23) & 0xffu) - 127 - (den ? 23 : 0);\n"
         "  precise float m = asfloat((u & 0x007fffffu) | 0x3f800000u);\n"
         "  bool big = m > " + H(1.41421356f) + ";\n"
         "  m = big ? m * 0.5 : m;\n"
         "  e = big ? e + 1 : e;\n"
         "  precise float t = (m - 1.0) / (m + 1.0);\n"
         "  precise float t2 = t * t;\n"
         "  precise float p = " + H(0.412198583111132f) + ";\n"
         "  p = p * t2 + " + H(0.577078016355585f) + ";\n"
         "  p = p * t2 + " + H(0.961796693925976f) + ";\n"
         "  p = p * t2 + " + H(2.885390081777927f) + ";\n"
         "  precise float r = (float)e + t * p;\n"
         "  r = x == 0.0 ? -" + INF + " : r;\n"
         "  r = x < 0.0 ? " + NAN_ + " : r;\n"
         "  r = x == " + INF + " ? " + INF + " : r;\n"
         "  return isnan(x) ? x : r;\n"
         "}\n";
  if (uses(OP_ATAN2))
    s += "float n_atan2(float y, float x) {\n"
         "  precise float ax = abs(x), ay = abs(y);\n"
         "  precise float mx = ax > ay ? ax : ay;\n"
         "  precise float mn = ax > ay ? ay : ax;\n"
         "  precise float a = mx > 0.0 ? mn / mx : 0.0;\n"
         "  bool red = a > " + H(0.414213562f) + ";\n"
         "  precise float aa = red ? (a - 1.0) / (a + 1.0) : a;\n"
         "  precise float z = aa * aa;\n"
         "  precise float r = (((" + H(8.05374449538e-2f) + " * z - " + H(1.38776856032e-1f) + ") * z + " +
         H(1.99777106478e-1f) + ") * z - " + H(3.33329491539e-1f) + ") * z * aa + aa;\n"
         "  r = red ? r + " + H(0.785398163f) + " : r;\n"
         "  r = ay > ax ? " + H(1.57079633f) + " - r : r;\n"
         "  r = x < 0.0 ? " + H(3.14159265f) + " - r : r;\n"
         "  r = y < 0.0 ? -r : r;\n"
         "  return (isnan(x) || isnan(y)) ? " + NAN_ + " : r;\n"
         "}\n";
  if (uses(OP_HASH2))
    s += "uint n_hash_coord(float v) {\n"
         "  v = isnan(v) ? 0.0 : floor(v);\n"
         "  v = v < -16777216.0 ? -16777216.0 : (v > 16777216.0 ? 16777216.0 : v);\n"
         "  return asuint((int)v);\n"
         "}\n"
         "float n_hash2(float x, float y) {\n"
         "  uint h = (n_hash_coord(x) * 0x8da6b343u) ^ (n_hash_coord(y) * 0xd8163841u);\n"
         "  h ^= h >> 16; h *= 0x7feb352du;\n"
         "  h ^= h >> 15; h *= 0x846ca68bu;\n"
         "  h ^= h >> 16;\n"
         "  return (float)(h >> 8) * " + H(1.0f / 16777216.0f) + ";\n"
         "}\n";
  return s;
}

// The output rule (spec section 11), as the CPU's pack4 computes it, with the
// 8-bit values handed to the UNORM target as exact multiples of 1/255.
std::string pack(bool dither) {
  std::string s;
  if (dither)
    s += "static const float n_bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };\n";
  s += "float n_clamp01(float v) { return v > 0.0 ? (v < 1.0 ? v : 1.0) : 0.0; }\n"
       "float4 n_pack(float r, float g, float b, float a, float ix, float iy) {\n"
       "  precise float cx = (c[0].z < ix + 1.0 ? c[0].z : ix + 1.0) - (ix < c[0].x ? c[0].x : ix);\n"
       "  precise float cy = (c[0].w < iy + 1.0 ? c[0].w : iy + 1.0) - (iy < c[0].y ? c[0].y : iy);\n"
       "  precise float al = n_clamp01(a) * (cx * cy);\n"
       "  precise float a8 = floor(al * 255.0 + 0.5);\n";
  s += dither ? "  precise float d = (n_bayer[((uint)iy & 3u) * 4u + ((uint)ix & 3u)] + 0.5) / 16.0;\n"
              : "  precise float d = 0.5;\n";
  s += "  precise float qr = floor(n_clamp01(r) * al * 255.0 + d);\n"
       "  precise float qg = floor(n_clamp01(g) * al * 255.0 + d);\n"
       "  precise float qb = floor(n_clamp01(b) * al * 255.0 + d);\n"
       "  qr = a8 < qr ? a8 : qr;\n"
       "  qg = a8 < qg ? a8 : qg;\n"
       "  qb = a8 < qb ? a8 : qb;\n"
       "  return float4(qr, qg, qb, a8) * (c[1].z / 255.0);\n"
       "}\n";
  return s;
}

}  // namespace

// Texel reads, one function per sampler: the CPU's tex_texel (nsl_exec.cpp)
// with integer edge modes, returning the texel's bytes as a BGRA word.
std::string texel_helpers(const Program& p) {
  std::string s;
  if (p.sampler_list.empty()) return s;
  s += "int n_tc(float v) { return v == v ? (int)clamp(v, -1073741824.0, 1073741824.0) : 0; }\n";
  for (size_t i = 0; i < p.sampler_list.size(); ++i) {
    const std::string t = "t" + std::to_string(i);
    s += "Texture2D<float4> " + t + " : register(" + t + ");\n";
    s += "uint n_texel" + std::to_string(i) + "(float xf, float yf) {\n"
         "  uint w, h;\n"
         "  " + t + ".GetDimensions(w, h);\n"
         "  int iw = (int)w, ih = (int)h;\n"
         "  int x = n_tc(xf), y = n_tc(yf);\n";
    switch (p.sampler_list[i].wrap) {
      case Wrap::CLAMP:
        s += "  x = clamp(x, 0, iw - 1);\n"
             "  y = clamp(y, 0, ih - 1);\n";
        break;
      case Wrap::REPEAT:
        s += "  x = x % iw; x = x < 0 ? x + iw : x;\n"
             "  y = y % ih; y = y < 0 ? y + ih : y;\n";
        break;
      default:
        s += "  if (x < 0 || x >= iw || y < 0 || y >= ih) return 0u;\n";
        break;
    }
    s += "  uint4 b = (uint4)round(" + t + ".Load(int3(x, y, 0)) * 255.0);\n"
         "  return b.x | (b.y << 8) | (b.z << 16) | (b.w << 24);\n"
         "}\n";
  }
  return s;
}

std::string emit_hlsl(const Program& p) {
  const size_t floats = gpu_constant_count(p);
  if (!floats) return std::string();
  const std::vector<int> slot = gpu_pool_slots(p);

  uint32_t used = 0;
  for (const Ins& in : p.pixel_code) used |= 1u << in.op;

  std::string s;
  s.reserve(4096 + p.pixel_code.size() * 32);
  s += "// Generated by neui from a .nsl program (src/shader/nsl_gpu.cpp).\n";
  s += "cbuffer C : register(b0) { float4 c[" + std::to_string(floats / 4) + "]; };\n";
  s += helpers(used);
  s += texel_helpers(p);
  s += pack((p.flag_bits & NSL_DITHER) != 0);
  s += "float4 main(float4 pos : SV_POSITION, float4 scene : SCENE_POSITION) : SV_Target {\n";
  s += "  precise float ix = floor(scene.x), iy = floor(scene.y);\n";
  if (p.pixel_regs > 0) {
    s += "  precise float ";
    for (int r = 0; r < p.pixel_regs; ++r) {
      if (r) s += r % 16 ? ", " : ",\n    ";
      s += reg(static_cast<uint16_t>(r));
    }
    s += ";\n";
  }
  // A texel register holds a BGRA word: its own uint variable, u<r>.
  {
    std::vector<char> texel_reg(static_cast<size_t>(p.pixel_regs), 0);
    std::string decl;
    for (const Ins& in : p.pixel_code)
      if (in.op == OP_TEXEL && !texel_reg[in.d]) {
        texel_reg[in.d] = 1;
        decl += (decl.empty() ? "  uint " : ", ") + std::string("u") + std::to_string(in.d);
      }
    if (!decl.empty()) s += decl + ";\n";
  }
  // The pixel grid, as the CPU computes p for column i and row j.
  s += "  " + reg(p.px) + " = ((ix + 0.5) - c[0].x) / c[1].x;\n";
  s += "  " + reg(p.py) + " = ((iy + 0.5) - c[0].y) / c[1].x;\n";
  for (const Ins& in : p.pixel_code) {
    const std::string d = reg(in.d), a = reg(in.a), b = reg(in.b), c = reg(in.c);
    std::string e;
    switch (in.op) {
      case OP_ADD:   e = a + " + " + b; break;
      case OP_SUB:   e = a + " - " + b; break;
      case OP_MUL:   e = a + " * " + b; break;
      case OP_DIV:   e = a + " / " + b; break;
      case OP_NEG:   e = "-" + a; break;
      case OP_MIN:   e = "(" + b + " < " + a + " ? " + b + " : " + a + ")"; break;
      case OP_MAX:   e = "(" + a + " < " + b + " ? " + b + " : " + a + ")"; break;
      case OP_ABS:   e = "abs(" + a + ")"; break;
      case OP_FLOOR: e = "floor(" + a + ")"; break;
      case OP_SQRT:  e = "sqrt(" + a + ")"; break;
      case OP_SIN:   e = "n_sin(" + a + ")"; break;
      case OP_COS:   e = "n_cos(" + a + ")"; break;
      case OP_EXP2:  e = "n_exp2(" + a + ")"; break;
      case OP_LOG2:  e = "n_log2(" + a + ")"; break;
      case OP_ATAN2: e = "n_atan2(" + a + ", " + b + ")"; break;
      case OP_HASH2: e = "n_hash2(" + a + ", " + b + ")"; break;
      case OP_LT:    e = "(" + a + " < " + b + " ? 1.0 : 0.0)"; break;
      case OP_LE:    e = "(" + a + " <= " + b + " ? 1.0 : 0.0)"; break;
      case OP_EQ:    e = "(" + a + " == " + b + " ? 1.0 : 0.0)"; break;
      case OP_NE:    e = "(" + a + " != " + b + " ? 1.0 : 0.0)"; break;
      case OP_SEL:   e = "(" + a + " != 0.0 ? " + b + " : " + c + ")"; break;
      case OP_LOAD: {
        const int sl = slot[in.a];
        e = sl >= 0 ? cb(sl) : H(p.pixel_pool[in.a].value);
        break;
      }
      case OP_TEXEL:
        s += "  u" + std::to_string(in.d) + " = n_texel" + std::to_string(texel_sampler(in.c)) + "(" + a + ", " + b +
             ");\n";
        continue;
      case OP_CHANNEL:
        e = "(float)((u" + std::to_string(in.a) + " >> " + std::to_string(channel_shift(in.c)) + ") & 255u)";
        break;
      default: return std::string();
    }
    s += "  " + d + " = " + e + ";\n";
  }
  s += "  return n_pack(" + reg(p.out[0]) + ", " + reg(p.out[1]) + ", " + reg(p.out[2]) + ", " +
       reg(p.out[3]) + ", ix, iy);\n";
  s += "}\n";
  return s;
}


// ---- AGSL (Android RuntimeShader, API 33+) ------------------------------------
//
// The same pixel program, operation for operation, in the language Android's
// RuntimeShader compiles. AGSL is SkSL with GLSL ES 1.00's limits: no
// unsigned or bitwise integer operations, no bit casts, no `precise`, array
// indices only constant, no isnan / isinf. So every helper that the HLSL
// form writes with bit operations is rewritten here with float arithmetic
// that is exact by construction (whole numbers below 2^24, products of powers
// of two); what cannot be written that way - neui's integer hash, which
// neui_hash and neui_noise are built on - keeps the program on the CPU
// (agsl_cpu_reason).

namespace {

using namespace detail;

// A float literal that reads back as exactly `f` (9 significant digits round
// trip a float). Infinities and NaN have no literal: they come from n_k.
std::string A(float f) {
  if (f != f) return "n_k.y";
  if (f == k_inf) return "n_k.x";
  if (f == -k_inf) return "(-n_k.x)";
  char buf[48];
  std::snprintf(buf, sizeof buf, "%.9g", static_cast<double>(f));
  std::string s = buf;
  if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
  if (s[0] == '-') s = "(" + s + ")";
  return s;
}

// 2^k as an exact literal (ldexp is exact).
std::string P2(int k) { return A(std::ldexp(1.0f, k)); }

// Strict arithmetic. The GPU compilers behind AGSL treat float math as fast
// math: measured on the emulator, a * b + c is fused into one multiply-add,
// (x + 1) - x is reassociated to 1, x != x is folded to false, sqrt of a
// negative gives a number and a / 0 is not IEEE; AGSL has no `precise`.
// Every rounding operation of the CPU's sequence is therefore written
// through the barrier n_b(x) = min(x, x + inf) with +inf from a uniform
// (n_k.x): the min stops fusion and reassociation (the compiler cannot see
// through a min with an operand it cannot know), and x + inf is +inf for
// every x but NaN and -inf, where it is NaN. So the min gives x back for
// every finite x and +inf; for NaN it is min(NaN, NaN), NaN either way; for
// -inf it is min(-inf, NaN), which is -inf only on hardware whose min returns
// the operand that is not NaN (the emulator's does, measured; GLSL leaves it
// undefined, so other GPUs are unverified).
// Measured alternatives that did not hold: a uniform 0 added after a product
// and x * (uniform 1) (fused or reassociated anyway); min(x, +inf) alone
// (turns NaN into +inf); a select on a condition the compiler cannot know
// (it moves the arithmetic into the select and fuses); and a NaN test plus
// select around the min (exact, but it made compiles 2.5 to 7 times slower).
// NaN is tested as n_nan(x) = (|x| != min(|x|, +inf)): the unordered != is
// the only comparison true for NaN, and this one the compiler cannot fold
// (it folds x != x, and it turned `|x| <= inf ? false : true` into
// `|x| > inf`).
// Integer-valued arithmetic that is exact in any order (the Bayer matrix,
// the texel edge modes, powers of two) is left as it is. Comparisons, min,
// max, select, division and sqrt handle NaN, zero divisors and negative
// roots explicitly (spec §10).
std::string B(const std::string& e) { return "n_b(" + e + ")"; }
// Float i of the constant buffer, packed four to a uniform float4 (GLES 2
// guarantees only 224 uniform vectors; one float per vector would waste 3/4).
std::string C(int i) {
  static const char k_comp[] = "xyzw";
  return "n_c[" + std::to_string(i / 4) + "]." + k_comp[i % 4];
}
std::string ADD(const std::string& a, const std::string& b) { return B(a + " + " + b); }
std::string SUB(const std::string& a, const std::string& b) { return B(a + " - " + b); }
std::string MUL(const std::string& a, const std::string& b) { return B(a + " * " + b); }
// "a or b is NaN", for the comparisons; one test when both are one register.
std::string N2(const std::string& a, const std::string& b) {
  return a == b ? "n_nan(" + a + ")" : "(n_nan(" + a + ") || n_nan(" + b + "))";
}

std::string agsl_helpers(uint32_t used) {
  std::string s;
  auto uses = [&](Op op) { return (used & (1u << op)) != 0; };
  s += "bool n_nan(float x) { return abs(x) != min(abs(x), n_k.x); }\n"
       "float n_b(float x) { return min(x, x + n_k.x); }\n";
  // Division and square root, corrected towards the correctly rounded
  // result the CPU computes (a GPU's own may be a few ulp off: Vulkan allows
  // 2.5): one Newton step from the exact residual - q * b as an unevaluated
  // sum (Dekker's product over Veltkamp's split), r = a - q * b, q + r / b.
  // One step is not proven correctly rounded for every operand pair; the
  // device test checks it on random pairs. Only for magnitudes in
  // [1e-20, 1e30], where the split cannot overflow and no partial product
  // reaches the denormal range (the smallest, lo * lo, is about 2^-48 of the
  // product); outside it, and for zero, infinities and NaN, the GPU's own
  // result stands.
  s += "float2 n_split(float a) {\n"
       "  float c = " + MUL("a", "4097.0") + ";\n"
       "  float h = " + SUB("c", SUB("c", "a")) + ";\n"
       "  return float2(h, " + SUB("a", "h") + ");\n"
       "}\n"
       "float n_perr(float a, float b, float p) {\n"
       "  float2 x = n_split(a), y = n_split(b);\n"
       "  return " + ADD(ADD(ADD(SUB(MUL("x.x", "y.x"), "p"), MUL("x.x", "y.y")), MUL("x.y", "y.x")), MUL("x.y", "y.y")) +
       ";\n"
       "}\n"
       "float n_div(float a, float b) {\n"
       "  if (n_nan(a) || n_nan(b)) return n_k.y;\n"
       "  if (b == 0.0) {\n"   // IEEE, not the GPU's a * (1 / b): +-inf by the signs, 0 / 0 NaN
       "    if (a == 0.0) return n_k.y;\n"
       "    return ((n_b(1.0 / b) < 0.0) != (a < 0.0)) ? -n_k.x : n_k.x;\n"
       "  }\n"
       "  float q = n_b(a / b);\n"
       "  float aq = abs(q), ab = abs(b), aa = abs(a);\n"
       "  if (!(aq < 1e30 && aq > 1e-20 && ab < 1e30 && ab > 1e-20 && aa < 1e30 && aa > 1e-20)) return q;\n"
       "  float p = " + MUL("q", "b") + ";\n"
       "  float r = " + SUB(SUB("a", "p"), "n_perr(q, b, p)") + ";\n"
       "  return " + ADD("q", B("r / b")) + ";\n"
       "}\n"
       "float n_sqrt(float x) {\n"
       "  if (x < 0.0 || n_nan(x)) return n_k.y;\n"   // IEEE NaN; the GPU's sqrt gave a number
       "  float s = sqrt(x);\n"
       "  if (!(x < 1e30 && x > 1e-20)) return s;\n"
       "  float p = " + MUL("s", "s") + ";\n"
       "  float r = " + SUB(SUB("x", "p"), "n_perr(s, s, p)") + ";\n"
       "  return " + ADD("s", B("r / " + ADD("s", "s"))) + ";\n"
       "}\n";

  if (uses(OP_SIN) || uses(OP_COS)) {
    // The quadrant k mod 4 (0..3) as a float; the HLSL form's q & 1, q & 2
    // and (q + 1) & 2 become comparisons on it.
    s += "float n_reduce(float x, out float r) {\n"
         "  float k = floor(" + ADD(MUL("x", A(0.636619772f)), "0.5") + ");\n"
         "  r = " + SUB(SUB(SUB("x", MUL("k", A(1.5703125f))), MUL("k", A(4.837512969970703125e-4f))),
                       MUL("k", A(7.54978995489188216e-8f))) + ";\n"
         "  float m = k - 4.0 * floor(k * 0.25);\n"
         "  return n_nan(m) ? 0.0 : m;\n"
         "}\n"
         "float n_sin_poly(float r) {\n"
         "  float z = " + MUL("r", "r") + ";\n"
         "  return " + ADD(MUL(MUL(SUB(MUL(ADD(MUL(A(-1.9515295891e-4f), "z"), A(8.3321608736e-3f)), "z"),
                                       A(1.6666654611e-1f)), "z"), "r"), "r") + ";\n"
         "}\n"
         "float n_cos_poly(float r) {\n"
         "  float z = " + MUL("r", "r") + ";\n"
         "  return " + ADD(SUB(MUL(MUL(ADD(MUL(SUB(MUL(A(2.443315711809948e-5f), "z"), A(1.388731625493765e-3f)), "z"),
                                           A(4.166664568298827e-2f)), "z"), "z"),
                               MUL("0.5", "z")), "1.0") + ";\n"
         "}\n";
  }
  if (uses(OP_SIN))
    s += "float n_sin(float x) {\n"
         "  float r; float m = n_reduce(x, r);\n"
         "  float v = (m == 1.0 || m == 3.0) ? n_cos_poly(r) : n_sin_poly(r);\n"
         "  return m >= 2.0 ? -v : v;\n"
         "}\n";
  if (uses(OP_COS))
    s += "float n_cos(float x) {\n"
         "  float r; float m = n_reduce(x, r);\n"
         "  float v = (m == 1.0 || m == 3.0) ? n_sin_poly(r) : n_cos_poly(r);\n"
         "  return (m == 1.0 || m == 2.0) ? -v : v;\n"
         "}\n";
  if (uses(OP_EXP2)) {
    // 2^n for a whole n in [-126, 127] as a product of powers of two: exact
    // in any order.
    s += "float n_pow2(float n) {\n"
         "  float a = abs(n), s = 1.0;\n"
         "  bool neg = n < 0.0;\n";
    for (int k = 64; k >= 1; k /= 2)
      s += "  s = a >= " + A(static_cast<float>(k)) + " ? s * (neg ? " + P2(-k) + " : " + P2(k) + ") : s;\n"
           "  a = a >= " + A(static_cast<float>(k)) + " ? a - " + A(static_cast<float>(k)) + " : a;\n";
    s += "  return s;\n"
         "}\n"
         "float n_exp2(float x) {\n"
         "  float xc = x < -126.0 ? -126.0 : x;\n"
         "  xc = xc > " + A(127.99999f) + " ? " + A(127.99999f) + " : xc;\n"
         "  xc = n_nan(xc) ? 0.0 : xc;\n"
         "  float n = floor(" + ADD("xc", "0.5") + ");\n"
         "  float f = " + SUB("xc", "n") + ";\n"
         "  float p = " + A(1.535336188319500e-4f) + ";\n";
    for (float c : { 1.339887440266574e-3f, 9.618437357674640e-3f, 5.550332471162809e-2f, 2.402264791363012e-1f,
                     6.931472028550421e-1f, 1.0f })
      s += "  p = " + ADD(MUL("p", "f"), A(c)) + ";\n";
    s += "  float r = " + MUL("p", "n_pow2(n < 128.0 ? n : 127.0)") + ";\n"
         "  r = n == 128.0 ? r * 2.0 : r;\n"
         "  r = x < -126.0 ? n_b(0.0) : r;\n"  // an opaque 0, as in main
         "  r = x >= 128.0 ? n_k.x : r;\n"
         "  return n_nan(x) ? x : r;\n"
         "}\n";
  }
  if (uses(OP_LOG2)) {
    // Exponent and mantissa by scaling into [1, 2) with powers of two
    // (exact for normal numbers) instead of reading the bits.
    s += "float n_log2(float x) {\n"
         "  bool den = x < " + A(1.17549435e-38f) + ";\n"
         "  float m = den ? x * 8388608.0 : x;\n"
         "  float e = den ? -23.0 : 0.0;\n";
    for (int k = 64; k >= 1; k /= 2)
      s += "  e = m >= " + P2(k) + " ? e + " + A(static_cast<float>(k)) + " : e;\n"
           "  m = m >= " + P2(k) + " ? m * " + P2(-k) + " : m;\n";
    for (int k = 64; k >= 1; k /= 2)
      s += "  e = m < " + P2(1 - k) + " ? e - " + A(static_cast<float>(k)) + " : e;\n"
           "  m = m < " + P2(1 - k) + " ? m * " + P2(k) + " : m;\n";
    s += "  bool big = m > " + A(1.41421356f) + ";\n"
         "  m = big ? m * 0.5 : m;\n"
         "  e = big ? e + 1.0 : e;\n"
         "  float t = n_div(" + SUB("m", "1.0") + ", " + ADD("m", "1.0") + ");\n"
         "  float t2 = " + MUL("t", "t") + ";\n"
         "  float p = " + A(0.412198583111132f) + ";\n";
    for (float c : { 0.577078016355585f, 0.961796693925976f, 2.885390081777927f })
      s += "  p = " + ADD(MUL("p", "t2"), A(c)) + ";\n";
    s += "  float r = " + ADD("e", MUL("t", "p")) + ";\n"
         "  r = x == 0.0 ? -n_k.x : r;\n"
         "  r = x < 0.0 ? n_k.y : r;\n"
         "  r = x == n_k.x ? n_k.x : r;\n"
         "  return n_nan(x) ? x : r;\n"
         "}\n";
  }
  if (uses(OP_ATAN2))
    s += "float n_atan2(float y, float x) {\n"
         "  float ax = abs(x), ay = abs(y);\n"
         "  float mx = ax > ay ? ax : ay;\n"
         "  float mn = ax > ay ? ay : ax;\n"
         "  float a = mx > 0.0 ? n_div(mn, mx) : 0.0;\n"
         "  bool red = a > " + A(0.414213562f) + ";\n"
         "  float aa = red ? n_div(" + SUB("a", "1.0") + ", " + ADD("a", "1.0") + ") : a;\n"
         "  float z = " + MUL("aa", "aa") + ";\n"
         "  float r = " + ADD(MUL(MUL(SUB(MUL(ADD(MUL(SUB(MUL(A(8.05374449538e-2f), "z"), A(1.38776856032e-1f)), "z"),
                                                A(1.99777106478e-1f)), "z"), A(3.33329491539e-1f)), "z"), "aa"), "aa") +
         ";\n"
         "  r = red ? " + ADD("r", A(0.785398163f)) + " : r;\n"
         "  r = ay > ax ? " + SUB(A(1.57079633f), "r") + " : r;\n"
         "  r = x < 0.0 ? " + SUB(A(3.14159265f), "r") + " : r;\n"
         "  r = y < 0.0 ? -r : r;\n"
         "  return (n_nan(x) || n_nan(y)) ? n_k.y : r;\n"
         "}\n";
  return s;
}

// The output rule, as the CPU's pack computes it; the Bayer matrix from the
// pixel's two low bits per axis, without a table (AGSL indexes arrays only
// with constants): M4[y][x] = 4 M2[y & 1][x & 1] + M2[y >> 1 & 1][x >> 1 & 1],
// M2[b][a] = 2a + 3b - 4ab.
std::string agsl_pack(bool dither) {
  std::string s;
  if (dither)
    s += "float n_bayer(float ix, float iy) {\n"
         "  float x = ix - 4.0 * floor(ix * 0.25), y = iy - 4.0 * floor(iy * 0.25);\n"
         "  float x1 = floor(x * 0.5), y1 = floor(y * 0.5);\n"
         "  float x0 = x - 2.0 * x1, y0 = y - 2.0 * y1;\n"
         "  return 4.0 * (2.0 * x0 + 3.0 * y0 - 4.0 * x0 * y0) + (2.0 * x1 + 3.0 * y1 - 4.0 * x1 * y1);\n"
         "}\n";
  s += "float n_clamp01(float v) { return v > 0.0 ? (v < 1.0 ? v : 1.0) : 0.0; }\n"
       "half4 n_pack(float r, float g, float b, float a, float ix, float iy) {\n"
       "  float cx = " + SUB("(" + C(2) + " < ix + 1.0 ? " + C(2) + " : ix + 1.0)", "(ix < " + C(0) + " ? " + C(0) + " : ix)") + ";\n"
       "  float cy = " + SUB("(" + C(3) + " < iy + 1.0 ? " + C(3) + " : iy + 1.0)", "(iy < " + C(1) + " ? " + C(1) + " : iy)") + ";\n"
       "  float al = " + MUL("n_clamp01(a)", MUL("cx", "cy")) + ";\n"
       "  float a8 = floor(" + ADD(MUL("al", "255.0"), "0.5") + ");\n";
  s += dither ? "  float d = (n_bayer(ix, iy) + 0.5) / 16.0;\n" : "  float d = 0.5;\n";
  for (const char* c : { "r", "g", "b" })
    s += std::string("  float q") + c + " = floor(" + ADD(MUL(MUL(std::string("n_clamp01(") + c + ")", "al"), "255.0"), "d") +
         ");\n";
  s += "  qr = a8 < qr ? a8 : qr;\n"
       "  qg = a8 < qg ? a8 : qg;\n"
       "  qb = a8 < qb ? a8 : qb;\n"
       "  return half4(float4(qr, qg, qb, a8) * (" + C(6) + " / 255.0));\n"
       "}\n";
  return s;
}

// Texel reads, one function per sampler: the CPU's tex_texel with its edge
// modes in float arithmetic. Coordinates are whole numbers (the lowering
// floors them) clamped to +-2^30; repeat is the floored modulo, split so that
// every intermediate stays a whole number below 2^23 (exact). The texel is
// read with eval at its centre from a nearest-filtered BitmapShader bound
// with setInputBuffer (raw premultiplied bytes, no colour management) and
// returned as its four bytes, B G R A (the CPU's word order).
std::string agsl_texel_helpers(const Program& p) {
  std::string s;
  if (p.sampler_list.empty()) return s;
  s += "float n_tc(float v) {\n"
       "  v = n_nan(v) ? 0.0 : clamp(v, -1073741824.0, 1073741824.0);\n"
       "  return v < 0.0 ? -floor(-v) : floor(v);\n"
       "}\n";
  bool repeat = false;
  for (const SamplerDesc& sd : p.sampler_list) repeat |= sd.wrap == Wrap::REPEAT;
  if (repeat)
    s += "float n_imod(float a, float w) {\n"
         "  float r = a - floor(a / w) * w;\n"
         "  r = r < 0.0 ? r + w : r;\n"
         "  return r >= w ? r - w : r;\n"
         "}\n"
         "float n_wrap(float a, float w) {\n"
         "  float hi = floor(a * 0.00390625);\n"
         "  float lo = a - hi * 256.0;\n"
         "  return n_imod(n_imod(hi, w) * n_imod(256.0, w) + lo, w);\n"
         "}\n";
  for (size_t i = 0; i < p.sampler_list.size(); ++i) {
    const std::string n = std::to_string(i);
    s += "float4 n_texel" + n + "(float xf, float yf) {\n"
         "  float w = n_ts" + n + ".x, h = n_ts" + n + ".y;\n"
         "  if (w < 1.0) return float4(n_b(0.0));\n"
         "  float x = n_tc(xf), y = n_tc(yf);\n";
    switch (p.sampler_list[i].wrap) {
      case Wrap::CLAMP:
        s += "  x = clamp(x, 0.0, w - 1.0);\n"
             "  y = clamp(y, 0.0, h - 1.0);\n";
        break;
      case Wrap::REPEAT:
        s += "  x = n_wrap(x, w);\n"
             "  y = n_wrap(y, h);\n";
        break;
      default:
        s += "  if (x < 0.0 || x >= w || y < 0.0 || y >= h) return float4(n_b(0.0));\n";
        break;
    }
    s += "  float4 c = float4(n_t" + n + ".eval(float2(x + 0.5, y + 0.5)));\n"
         "  return floor(c.bgra * 255.0 + 0.5);\n"
         "}\n";
  }
  return s;
}

}  // namespace

namespace {

// The weighted operation count of the program with every helper call
// expanded - what the GPU compiler ends up compiling (its front ends inline
// every function), so a call of n_log2 weighs its whole ladder of selects and
// an n_div its Dekker correction and branches. Each construct is weighted by
// what it costs the emulator's compiler, fitted by least squares on cold
// compile times of 84 programs of 15 shapes (plans/android-host.md, "Stage 8
// results"): in microseconds, a barrier n_b 139, a NaN test 261, a select 266,
// floor / abs 80, a uniform read 408, a branch (`if`) 507, a sampler read
// (eval) 10000, plus 8200 for the program. (A negation, an abs and a
// comparison result go through a barrier, so they weigh as one.) A function is a
// line at column 0 starting with its return type and a name, up to the next
// "}" at column 0.
struct Weight { const char* token; size_t us; };
const Weight k_weights[] = {
  { "n_b(", 139 }, { "n_nan(", 261 }, { " ? ", 266 }, { "floor(", 80 }, { "abs(", 80 },
  { "n_c[", 408 }, { "if (", 507 }, { ".eval(", 10000 },
};
size_t weighted_ops(const std::string& t) {
  struct Fn { std::string name; std::string body; };
  std::vector<Fn> fns;
  size_t pos = 0;
  while (pos < t.size()) {
    size_t eol = t.find('\n', pos);
    if (eol == std::string::npos) eol = t.size();
    const std::string line = t.substr(pos, eol - pos);
    size_t sp = line.find(' ');
    const size_t par = line.find('(');
    if (sp != std::string::npos && par != std::string::npos && sp < par &&
        (line.compare(0, 5, "float") == 0 || line.compare(0, 5, "half4") == 0 || line.compare(0, 4, "bool") == 0) &&
        line.find(" = ") == std::string::npos && line.find("uniform") == std::string::npos) {
      Fn f;
      f.name = line.substr(sp + 1, par - sp - 1);
      size_t end = eol;
      if (line.back() != '}') {  // a multi-line body ends at "}" alone
        size_t q = t.find("\n}\n", eol);
        end = q == std::string::npos ? t.size() : q + 2;
      }
      f.body = t.substr(pos, end - pos);
      fns.push_back(f);
      pos = end + 1;
      continue;
    }
    pos = eol + 1;
  }
  std::vector<size_t> cost(fns.size(), 0);
  // Callees are defined before their callers, so one pass in order works.
  for (size_t i = 0; i < fns.size(); ++i) {
    const std::string& b = fns[i].body;
    size_t n = 0;
    for (const Weight& w : k_weights)
      for (size_t k = b.find(w.token); k != std::string::npos; k = b.find(w.token, k + 1)) n += w.us;
    for (size_t j = 0; j < i; ++j) {
      const std::string call = fns[j].name + "(";
      for (size_t k = b.find(call); k != std::string::npos; k = b.find(call, k + 1))
        if (k == 0 || !(std::isalnum(static_cast<unsigned char>(b[k - 1])) || b[k - 1] == '_')) n += cost[j];
    }
    cost[i] = n;
  }
  for (size_t i = 0; i < fns.size(); ++i)
    if (fns[i].name == "main") return cost[i];
  return 0;
}

}  // namespace

size_t agsl_cost(const Program& p) {
  if (!gpu_constant_count(p)) return 0;
  // Each sampler costs about 60 ms of compile beyond its reads (fitted with
  // the weights above).
  return 8200 + weighted_ops(agsl_text(p)) + 60000 * p.sampler_list.size();
}

std::string agsl_cpu_reason(const Program& p) {
  if (p.flag_bits & NSL_CPU_ONLY) return "#pragma neui cpu_only";
  if (!gpu_constant_count(p)) return "more draw values than a GPU program takes";
  for (const Ins& in : p.pixel_code)
    if (in.op == OP_HASH2)
      return "integer bit operations (neui_hash / neui_noise): AGSL has no unsigned or bitwise integer math";
  if (gpu_constant_count(p) > k_agsl_max_constants)
    return "more than " + std::to_string(k_agsl_max_constants / 4) +
           " uniform vectors of draw values (GLES guarantees 224 in all)";
  const size_t cost = agsl_cost(p);
  if (cost > k_agsl_max_cost)
    return "too large to compile without a long first-frame stall: about " + std::to_string(cost / 1000) +
           " ms predicted (agsl_cost), the limit is " + std::to_string(k_agsl_max_cost / 1000) + " ms";
  return std::string();
}

std::string emit_agsl(const Program& p) {
  if (!agsl_cpu_reason(p).empty()) return std::string();
  return agsl_text(p);
}

std::string agsl_text(const Program& p) {
  const size_t floats = gpu_constant_count(p);
  const std::vector<int> slot = gpu_pool_slots(p);

  uint32_t used = 0;
  for (const Ins& in : p.pixel_code) used |= 1u << in.op;

  std::string s;
  s.reserve(4096 + p.pixel_code.size() * 32);
  s += "// Generated by neui from a .nsl program (src/shader/nsl_gpu.cpp), AGSL.\n";
  s += "uniform float4 n_c[" + std::to_string(floats / 4) + "];\n";
  s += "uniform float2 n_k;\n";
  for (size_t i = 0; i < p.sampler_list.size(); ++i) {
    const std::string n = std::to_string(i);
    s += "uniform shader n_t" + n + ";\n";
    s += "uniform float2 n_ts" + n + ";\n";
  }
  s += agsl_helpers(used);
  s += agsl_texel_helpers(p);
  s += agsl_pack((p.flag_bits & NSL_DITHER) != 0);
  s += "half4 main(float2 xy) {\n";
  s += "  float ix = floor(xy.x), iy = floor(xy.y);\n";
  if (p.pixel_regs > 0) {
    s += "  float ";
    for (int r = 0; r < p.pixel_regs; ++r) {
      if (r) s += r % 16 ? ", " : ",\n    ";
      s += reg(static_cast<uint16_t>(r));
    }
    s += ";\n";
  }
  // A texel register holds the texel's four bytes: its own float4, u<r>.
  {
    std::vector<char> texel_reg(static_cast<size_t>(p.pixel_regs), 0);
    std::string decl;
    for (const Ins& in : p.pixel_code)
      if (in.op == OP_TEXEL && !texel_reg[in.d]) {
        texel_reg[in.d] = 1;
        decl += (decl.empty() ? "  float4 " : ", ") + std::string("u") + std::to_string(in.d);
      }
    if (!decl.empty()) s += decl + ";\n";
  }
  s += "  " + reg(p.px) + " = n_div(" + SUB("(ix + 0.5)", C(0)) + ", " + C(4) + ");\n";
  s += "  " + reg(p.py) + " = n_div(" + SUB("(iy + 0.5)", C(1)) + ", " + C(4) + ");\n";
  static const char k_comp[] = "xyzw";
  // What the GPU compiler can prove equal, it folds: x - x to 0, x / x to 1,
  // x + (-x) to 0, atan(x, x) - wrong for NaN and infinities. Measured on the
  // emulator, it gets equalities three ways: (1) by merging identical
  // expressions (common-subexpression elimination; every emitted operation is
  // pure, the barrier included), (2) by canonicalising negation and abs before
  // merging ((-a) * (-b) became a * b, abs(-x) became abs(x), a + (-b) became
  // a - b, x + (-0.5) became x - 0.5), (3) by simplifying min(a, a), a select
  // with equal arms, floor of a floor. So:
  //  - the result of every negation and every abs goes through the barrier,
  //    so (2) has nothing to work on: every arithmetic, negation and abs
  //    result the compiler sees is opaque, and only syntactically identical
  //    expressions can compare equal;
  //  - so does every comparison result: with its plain 1.0 / 0.0 arms the
  //    compiler turned float(c) * x into c ? x : 0 (measured: 0 * inf came
  //    out 0); the emitter's own literal zeros in helpers (a texel outside
  //    the bitmap, exp2 below -126) are opaque zeros for the same reason;
  //  - those are found here by value numbering (commutative + * == != in
  //    canonical order; x + c and x - (-c) for a literal c as one value;
  //    min / max of equal operands, a select with equal arms and floor of a
  //    floor numbered as their operand), and wherever the two
  //    operands of -, / or atan have the same number, the second is hidden
  //    behind the barrier.
  // Tested by the device smoke's probe rows and its generated expressions
  // (tests/shader_gpu_smoke_android.cpp); another GPU compiler with another
  // rewrite rule could still fold something this does not hide.
  std::vector<size_t> vn(static_cast<size_t>(p.pixel_regs) + 1), tvn(vn.size());
  std::vector<char> is_floor;  // per value number: a floor() result
  std::map<size_t, uint32_t> literal;  // value number -> the literal's bits
  std::map<std::vector<size_t>, size_t> keys;
  for (size_t r = 0; r < vn.size(); ++r) {  // the inputs: all distinct
    vn[r] = 1 + 2 * r;
    tvn[r] = 2 + 2 * r;
  }
  size_t next_vn = 2 * vn.size() + 1;
  is_floor.assign(next_vn, 0);
  auto number = [&](const std::vector<size_t>& key) {
    auto it = keys.find(key);
    if (it != keys.end()) return it->second;
    is_floor.push_back(0);
    return keys[key] = next_vn++;
  };
  auto V = [&](uint16_t r) { return r < vn.size() ? vn[r] : 0; };
  for (const Ins& in : p.pixel_code) {
    const std::string d = reg(in.d), a = reg(in.a), b = reg(in.b), c = reg(in.c);
    const size_t va = V(in.a), vb = V(in.b);
    const bool same = va == vb;  // equal operands (the same number)
    std::string e;
    switch (in.op) {
      case OP_ADD:   e = ADD(a, b); break;
      case OP_SUB:   e = SUB(a, same ? B(b) : b); break;
      case OP_MUL:   e = MUL(a, b); break;
      case OP_DIV:   e = "n_div(" + a + ", " + (same ? B(b) : b) + ")"; break;
      case OP_NEG:   e = B("-" + a); break;
      // Comparisons, min, max and select with NaN made explicit (spec §10):
      // the compiler assumes no NaN and may rewrite a comparison into its
      // complement (measured: x != x folded to false).
      case OP_MIN:   e = "(" + N2(a, b) + " ? " + a + " : (" + b + " < " + a + " ? " + b + " : " + a + "))"; break;
      case OP_MAX:   e = "(" + N2(a, b) + " ? " + a + " : (" + a + " < " + b + " ? " + b + " : " + a + "))"; break;
      case OP_ABS:   e = B("abs(" + a + ")"); break;
      case OP_FLOOR: e = "floor(" + a + ")"; break;
      case OP_SQRT:  e = "n_sqrt(" + a + ")"; break;
      case OP_SIN:   e = "n_sin(" + a + ")"; break;
      case OP_COS:   e = "n_cos(" + a + ")"; break;
      case OP_EXP2:  e = "n_exp2(" + a + ")"; break;
      case OP_LOG2:  e = "n_log2(" + a + ")"; break;
      case OP_ATAN2: e = "n_atan2(" + a + ", " + (same ? B(b) : b) + ")"; break;
      case OP_LT:    e = B("(" + N2(a, b) + " ? 0.0 : (" + a + " < " + b + " ? 1.0 : 0.0))"); break;
      case OP_LE:    e = B("(" + N2(a, b) + " ? 0.0 : (" + a + " <= " + b + " ? 1.0 : 0.0))"); break;
      case OP_EQ:    e = B("(" + N2(a, b) + " ? 0.0 : (" + a + " == " + b + " ? 1.0 : 0.0))"); break;
      // (The compiler lowers `!=` to !(==), so a NaN reaches != through OP_EQ;
      // OP_NE itself comes only from `^^` on booleans.)
      case OP_NE:    e = B("(" + N2(a, b) + " ? 1.0 : (" + a + " != " + b + " ? 1.0 : 0.0))"); break;
      case OP_SEL:   e = "((n_nan(" + a + ") || " + a + " != 0.0) ? " + b + " : " + c + ")"; break;
      case OP_LOAD: {
        const int sl = slot[in.a];
        // A literal 0 lets the compiler fold x * 0 to 0, 0 * x and x + 0 to x
        // and drop the sign of zero (measured: NaN * 0.0 came out 0, (-x) *
        // 0.0 lost its sign): it is made opaque through the barrier (-0 as
        // the negated opaque 0). A literal +-1 too: x * 1 and x * -1 are
        // exact, but the compiler rewrites them to x and -x, which then
        // match the (barriered) negation of x elsewhere - measured with the
        // device smoke's generated expressions: (i * -1.0) / ((-i) * 1.0)
        // and atan(i * -1.0, (-i) * 1.0) folded for an infinite i without
        // this barrier, and every generated expression was exact with it.
        // Other literals give the compiler nothing to fold against NaN or
        // infinity.
        const float v = p.pixel_pool[in.a].value;
        if (sl >= 0) e = C(sl);
        else if (v == 0.0f) e = std::signbit(v) ? "-n_b(0.0)" : "n_b(0.0)";
        else if (v == 1.0f || v == -1.0f) e = B(A(v));
        else e = A(v);
        break;
      }
      case OP_TEXEL:
        s += "  u" + std::to_string(in.d) + " = n_texel" + std::to_string(texel_sampler(in.c)) + "(" + a + ", " +
             b + ");\n";
        if (in.d < tvn.size()) tvn[in.d] = number({ OP_COUNT + 1u, va, vb, in.c });
        continue;
      case OP_CHANNEL:
        e = "u" + std::to_string(in.a) + "." + k_comp[channel_shift(in.c) / 8];
        break;
      default: return std::string();
    }
    s += "  " + d + " = " + e + ";\n";
    // The value the register holds now.
    size_t v;
    switch (in.op) {
      case OP_MIN: case OP_MAX:  // min(a, a) is a
        v = same ? va : number({ size_t(in.op), va, vb });
        break;
      case OP_FLOOR:  // floor(floor(x)) is floor(x)
        if (va < is_floor.size() && is_floor[va]) v = va;
        else {
          v = number({ size_t(in.op), va });
          is_floor[v] = 1;
        }
        break;
      case OP_ADD: case OP_SUB: {
        // x + c, c + x and x - (-c) for a literal c: the compiler turns one
        // into the other (measured: x + (-0.5) and x - 0.5 merged).
        auto lit = [&](size_t n, uint32_t& bits) {
          auto it = literal.find(n);
          if (it == literal.end()) return false;
          bits = it->second;
          return true;
        };
        uint32_t ca = 0, cb = 0;
        const bool la = lit(va, ca), lb = lit(vb, cb);
        if (lb && !la) {
          if (in.op == OP_SUB) cb ^= 0x80000000u;
          v = number({ size_t(OP_COUNT + 2u), va, size_t(cb) });
        } else if (in.op == OP_ADD && la && !lb) {
          v = number({ size_t(OP_COUNT + 2u), vb, size_t(ca) });
        } else if (in.op == OP_ADD) {
          v = number({ size_t(in.op), std::min(va, vb), std::max(va, vb) });
        } else {
          v = number({ size_t(in.op), va, vb });
        }
        break;
      }
      case OP_MUL: case OP_EQ: case OP_NE:  // commutative
        v = number({ size_t(in.op), std::min(va, vb), std::max(va, vb) });
        break;
      case OP_SEL: {  // a select with equal arms is that arm
        const size_t vc = V(in.c);
        v = vb == vc ? vb : number({ size_t(in.op), va, vb, vc });
        break;
      }
      case OP_LOAD: {
        const int sl = slot[in.a];
        float lit = p.pixel_pool[in.a].value;
        uint32_t lb;
        std::memcpy(&lb, &lit, sizeof lb);
        v = number({ size_t(in.op), sl >= 0 ? 0u : 1u, sl >= 0 ? size_t(sl) : size_t(lb) });
        if (sl < 0) literal[v] = lb;
        break;
      }
      case OP_CHANNEL: v = number({ size_t(in.op), in.a < tvn.size() ? tvn[in.a] : 0, in.c }); break;
      default:
        v = op_arity(in.op) == 1 ? number({ size_t(in.op), va }) : number({ size_t(in.op), va, vb });
        break;
    }
    if (in.d < vn.size()) vn[in.d] = v;
  }
  s += "  return n_pack(" + reg(p.out[0]) + ", " + reg(p.out[1]) + ", " + reg(p.out[2]) + ", " +
       reg(p.out[3]) + ", ix, iy);\n";
  s += "}\n";
  return s;
}

}  // namespace nsl
}  // namespace neui
