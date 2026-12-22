#pragma once

#include <cstdint>
#include <cstring>
#include <string>

// The family name and weight of a TrueType / OpenType font, read straight
// from its bytes. For backends whose font API wants the family name up front
// instead of telling us what it registered: Canvas 2D (a FontFace is created
// under a name) and Android (a Typeface built from bytes has no queryable
// family). Header-only, no dependencies, so any backend can include it.

namespace neui_detail
{
  inline uint32_t sfnt_be16(const uint8_t* p) { return (uint32_t(p[0]) << 8) | p[1]; }
  inline uint32_t sfnt_be32(const uint8_t* p)
  {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
  }

  inline void sfnt_append_utf8(std::string& out, uint32_t cp)
  {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
      out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    } else {
      out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 0x3F));
      out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F));
    }
  }

  // Family name + usWeightClass of the first face in a TTF / OTF / TTC: the
  // typographic family (nameID 16) over the family (nameID 1), a Windows
  // Unicode record over a Mac one. Returns false when the bytes are not a font
  // or carry no usable name.
  inline bool sfnt_family(const uint8_t* d, uint32_t len, std::string& family, int& weight)
  {
    family.clear();
    weight = 400;
    if (!d || len < 12) return false;
    uint32_t base = 0;
    if (std::memcmp(d, "ttcf", 4) == 0) {
      if (len < 16) return false;
      base = sfnt_be32(d + 12);   // the first face of the collection
      if (base + 12 > len) return false;
    }
    const uint32_t num = sfnt_be16(d + base + 4);
    uint32_t name_off = 0, name_len = 0, os2_off = 0, os2_len = 0;
    for (uint32_t i = 0; i < num; ++i) {
      const uint32_t rec = base + 12 + i * 16;
      if (rec + 16 > len) return false;
      const uint32_t off = sfnt_be32(d + rec + 8), tlen = sfnt_be32(d + rec + 12);
      if (std::memcmp(d + rec, "name", 4) == 0) { name_off = off; name_len = tlen; }
      if (std::memcmp(d + rec, "OS/2", 4) == 0) { os2_off = off; os2_len = tlen; }
    }
    if (os2_off && os2_len >= 6 && os2_off + 6 <= len) {
      const int w = static_cast<int>(sfnt_be16(d + os2_off + 4));
      if (w >= 1 && w <= 1000) weight = w;
    }
    if (!name_off || name_off + 6 > len || name_off + name_len > len) return false;
    const uint8_t* nt = d + name_off;
    const uint32_t count = sfnt_be16(nt + 2), strings = sfnt_be16(nt + 4);
    // Best record: nameID 16 over 1, Windows Unicode (platform 3) over Mac.
    int best_score = -1;
    uint32_t best_rec = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t r = 6 + i * 12;
      if (r + 12 > name_len) break;
      const uint32_t platform = sfnt_be16(nt + r), name_id = sfnt_be16(nt + r + 6);
      if (name_id != 1 && name_id != 16) continue;
      if (platform != 3 && platform != 1 && platform != 0) continue;
      const int score = (name_id == 16 ? 4 : 0) + (platform == 3 ? 2 : platform == 0 ? 1 : 0);
      if (score > best_score) { best_score = score; best_rec = r; }
    }
    if (best_score < 0) return false;
    const uint32_t platform = sfnt_be16(nt + best_rec);
    const uint32_t slen = sfnt_be16(nt + best_rec + 8), soff = sfnt_be16(nt + best_rec + 10);
    if (strings + soff + slen > name_len) return false;
    const uint8_t* s = nt + strings + soff;
    if (platform == 1) {   // Mac Roman: keep ASCII
      for (uint32_t i = 0; i < slen; ++i) if (s[i] < 0x80) family += static_cast<char>(s[i]);
    } else {               // UTF-16BE
      for (uint32_t i = 0; i + 1 < slen; i += 2) {
        uint32_t cp = sfnt_be16(s + i);
        if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < slen) {
          const uint32_t lo = sfnt_be16(s + i + 2);
          if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 2; }
        }
        sfnt_append_utf8(family, cp);
      }
    }
    return !family.empty();
  }
} // namespace neui_detail
