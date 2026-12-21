#include "neui_test.h"

// The GPU form of .nsl programs (src/shader/nsl_gpu.cpp: emit_hlsl,
// gpu_constants) and the host's choice between it and the CPU path
// (hosts/shared/shader_layer.h shader_paint, ShaderCache::gpu_program), with
// a fake backend that records shader-program calls. Whether the HLSL runs and
// matches the CPU is checked on Windows by tests/shader_gpu_smoke.cpp.

#include "asset_store.h"
#include "painter.h"
#include "shader_api.h"
#include "shader_layer.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace neui_detail;
namespace nsl = neui::nsl;

namespace {

std::shared_ptr<const nsl::Program> build(const char* src)
{
  nsl::CompileResult r = nsl::compile(src, std::strlen(src), "gpu.nsl");
  if (!r.program) std::fprintf(stderr, "  compile error: %s\n", r.error.c_str());
  return r.program;
}

bool has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

uint32_t crc32(const std::string& s)
{
  uint32_t crc = ~0u;
  for (unsigned char ch : s) {
    crc ^= ch;
    for (int j = 0; j < 8; ++j) crc = (crc & 1u) ? 0xEDB88320u ^ (crc >> 1) : crc >> 1;
  }
  return ~crc;
}

const char* const k_ring_glow = R"(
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
})";

const char* const k_everything = R"(
#pragma neui dither
uniform float k = 2.0;
vec4 main(vec2 p) {
  float a = sin(p.x) + cos(p.y) + exp2(p.x * 0.01) + log2(p.y + 1.0) + atan(p.x, p.y);
  float n = neui_noise(p * 0.1) + neui_hash(p);
  return vec4(fract(a), n * 0.5, k * 3.0, step(0.5, fract(p.x)));
})";

const char* const k_flat = "vec4 main(vec2 p) { return vec4(p.x / neui_size.x, 0.5, 0.25, 1.0); }";

const char* const k_cpu_only = "#pragma neui cpu_only\nvec4 main(vec2 p) { return vec4(1.0); }";

}  // namespace

// ---- The emitter ---------------------------------------------------------------

TEST_CASE("shader gpu: emit_hlsl writes a D2D effect pixel shader")
{
  auto prog = build(k_ring_glow);
  REQUIRE(prog != nullptr);
  const std::string h = nsl::emit_hlsl(*prog);
  REQUIRE(!h.empty());
  CHECK(has(h, "float4 main(float4 pos : SV_POSITION, float4 scene : SCENE_POSITION) : SV_Target"));
  CHECK(has(h, "cbuffer C : register(b0) { float4 c["));
  const size_t n = nsl::gpu_constant_count(*prog);
  CHECK(n >= 8u);
  CHECK_EQ(n % 4, 0u);
  CHECK(has(h, ("float4 c[" + std::to_string(n / 4) + "]").c_str()));
  CHECK(has(h, "n_exp2"));          // exp() lowers to exp2
  CHECK_FALSE(has(h, "n_sin"));     // helpers only when used
  CHECK_FALSE(has(h, "n_hash2"));
  CHECK_FALSE(has(h, "n_bayer"));   // no dither pragma
  CHECK(has(h, "precise float"));
  CHECK(nsl::emit_hlsl(*prog) == h);  // deterministic
}

TEST_CASE("shader gpu: every op has an HLSL form")
{
  auto prog = build(k_everything);
  REQUIRE(prog != nullptr);
  const std::string h = nsl::emit_hlsl(*prog);
  REQUIRE(!h.empty());
  for (const char* f : { "n_sin(", "n_cos(", "n_exp2(", "n_log2(", "n_atan2(", "n_hash2(", "n_bayer[" })
    CHECK(has(h, f));
  // No GPU intrinsic stands in for neui's math.
  for (const char* f : { " sin(", " cos(", " exp2(", " log2(", " atan2(", " exp(", " log(" })
    CHECK_FALSE(has(h, f));
}

TEST_CASE("shader gpu: cpu_only programs have no GPU form")
{
  auto prog = build(k_cpu_only);
  REQUIRE(prog != nullptr);
  CHECK(nsl::emit_hlsl(*prog).empty());
  CHECK_EQ(nsl::gpu_constant_count(*prog), 0u);
  nsl::Draw d;
  d.w = d.h = 8.0f;
  float buf[8] = {};
  CHECK_FALSE(nsl::gpu_constants(*prog, d, buf));
}

TEST_CASE("shader gpu: the emitted text is pinned")
{
  // Text goldens: the compiler numbers its IR canonically, so the HLSL is
  // the same with every C++ compiler and standard library. Update them when
  // the emitter or the compiler's output changes on purpose, and run the
  // Windows smoke test.
  auto a = build(k_ring_glow), b = build(k_everything);
  REQUIRE(a != nullptr);
  REQUIRE(b != nullptr);
  CHECK_EQ(crc32(nsl::emit_hlsl(*a)), 0x13f193cfu);
  CHECK_EQ(crc32(nsl::emit_hlsl(*b)), 0x39d023edu);
}

