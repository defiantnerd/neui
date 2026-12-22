#!/usr/bin/env python3
"""Writes a minimal TrueType font for the Android input harness (plans/android-host.md,
Stage 3): family "Neui Test Font", one glyph - a filled square - for every printable
ASCII character, so text drawn in it is unmistakable (a row of blocks) and its width is
known (every advance is 1000 of 1000 units per em). Packed as an APK asset by
tests/CMakeLists.txt, it proves that a font named by a relative path loads from the
APK's assets (create_font_from_file("fonts/NeuiTestFont.ttf")). Written by hand
rather than taken from a system so the repository carries no third-party font.

    python3 tests/android/make_test_font.py <out.ttf>
"""

import struct
import sys

UPEM = 1000
FAMILY = "Neui Test Font"


def table_checksum(data):
    data = data + b"\0" * ((4 - len(data) % 4) % 4)
    return sum(struct.unpack(">%dI" % (len(data) // 4), data)) & 0xFFFFFFFF


def glyph_square():
    # One contour, four on-curve points: (100,0) (900,0) (900,700) (100,700).
    xs = [100, 900, 900, 100]
    ys = [0, 0, 700, 700]
    out = struct.pack(">hhhhh", 1, 100, 0, 900, 700)   # contours, bbox
    out += struct.pack(">H", 3)                       # endPtsOfContours
    out += struct.pack(">H", 0)                       # no instructions
    out += bytes([0x01] * 4)                          # flags: on curve, 16-bit deltas
    px = 0
    for x in xs:
        out += struct.pack(">h", x - px)
        px = x
    py = 0
    for y in ys:
        out += struct.pack(">h", y - py)
        py = y
    if len(out) % 2:
        out += b"\0"
    return out


def build():
    glyf = glyph_square()   # glyph 0 (.notdef) is empty; glyph 1 the square
    loca = struct.pack(">HHH", 0, 0, len(glyf) // 2)   # short offsets (/2)

    head = struct.pack(">IIIIHHqqhhhhHHhhh",
                       0x00010000, 0x00010000, 0, 0x5F0F3CF5,
                       0x000B, UPEM, 0, 0, 100, 0, 900, 700, 0, 8, 2, 0, 0)
    hhea = struct.pack(">IhhhHhhhhhhhhhhhH",
                       0x00010000, 800, -200, 0, 1000, 100, 100, 900, 1, 0, 0,
                       0, 0, 0, 0, 0, 2)
    maxp = struct.pack(">IHHHHHHHHHHHHHH", 0x00010000, 2, 4, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0)
    hmtx = struct.pack(">HhHh", 1000, 0, 1000, 100)

    # cmap: format 4, U+0020..U+007E -> glyph 1 (through glyphIdArray), then
    # the 0xFFFF end.
    first, last = 0x20, 0x7E
    segs = 2
    # format, length (patched below), language, segCountX2, searchRange,
    # entrySelector, rangeShift - for two segments.
    sub = struct.pack(">HHHHHHH", 4, 0, 0, segs * 2, 4, 1, 0)
    sub += struct.pack(">HH", last, 0xFFFF)                 # endCode
    sub += struct.pack(">H", 0)                             # reservedPad
    sub += struct.pack(">HH", first, 0xFFFF)                # startCode
    sub += struct.pack(">hh", 0, 1)                         # idDelta (0xFFFF -> glyph 0)
    # idRangeOffset: segment 0 reads glyphIdArray, which starts right after
    # this array (2 entries = 4 bytes on from idRangeOffset[0]); every entry 1.
    sub += struct.pack(">HH", 4, 0)
    sub += struct.pack(">%dH" % (last - first + 1), *([1] * (last - first + 1)))
    sub = sub[:2] + struct.pack(">H", len(sub)) + sub[4:]
    cmap = struct.pack(">HHHHI", 0, 1, 3, 1, 12) + sub

    def name_record(name_id, text):
        return name_id, text.encode("utf-16-be")
    names = [name_record(1, FAMILY), name_record(2, "Regular"), name_record(4, FAMILY),
             name_record(6, "NeuiTestFont-Regular")]
    storage = b""
    recs = b""
    for nid, s in names:
        recs += struct.pack(">HHHHHH", 3, 1, 0x0409, nid, len(s), len(storage))
        storage += s
    name = struct.pack(">HHH", 0, len(names), 6 + 12 * len(names)) + recs + storage

    os2 = struct.pack(">HhHHHhhhhhhhhhhh", 3, 1000, 400, 5, 0, 650, 700, 0, 140, 650, 700,
                      0, 480, 50, 250, 0)
    os2 += bytes(10)                                    # panose
    os2 += struct.pack(">IIII", 1, 0, 0, 0)             # unicode ranges (Basic Latin)
    os2 += b"NEUI"                                      # vendor
    os2 += struct.pack(">HHH", 0x40, first, last)       # fsSelection REGULAR, first / last char
    os2 += struct.pack(">hhhHH", 800, -200, 0, 800, 200)
    os2 += struct.pack(">II", 1, 0)                     # code page ranges (Latin 1)
    os2 += struct.pack(">hhHHH", 500, 700, 0, 0x20, 0)

    post = struct.pack(">IIhhIIIII", 0x00030000, 0, -100, 50, 0, 0, 0, 0, 0)

    tables = {b"OS/2": os2, b"cmap": cmap, b"glyf": glyf, b"head": head, b"hhea": hhea,
              b"hmtx": hmtx, b"loca": loca, b"maxp": maxp, b"name": name, b"post": post}
    tags = sorted(tables)
    n = len(tags)
    entry = 1
    while entry * 2 <= n:
        entry *= 2
    search = entry * 16
    shift = n * 16 - search
    sel = entry.bit_length() - 1
    header = struct.pack(">IHHHH", 0x00010000, n, search, sel, shift)
    offset = 12 + 16 * n
    directory = b""
    body = b""
    for tag in tags:
        data = tables[tag]
        directory += struct.pack(">4sIII", tag, table_checksum(data), offset + len(body), len(data))
        body += data + b"\0" * ((4 - len(data) % 4) % 4)
    font = header + directory + body
    # head.checkSumAdjustment: 0xB1B0AFBA minus the checksum of the whole file.
    adj = (0xB1B0AFBA - table_checksum(font)) & 0xFFFFFFFF
    head_off = offset + sum(len(tables[t]) + (4 - len(tables[t]) % 4) % 4
                            for t in tags[:tags.index(b"head")])
    font = font[:head_off + 8] + struct.pack(">I", adj) + font[head_off + 12:]
    return font


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: make_test_font.py <out.ttf>")
    with open(sys.argv[1], "wb") as f:
        f.write(build())