TEST_CASE("shader gpu: a program that samples reads its textures with Load")
{
  // Two samplers, each edge mode and both filters; the text is pinned like
  // the others (the D2D smoke test runs programs of this shape).
  auto p = build(R"(
#pragma neui sampler a repeat
#pragma neui sampler b border nearest
uniform sampler2D a;
uniform sampler2D b;
uniform sampler2D c;
vec4 main(vec2 p) {
  vec2 uv = p / neui_size;
  return texture2D(a, uv * 3.0) * 0.5 + texture2D(b, uv - 0.25) * 0.25 + texture2D(c, uv) * 0.25;
})");
  REQUIRE(p != nullptr);
  const std::string h = nsl::emit_hlsl(*p);
  for (const char* f : { "Texture2D<float4> t0 : register(t0);", "Texture2D<float4> t1 : register(t1);",
                         "Texture2D<float4> t2 : register(t2);", "x = x % iw;", "return 0u;",
                         "x = clamp(x, 0, iw - 1);", ".Load(int3(x, y, 0))", "= n_texel2(" })
    CHECK(has(h, f));
  CHECK_FALSE(has(h, "Sample("));  // never the hardware's filtering
  CHECK_EQ(crc32(h), 0x769149d7u);
}

// ---- The AGSL form (Android RuntimeShader, plans/android-host.md Stage 8) -------

namespace {

// Every rounding operation goes through n_b (the fast-math barrier): in main
// and in every helper but the ones whose arithmetic is exact in any order,
// each + - * / must be the direct operation of an n_b( ) call, unless it is
// one of the listed exact forms (whole numbers below 2^24, powers of two, the
// output scaling). Returns the offending lines.
std::vector<std::string> unbarriered(const std::string& s)
{
  static const char* const k_exempt_fns[] = { "n_pow2", "n_bayer", "n_tc", "n_imod", "n_wrap", "n_texel",
                                              "n_nan", "n_b", "n_clamp01" };
  // Exact forms, each in the helper (or main) it belongs to.
  struct Exact { const char* fn; const char* text; };
  static const Exact k_exact[] = {
    { "n_pack", "ix + 1.0" }, { "n_pack", "iy + 1.0" }, { "n_pack", "(n_bayer(ix, iy) + 0.5) / 16.0" },
    { "n_pack", " / 255.0" }, { "n_pack", "a8) * (" }, { "main", "ix + 0.5" }, { "main", "iy + 0.5" },
    { "n_reduce", "k - 4.0 * floor(k * 0.25)" }, { "n_exp2", "r * 2.0" }, { "n_log2", "m * 0.5" },
    { "n_log2", "e + 1.0" }, { "n_log2", "x * 8388608.0" }, { "n_div", "-n_k.x" }, { "n_log2", "-n_k.x" },
  };

  std::vector<std::string> bad;
  std::string fn;
  std::vector<std::string> stack;  // the name before each open '('
  size_t pos = 0;
  while (pos < s.size()) {
    size_t eol = s.find('\n', pos);
    if (eol == std::string::npos) eol = s.size();
    const std::string line = s.substr(pos, eol - pos);
    pos = eol + 1;
    if (!line.empty() && line[0] != ' ' && line[0] != '}' && line.find('(') != std::string::npos &&
        line.find("uniform") == std::string::npos) {
      const size_t par = line.find('('), sp = line.rfind(' ', par);
      fn = line.substr(sp + 1, par - sp - 1);
    }
    bool exempt_fn = false;
    for (const char* e : k_exempt_fns)
      if (fn.compare(0, std::strlen(e), e) == 0 && (fn.size() == std::strlen(e) || std::isdigit(fn[std::strlen(e)])))
        exempt_fn = true;
    if (exempt_fn) continue;
    // n_log2's normalisation: powers of two and whole exponents.
    if (fn == "n_log2" && (line.rfind("  e = m", 0) == 0 || line.rfind("  m = m", 0) == 0)) continue;
    stack.clear();
    for (size_t i = 0; i < line.size(); ++i) {
      const char ch = line[i];
      if (ch == '(') {
        size_t j = i;
        while (j > 0 && (std::isalnum(static_cast<unsigned char>(line[j - 1])) || line[j - 1] == '_')) --j;
        stack.push_back(line.substr(j, i - j));
      } else if (ch == ')') {
        if (!stack.empty()) stack.pop_back();
      } else if ((ch == '+' || ch == '-' || ch == '*' || ch == '/') && i > 0 && i + 1 < line.size() &&
                 line[i - 1] == ' ' && line[i + 1] == ' ') {
        if (!stack.empty() && stack.back() == "n_b") continue;
        bool ok = false;
        for (const Exact& x : k_exact) {
          if (fn != x.fn) continue;
          for (size_t f = line.find(x.text); f != std::string::npos && !ok; f = line.find(x.text, f + 1))
            ok = i >= f && i < f + std::strlen(x.text);
        }
        if (!ok) bad.push_back(fn + ": " + line);
      }
    }
  }
  return bad;
}

bool every_op_barriered(const std::string& s)
{
  const auto bad = unbarriered(s);
  for (size_t i = 0; i < bad.size() && i < 5; ++i) std::fprintf(stderr, "  not under the barrier: %s\n", bad[i].c_str());
  return bad.empty();
}

// Nothing AGSL refuses (Stage 0, item 9): integer bit operations, unsigned
// types, bit casts, `precise`, while loops, a non-constant array index.
bool agsl_clean(const std::string& s)
{
  for (const char* bad : { "^", "<<", ">>", "%", "uint", "asfloat", "asuint", "precise", "while", "isnan",
                           "Texture2D", "cbuffer", "static const" })
    if (s.find(bad) != std::string::npos) {
      std::fprintf(stderr, "  AGSL contains '%s'\n", bad);
      return false;
    }
  // & and | only as the logical && and ||.
  for (size_t i = 0; i < s.size(); ++i)
    if (s[i] == '&' || s[i] == '|') {
      if (i + 1 < s.size() && s[i + 1] == s[i]) { ++i; continue; }
      std::fprintf(stderr, "  AGSL has a bitwise '%c'\n", s[i]);
      return false;
    }
  for (size_t i = s.find('['); i != std::string::npos; i = s.find('[', i + 1)) {
    size_t j = i + 1;
    while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) ++j;
    if (j == i + 1 || s[j] != ']') {
      std::fprintf(stderr, "  AGSL indexes an array with '%s'\n", s.substr(i, 12).c_str());
      return false;
    }
  }
  return true;
}

}  // namespace

TEST_CASE("shader gpu: emit_agsl writes a RuntimeShader program")
{
  auto prog = build(k_ring_glow);
  REQUIRE(prog != nullptr);
  CHECK(nsl::agsl_cpu_reason(*prog).empty());
  const std::string a = nsl::emit_agsl(*prog);
  REQUIRE(!a.empty());
  CHECK(has(a, "half4 main(float2 xy) {"));
  const size_t n = nsl::gpu_constant_count(*prog);
  CHECK(has(a, ("uniform float4 n_c[" + std::to_string(n / 4) + "];").c_str()));
  CHECK(has(a, "uniform float2 n_k;"));
  CHECK(has(a, "float n_b(float x) { return min(x, x + n_k.x); }"));
  CHECK(has(a, "bool n_nan(float x) { return abs(x) != min(abs(x), n_k.x); }"));
  CHECK_FALSE(has(a, " != r"));  // no x != x NaN test (the compiler folds it)
  CHECK(has(a, "n_exp2("));
  CHECK_FALSE(has(a, "n_sin("));       // helpers only when used
  CHECK_FALSE(has(a, "n_bayer("));     // no dither pragma
  CHECK_FALSE(has(a, "uniform shader"));
  CHECK(agsl_clean(a));
  CHECK(every_op_barriered(a));
  CHECK(nsl::emit_agsl(*prog) == a);  // deterministic
}

TEST_CASE("shader gpu: AGSL has every op but the integer hash")
{
  // Everything but neui_hash / neui_noise.
  auto prog = build(R"(
#pragma neui dither
uniform float k = 2.0;
vec4 main(vec2 p) {
  float a = sin(p.x) + cos(p.y) + exp2(p.x * 0.01) + log2(p.y + 1.0) + atan(p.x, p.y) + sqrt(p.x) / (p.y + 1.0);
  return vec4(fract(a), min(a, 0.5) * max(a, 0.25), k * 3.0, step(0.5, fract(p.x)));
})");
  REQUIRE(prog != nullptr);
  const std::string a = nsl::emit_agsl(*prog);
  REQUIRE(!a.empty());
  for (const char* f : { "n_sin(", "n_cos(", "n_exp2(", "n_log2(", "n_atan2(", "n_sqrt(", "n_div(", "n_bayer(",
                         "n_pow2(", "n_reduce(" })
    CHECK(has(a, f));
  // No GPU intrinsic stands in for neui's math.
  for (const char* f : { " sin(", " cos(", " exp2(", " log2(", " atan(", " exp(", " log(", " pow(" })
    CHECK_FALSE(has(a, f));
  CHECK(agsl_clean(a));
  CHECK(every_op_barriered(a));

  // The hash has no AGSL form: the library keeps the program on the CPU and
  // says why.
  auto hashed = build(k_everything);
  REQUIRE(hashed != nullptr);
  CHECK(nsl::emit_agsl(*hashed).empty());
  CHECK(has(nsl::agsl_cpu_reason(*hashed), "neui_hash"));
  CHECK(!nsl::emit_hlsl(*hashed).empty());  // D2D still runs it
  auto noise = build("vec4 main(vec2 p) { return vec4(neui_noise(p * 0.1)); }");
  REQUIRE(noise != nullptr);
  CHECK(nsl::emit_agsl(*noise).empty());
  CHECK(has(nsl::agsl_cpu_reason(*noise), "neui_noise"));
  // cpu_only, too.
  auto co = build(k_cpu_only);
  REQUIRE(co != nullptr);
  CHECK(nsl::emit_agsl(*co).empty());
  CHECK(has(nsl::agsl_cpu_reason(*co), "cpu_only"));
}

TEST_CASE("shader gpu: AGSL float literals read back exactly")
{
  // Constants of the pixel pool become literals with 9 significant digits;
  // each must parse back to the same float. Infinities and NaN come from n_k.
  auto prog = build(R"(
vec4 main(vec2 p) {
  return vec4(p.x * 0.1 + 1e-7, p.y * 3.14159265 - 123456.789, p.x * 1e30, p.y * 1.17549435e-38);
})");
  REQUIRE(prog != nullptr);
  const std::string a = nsl::emit_agsl(*prog);
  REQUIRE(!a.empty());
  int checked = 0;
  for (const float f : { 0.1f, 1e-7f, 3.14159265f, 123456.789f, 1e30f, 1.17549435e-38f }) {
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.9g", static_cast<double>(f));
    if (!has(a, buf)) continue;
    ++checked;
    CHECK(std::strtof(buf, nullptr) == f);
  }
  CHECK(checked >= 4);
  // No inf / nan tokens (n_nan is the helper, not a literal).
  for (size_t i = a.find("nan"); i != std::string::npos; i = a.find("nan", i + 1)) CHECK(i >= 2 && a.compare(i - 2, 2, "n_") == 0);
  CHECK_FALSE(has(a, "inf"));
}

TEST_CASE("shader gpu: an AGSL program that samples evaluates raw texels")
{
  auto p = build(R"(
#pragma neui sampler a repeat
#pragma neui sampler b border nearest
uniform sampler2D a;
uniform sampler2D b;
uniform sampler2D c;
vec4 main(vec2 p) {
  vec2 uv = p / neui_size;
  return texture2D(a, uv * 3.0) * 0.5 + texture2D(b, uv - 0.25) * 0.25 + texture2D(c, uv) * 0.25;
})");
  REQUIRE(p != nullptr);
  // Three samplers and five reads are over the compile-cost limit (CPU);
  // the text is checked all the same.
  CHECK(nsl::emit_agsl(*p).empty());
  const std::string a = nsl::agsl_text(*p);
  REQUIRE(!a.empty());
  for (const char* f : { "uniform shader n_t0;", "uniform shader n_t1;", "uniform shader n_t2;",
                         "uniform float2 n_ts0;", "uniform float2 n_ts2;", "x = n_wrap(x, w);",
                         "x = clamp(x, 0.0, w - 1.0);", "return float4(n_b(0.0));", ".eval(float2(x + 0.5, y + 0.5))",
                         "floor(c.bgra * 255.0 + 0.5)", "= n_texel2(" })
    CHECK(has(a, f));
  CHECK(agsl_clean(a));
  CHECK(every_op_barriered(a));
}

TEST_CASE("shader gpu: AGSL handles NaN and the IEEE corner cases explicitly")
{
  // The GPU compilers assume no NaN: every comparison, min, max and select
  // tests its operands with n_nan; division and sqrt handle a zero divisor,
  // a negative root and NaN without the GPU's own operation.
  auto prog = build(R"(
vec4 main(vec2 p) {
  float a = sqrt(p.x - 4.0) / (p.y - 3.0);
  return vec4(a < 0.5 ? 1.0 : 0.0, a <= p.y ? 0.25 : 0.75, min(a, p.x) + max(a, p.y), a != p.x ? 1.0 : 0.0);
})");
  REQUIRE(prog != nullptr);
  const std::string a = nsl::emit_agsl(*prog);
  REQUIRE(!a.empty());
  for (const char* f : { "if (n_nan(a) || n_nan(b)) return n_k.y;", "if (b == 0.0) {", "if (a == 0.0) return n_k.y;",
                         "if (x < 0.0 || n_nan(x)) return n_k.y;", "(n_nan(r", "? 0.0 : (" })
    CHECK(has(a, f));
  // Every comparison in main is guarded.
  const std::string m = a.substr(a.find("half4 main("));
  for (const char* op : { " < ", " <= ", " == ", " != " }) {
    for (size_t i = m.find(op); i != std::string::npos; i = m.find(op, i + 1)) {
      const size_t ls = m.rfind('\n', i) + 1;
      CHECK(m.find("n_nan(", ls) < m.find('\n', i));
    }
  }
}

TEST_CASE("shader gpu: AGSL gives the compiler nothing to fold against NaN or infinity")
{
  // Literal 0 and +-1 go through the barrier (x * 0.0 must stay NaN for a
  // NaN x, (-y) * 0.0 must keep the sign of zero; x * -1.0 must not become
  // the same expression as a negation of x); -0 is the negated opaque 0.
  // The same register on both sides of -, / and atan is hidden too (x - x
  // is NaN for an infinite x).
  auto p = build(R"(
vec4 main(vec2 p) {
  float z = sqrt(p.x - 40.0);
  float i = 1.0 / (floor(p.x) - 48.0);
  return vec4(z * 0.0 + 1.0, i - i, i / i + atan(i, i), (48.0 - floor(p.x)) * 0.0);
})");
  REQUIRE(p != nullptr);
  const std::string a = nsl::emit_agsl(*p);
  REQUIRE(!a.empty());
  const std::string m = a.substr(a.find("half4 main("));
  CHECK(has(m, "= n_b(0.0);"));
  CHECK(has(m, "= n_b(1.0);"));
  CHECK_FALSE(has(m, "= 0.0;"));
  CHECK_FALSE(has(m, "= 1.0;"));
  // x - x, x / x, atan(x, x): the second operand hidden.
  for (const char* f : { " - n_b(r", "n_div(r", "n_atan2(r" }) CHECK(has(m, f));
  bool hidden_div = false, hidden_atan = false;
  for (size_t i = m.find("n_div(r"); i != std::string::npos; i = m.find("n_div(r", i + 1))
    hidden_div |= m.compare(m.find(", ", i) + 2, 4, "n_b(") == 0;
  for (size_t i = m.find("n_atan2(r"); i != std::string::npos; i = m.find("n_atan2(r", i + 1))
    hidden_atan |= m.compare(m.find(", ", i) + 2, 4, "n_b(") == 0;
  CHECK(hidden_div);
  CHECK(hidden_atan);
  // The HLSL form is not touched by any of it.
  CHECK_FALSE(has(nsl::emit_hlsl(*p), "n_b("));
  auto neg = build("vec4 main(vec2 p) { return vec4(p.x * -0.0, 0.5, 0.5, 1.0); }");
  REQUIRE(neg != nullptr);
  CHECK(has(nsl::emit_agsl(*neg), "-n_b(0.0)"));
}

TEST_CASE("shader gpu: AGSL makes negation and abs opaque and hides equal values")
{
  // The GPU compiler canonicalises negation and abs before it merges equal
  // expressions ((-i) * (-y) became i * y, abs(-i) became abs(i)) and then
  // folds x - x, x / x, atan(x, x) - wrong for an infinite x (the device
  // smoke's P_* rows). So every negation and abs result is behind the barrier,
  // and the emitter numbers values to find the operands that are still the
  // same expression: commuted, x + c against x - (-c), min(x, x), a select
  // with equal arms, floor(floor(x)).
  auto p = build(R"(
vec4 main(vec2 p) {
  float x = floor(p.x) - 48.0, y = floor(p.y) - 7.0;
  float i = 1.0 / x;
  float a = (y * i) - (i * y);
  float b = (i + 2.5) - (i - (-2.5));
  float c = min(i, i) - i;
  float d = floor(floor(i)) - floor(i);
  return vec4(a + b, c + d, (-i) * (-y), abs(-i));
})");
  REQUIRE(p != nullptr);
  const std::string a = nsl::emit_agsl(*p);
  REQUIRE(!a.empty());
  const std::string m = a.substr(a.find("half4 main("));
  size_t hidden_sub = 0;
  for (size_t k = m.find(" - n_b(r"); k != std::string::npos; k = m.find(" - n_b(r", k + 1)) ++hidden_sub;
  CHECK(hidden_sub == 4);  // a, b, c, d
  // Negation and abs: never bare.
  CHECK(has(m, "n_b(-r"));
  CHECK(has(m, "n_b(abs(r"));
  for (size_t k = m.find(" = -r"); k != std::string::npos; k = m.find(" = -r", k + 1)) CHECK(false);
  for (size_t k = m.find(" = abs("); k != std::string::npos; k = m.find(" = abs(", k + 1)) CHECK(false);
  // Different values stay plain: no barrier on the second operand.
  auto q = build("vec4 main(vec2 p) { float i = 1.0 / (p.x - 3.0); return vec4(i - p.y, (i + 2.5) - (i + 3.5), 0.5, 1.0); }");
  REQUIRE(q != nullptr);
  const std::string qa = nsl::emit_agsl(*q);
  CHECK_FALSE(has(qa.substr(qa.find("half4 main(")), " - n_b(r"));
  // The HLSL form is not touched.
  CHECK_FALSE(has(nsl::emit_hlsl(*p), "n_b("));
  // A comparison used as a number is opaque too: its 0 / 1 arms would let the
  // compiler turn mask * x into a select, folding 0 * inf to 0.
  auto c = build("vec4 main(vec2 p) { float i = 1.0 / (floor(p.x) - 48.0); return vec4(float(p.y > 20.0) * i, 0.5, 0.5, 1.0); }");
  REQUIRE(c != nullptr);
  const std::string ca = nsl::emit_agsl(*c);
  const std::string cm = ca.substr(ca.find("half4 main("));
  CHECK(has(cm, "= n_b(((n_nan("));
  // The emitter's own literal zeros in helpers are opaque as well.
  CHECK(has(ca, "? n_b(0.0) : r;") || !has(ca, "n_exp2("));
}

TEST_CASE("shader gpu: a negation weighs in agsl_cost")
{
  // 198 lines of negations once compiled in about 277 ms on the emulator
  // while predicted under the limit; each negation is a barrier now, and
  // the shape is predicted over it.
  std::string src = "vec4 main(vec2 p) {\n  float v = p.x * 0.01, w = p.y * 0.013 + 1.5;\n";
  for (int i = 0; i < 198; ++i) {
    char b[120];
    std::snprintf(b, sizeof b, "  v = -(v * %.3f); w = -(w - v); v = -v - w;\n", 1.0 + 0.01 * i);
    src += b;
  }
  src += "  return vec4(fract(v), fract(w), 0.5, 1.0);\n}\n";
  auto p = build(src.c_str());
  REQUIRE(p != nullptr);
  CHECK(nsl::agsl_cost(*p) > nsl::k_agsl_max_cost);
  CHECK(nsl::emit_agsl(*p).empty());
  CHECK(!nsl::agsl_text(*p).empty());
}

TEST_CASE("shader gpu: the compile-cost and constant limits keep large programs on the CPU")
{
  auto small = build(k_ring_glow);
  REQUIRE(small != nullptr);
  CHECK(nsl::agsl_cost(*small) > 0u);
  CHECK(nsl::agsl_cost(*small) < nsl::k_agsl_max_cost);
  // A loop of transcendentals: legal .nsl, too large to compile quickly.
  std::string src = "vec4 main(vec2 p) {\n  float v = p.x;\n";
  for (int i = 0; i < 6; ++i)
    src += "  v = sin(v) + cos(v) + atan(v, p.y + 1.0) + sqrt(abs(v) + 1.0) + exp2(-abs(v)) + log2(abs(v) + 1.0) + v / (p.x + 1.0);\n";
  src += "  return vec4(fract(v));\n}\n";
  auto big = build(src.c_str());
  REQUIRE(big != nullptr);
  CHECK(nsl::agsl_cost(*big) > nsl::k_agsl_max_cost);
  CHECK(has(nsl::agsl_cpu_reason(*big), "first-frame stall"));
  CHECK(nsl::emit_agsl(*big).empty());
  CHECK(!nsl::agsl_text(*big).empty());   // the measurement path still has it
  CHECK(!nsl::emit_hlsl(*big).empty());   // D2D compiles in the background: no limit there
  // The cost grows with what the helpers expand to, not with the text: a
  // division weighs its correction, a sampler and its reads their weights.
  auto div = build("vec4 main(vec2 p) { return vec4(p.x / (p.y + 1.0)); }");
  auto mul = build("vec4 main(vec2 p) { return vec4(p.x * (p.y + 1.0)); }");
  REQUIRE(div != nullptr);
  REQUIRE(mul != nullptr);
  CHECK(nsl::agsl_cost(*div) > nsl::agsl_cost(*mul) + 1000);
  auto tex = build("uniform sampler2D s;\nvec4 main(vec2 p) { return texture2D(s, p / neui_size); }");
  REQUIRE(tex != nullptr);
  CHECK(nsl::agsl_cost(*tex) > 12000u + nsl::agsl_text(*tex).size());
  // More draw values than 192 uniform vectors: CPU. 32 uniforms, and every
  // product and sum of two of them is a value of its own computed per draw.
  std::string many;
  for (int i = 0; i < 32; ++i) many += "uniform float f" + std::to_string(i) + " = " + std::to_string(i + 2) + ".5;\n";
  many += "vec4 main(vec2 p) {\n  float s = 0.0;\n";
  for (int i = 0; i < 32; ++i)
    for (int j = i + 1; j < 32; ++j) {
      const std::string a = "f" + std::to_string(i), b = "f" + std::to_string(j);
      many += "  s += p.x * (" + a + " * " + b + ") + p.y * (" + a + " + " + b + ");\n";
    }
  many += "  return vec4(fract(s));\n}\n";
  auto wide = build(many.c_str());
  REQUIRE(wide != nullptr);
  CHECK(nsl::gpu_constant_count(*wide) > nsl::k_agsl_max_constants);
  CHECK(has(nsl::agsl_cpu_reason(*wide), "uniform vectors"));
  CHECK(nsl::emit_agsl(*wide).empty());
}

TEST_CASE("shader gpu: the AGSL text is pinned")
{
  // Text goldens, as for HLSL: update them when the emitter or the compiler's
  // output changes on purpose, and run neui_shader_gpu_smoke_android.
  auto a = build(k_ring_glow);
  REQUIRE(a != nullptr);
  // Changed when negation, abs and comparison results went behind the barrier
  // and the value numbering began hiding equal operands.
  CHECK_EQ(crc32(nsl::emit_agsl(*a)), 0x31fed24eu);
}

// ---- The constants -------------------------------------------------------------

TEST_CASE("shader gpu: constants carry the pixel grid and the draw values")
{
  auto prog = build(k_everything);
  REQUIRE(prog != nullptr);
  const size_t n = nsl::gpu_constant_count(*prog);
  std::vector<float> c(n, -1.0f);
  nsl::Draw d;
  d.x = 10.25f / 1.5f;  // device origin 10.25
  d.y = 3.0f;           // device origin 4.5
  d.w = 20.0f;
  d.h = 10.0f;
  d.scale = 1.5f;
  REQUIRE(nsl::gpu_constants(*prog, d, c.data()));
  const nsl::Placement pl = nsl::placement(d);
  CHECK_EQ(pl.x, 10);
  CHECK_EQ(pl.y, 4);
  CHECK_APPROX(c[0], 0.25);                    // fx
  CHECK_APPROX(c[1], 0.5);                     // fy
  CHECK_APPROX(c[2], 0.25 + 30.0);             // X1, from the floored origin
  CHECK_APPROX(c[3], 0.5 + 15.0);              // Y1
  CHECK_EQ(c[4], 1.5f);                        // scale
  CHECK_EQ(c[nsl::k_gpu_opacity], 1.0f);
  CHECK_EQ(nsl::k_gpu_opacity, size_t(NEUI_SHADER_OPACITY_INDEX));
  // k * 3.0 is draw-time work: its value travels in the buffer.
  bool six = false;
  for (size_t i = 8; i < n; ++i) six = six || c[i] == 6.0f;
  CHECK(six);
  const float k5 = 5.0f;
  d.uniforms = &k5;
  REQUIRE(nsl::gpu_constants(*prog, d, c.data()));
  bool fifteen = false;
  for (size_t i = 8; i < n; ++i) fifteen = fifteen || c[i] == 15.0f;
  CHECK(fifteen);
  // An empty placement writes nothing.
  d.w = 0.0f;
  CHECK_FALSE(nsl::gpu_constants(*prog, d, c.data()));
}

// ---- The host's choice ----------------------------------------------------------

namespace {

struct GpuBackend {
  int creates = 0, destroys = 0, gpu_draws = 0, bitmaps = 0;
  bool create_ok = true, draw_ok = true;
  int lang = NEUI_SHADER_LANG_HLSL_D2D;  // what the backend compiles
  int last_lang = 0;
  std::string last_src;
  int32_t x = 0, y = 0;
  uint32_t w = 0, h = 0;
  std::vector<float> constants;
  float m[6] = { 1, 0, 0, 1, 0, 0 };
  neui_render_backend_t table{};
};
GpuBackend* g_gb = nullptr;

void* NEUI_ABI gb_create_program(int lang, const char* src, size_t len)
{
  ++g_gb->creates;
  g_gb->last_src.assign(src, len);
  g_gb->last_lang = lang;
  if (lang != g_gb->lang || !g_gb->create_ok) return nullptr;
  return reinterpret_cast<void*>(uintptr_t(0x5000 + g_gb->creates));
}
void NEUI_ABI gb_destroy_program(void*) { ++g_gb->destroys; }
int NEUI_ABI gb_language(void) { return g_gb->lang; }
bool NEUI_ABI gb_draw_program(neui_render_ctx_t, void*, int32_t x, int32_t y, uint32_t w, uint32_t h,
                              const float* c, uint32_t n)
{
  if (!g_gb->draw_ok) return false;
  ++g_gb->gpu_draws;
  g_gb->x = x; g_gb->y = y; g_gb->w = w; g_gb->h = h;
  g_gb->constants.assign(c, c + n);
  return true;
}
void* NEUI_ABI gb_create_bitmap(neui_render_ctx_t, uint32_t, uint32_t, const uint8_t*, float)
{
  ++g_gb->bitmaps;
  return reinterpret_cast<void*>(uintptr_t(0x9000 + g_gb->bitmaps));
}
void NEUI_ABI gb_destroy_bitmap(neui_render_ctx_t, void*) {}
void NEUI_ABI gb_draw_bitmap(neui_render_ctx_t, void*, float, float, float, float, float, float, float,
                             float, uint32_t) {}
void NEUI_ABI gb_device_transform(neui_render_ctx_t, float m[6]) { std::memcpy(m, g_gb->m, sizeof g_gb->m); }

struct NullLoader {
  static uint8_t* load(const char*, uint32_t*, uint32_t*) { return nullptr; }
  static uint8_t* load_memory(const uint8_t*, size_t, uint32_t*, uint32_t*) { return nullptr; }
  static void free_pixels(uint8_t*) {}
};
using Store = AssetStore<NullLoader>;
Store* g_store = nullptr;
int g_token = 0;
const neui_session_t k_sess = { 7 };

struct Host {
  static Store* store(neui_session_t s, uint32_t& sid)
  {
    if (s.session != 7) return nullptr;
    sid = 7;
    return g_store;
  }
  static Store* store_from_token(void* t, uint32_t& sid)
  {
    if (t != &g_token) return nullptr;
    sid = 7;
    return g_store;
  }
  static void invalidate_widget(neui_session_t, uint32_t) {}
};

struct Fixture {
  GpuBackend gb;
  Store store;
  neui_shader_api_t api = shader_api_table<Host>();
  Fixture()
  {
    g_gb = &gb;
    g_store = &store;
    auto& t = gb.table;
    t.create_shader_program = gb_create_program;
    t.destroy_shader_program = gb_destroy_program;
    t.draw_shader_program = gb_draw_program;
    t.create_bitmap = gb_create_bitmap;
    t.destroy_bitmap = gb_destroy_bitmap;
    t.draw_bitmap = gb_draw_bitmap;
    t.get_device_transform = gb_device_transform;
  }
  ~Fixture()
  {
    store.clear(&gb.table);
    g_gb = nullptr;
    g_store = nullptr;
  }
  neui_asset_t create(const char* src)
  {
    return api.create(k_sess, src, uint32_t(std::strlen(src)), "t.nsl", nullptr, 0);
  }
  bool paint(neui_asset_t sh, float x, float y, float w, float h, float res = 1.0f)
  {
    neui_painter p{};
    p.backend = &gb.table;
    p.ctx = reinterpret_cast<neui_render_ctx_t>(uintptr_t(0xC0));
    p.host_token = &g_token;
    p.resolve_shader = &ShaderApi<Host>::painter_resolve;
    neui_shader_draw_t d{};
    d.shader = sh;
    d.x = x; d.y = y; d.width = w; d.height = h;
    d.resolution = res;
    return api.draw(&p, &d);
  }
};

}  // namespace

TEST_CASE("shader gpu: on the device grid the backend's program draws, no image")
{
  Fixture fx;
  const neui_asset_t sh = fx.create(k_ring_glow);
  fx.gb.m[0] = fx.gb.m[3] = 1.5f;
  fx.gb.m[4] = 30.0f;
  fx.gb.m[5] = 7.5f;
  CHECK(fx.paint(sh, 2.0f, 1.0f, 40.0f, 20.0f));
  CHECK_EQ(fx.gb.creates, 1);
  CHECK(fx.gb.last_src == nsl::emit_hlsl(*fx.store.get_slot(sh.id & 0xffff)->shader->program));
  CHECK_EQ(fx.gb.gpu_draws, 1);
  CHECK_EQ(fx.gb.bitmaps, 0);
  CHECK_EQ(fx.store.shader_cache().size(), 0u);
  // Device origin (33, 9), 60 x 30 device px.
  CHECK_EQ(fx.gb.x, 33);
  CHECK_EQ(fx.gb.y, 9);
  CHECK_EQ(fx.gb.w, 60u);
  CHECK_EQ(fx.gb.h, 30u);
  CHECK_EQ(fx.gb.constants.size(), nsl::gpu_constant_count(*fx.store.get_slot(sh.id & 0xffff)->shader->program));
  CHECK_EQ(fx.gb.constants[4], 1.5f);
  // A fractional origin: floored position, remainder in the constants.
  CHECK(fx.paint(sh, 2.25f, 1.0f, 40.0f, 20.0f));
  CHECK_EQ(fx.gb.x, 33);
  CHECK_EQ(fx.gb.w, 61u);
  CHECK_APPROX(fx.gb.constants[0], 0.375);
  // One program per shader, kept.
  CHECK(fx.paint(sh, 0.0f, 0.0f, 10.0f, 10.0f));
  CHECK_EQ(fx.gb.creates, 1);
  fx.store.release_slot(sh.id & 0xffff, &fx.gb.table);
  CHECK_EQ(fx.gb.destroys, 1);
}

TEST_CASE("shader gpu: the CPU draws everything else")
{
  Fixture fx;
  const neui_asset_t sh = fx.create(k_flat);
  // Another resolution.
  CHECK(fx.paint(sh, 0, 0, 16, 16, 0.5f));
  CHECK_EQ(fx.gb.gpu_draws, 0);
  CHECK_EQ(fx.gb.bitmaps, 1);
  // Rotation.
  fx.gb.m[0] = 0.0f; fx.gb.m[1] = 1.0f; fx.gb.m[2] = -1.0f; fx.gb.m[3] = 0.0f;
  CHECK(fx.paint(sh, 0, 0, 16, 16));
  CHECK_EQ(fx.gb.gpu_draws, 0);
  CHECK_EQ(fx.gb.bitmaps, 2);
  fx.gb.m[0] = 1.0f; fx.gb.m[1] = 0.0f; fx.gb.m[2] = 0.0f; fx.gb.m[3] = 1.0f;
  // cpu_only: no program is even made.
  const neui_asset_t co = fx.create(k_cpu_only);
  CHECK(fx.paint(co, 0, 0, 16, 16));
  CHECK_EQ(fx.gb.gpu_draws, 0);
  // The session switch.
  REQUIRE(fx.api.set_gpu != nullptr);
  fx.api.set_gpu(k_sess, false);
  CHECK(fx.paint(sh, 0, 0, 16, 16));
  CHECK_EQ(fx.gb.gpu_draws, 0);
  CHECK_EQ(fx.gb.creates, 0);
  fx.api.set_gpu(k_sess, true);
  CHECK(fx.paint(sh, 0, 0, 16, 16));
  CHECK_EQ(fx.gb.gpu_draws, 1);
  CHECK_EQ(fx.gb.creates, 1);
}

TEST_CASE("shader gpu: failures fall back to the CPU")
{
  Fixture fx;
  const neui_asset_t sh = fx.create(k_flat);
  // The backend cannot make the program: CPU, and no second attempt.
  fx.gb.create_ok = false;
  CHECK(fx.paint(sh, 0, 0, 16, 16));
  CHECK(fx.paint(sh, 0, 0, 16, 16));
  CHECK_EQ(fx.gb.creates, 1);
  CHECK_EQ(fx.gb.gpu_draws, 0);
  CHECK_EQ(fx.store.shader_cache().renders(), 1u);
  // A draw the backend declines: the CPU image, in the same paint.
  const neui_asset_t sh2 = fx.create(k_ring_glow);
  fx.gb.create_ok = true;
  fx.gb.draw_ok = false;
  const int bitmaps = fx.gb.bitmaps;
  CHECK(fx.paint(sh2, 0, 0, 16, 16));
  CHECK_EQ(fx.gb.bitmaps, bitmaps + 1);
  // A backend without GPU programs never sees one.
  fx.gb.table.create_shader_program = nullptr;
  const neui_asset_t sh3 = fx.create(k_everything);
  CHECK(fx.paint(sh3, 0, 0, 16, 16));
  CHECK_EQ(fx.gb.creates, 2);
}

TEST_CASE("shader gpu: the host emits the language the backend names")
{
  Fixture fx;
  // A backend that names AGSL gets AGSL text.
  fx.gb.lang = NEUI_SHADER_LANG_AGSL;
  fx.gb.table.shader_program_language = gb_language;
  const neui_asset_t sh = fx.create(k_ring_glow);
  CHECK(fx.paint(sh, 0, 0, 16, 16));
  CHECK_EQ(fx.gb.creates, 1);
  CHECK_EQ(fx.gb.last_lang, NEUI_SHADER_LANG_AGSL);
  CHECK(fx.gb.last_src == nsl::emit_agsl(*fx.store.get_slot(sh.id & 0xffff)->shader->program));
  CHECK_EQ(fx.gb.gpu_draws, 1);
  // A program with no AGSL form (the integer hash) never reaches it: CPU.
  const neui_asset_t hashed = fx.create(k_everything);
  CHECK(fx.paint(hashed, 0, 0, 16, 16));
  CHECK_EQ(fx.gb.creates, 1);
  CHECK_EQ(fx.gb.gpu_draws, 1);
  // A language the host does not know: no program, CPU.
  fx.gb.lang = 99;
  const neui_asset_t other = fx.create(k_flat);
  CHECK(fx.paint(other, 0, 0, 16, 16));
  CHECK_EQ(fx.gb.creates, 1);
  CHECK_EQ(fx.gb.gpu_draws, 1);
}

TEST_CASE("shader gpu: a backend without the language slot gets HLSL")
{
  Fixture fx;  // gb.table.shader_program_language stays null
  const neui_asset_t sh = fx.create(k_ring_glow);
  CHECK(fx.paint(sh, 0, 0, 16, 16));
  CHECK_EQ(fx.gb.last_lang, NEUI_SHADER_LANG_HLSL_D2D);
  CHECK(fx.gb.last_src == nsl::emit_hlsl(*fx.store.get_slot(sh.id & 0xffff)->shader->program));
}
