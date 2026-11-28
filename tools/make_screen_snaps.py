"""Wheelkit (modified version, not upstream's): the snapshots tools/make_text_screens.py needs that a run does not give
easily, made from two that it does (both in the snapshot folder; the ROM's data folder beside this checkout).

- snap_9000..9007: the transmission screen of each car. The cars' specifications are pictures whose patterns are all in
  VRAM on that screen; the game writes the chosen car's map from the ROM (data/banked_crom.bin, records "CARSPEC_<CAR>":
  16 bytes of name, width and height as big-endian u16, then the name table entries relative to pattern 0xC00) on
  layer A at cell (35, 12). Made from snap_6301 (the Escort's screen); the Escort's (9002) and the Stratos's (9005,
  against snap_4280) are the same cells as the game's own.
- snap_9101..9109: the attract mode with CREDIT 1 to 9, from snap_1020 (CREDIT 0): the digit's 2x2 cells at (13, 44)
  pointed at its patterns, 0x3C38 + 4n (top left, top right, bottom left, bottom right).

Usage: python tools/make_screen_snaps.py <snapshot folder>"""
import os
import struct
import sys

VRAM = 0x190000
folder = sys.argv[1]


def put(snap, cells):
    """A copy of a snapshot with layer A's name table entries at the given screen cells: {(cx, cy): entry}"""
    s = bytearray(snap)
    base = len(s) - VRAM
    sc = struct.unpack_from("<I", s, base + 0x180000 + 0x60)[0]
    xs, ys = sc & 0x3FF, (sc >> 16) & 0x1FF
    for (cx, cy), e in cells.items():
        px, py = (cx * 8 + xs) & 511, (cy * 8 + ys) & 511
        o = base + 0xF8000 + ((py // 8) * 32 + px // 16) * 4
        word = struct.unpack_from("<I", s, o)[0]
        word = (word & 0xFFFF0000) | e if (px & 8) else (word & 0xFFFF) | (e << 16)
        struct.pack_into("<I", s, o, word)
    return s


def save(n, s):
    path = os.path.join(folder, f"snap_{n}.bin")
    open(path, "wb").write(s)
    print(path)


rom = open(os.path.join("data", "banked_crom.bin"), "rb").read()
screen = open(os.path.join(folder, "snap_6301.bin"), "rb").read()
at, k = rom.find(b"CARSPEC_"), 0
while at >= 0:
    w, h = struct.unpack_from(">HH", rom, at + 16)
    ents = struct.unpack_from(f">{w * h}H", rom, at + 20)
    save(9000 + k, put(screen, {(35 + i % w, 12 + i // w): 0xC00 + e for i, e in enumerate(ents)}))
    at, k = rom.find(b"CARSPEC_", at + 1), k + 1
attract = open(os.path.join(folder, "snap_1020.bin"), "rb").read()
for n in range(1, 10):
    save(9100 + n, put(attract, {c: 0x3C38 + 4 * n + i for i, c in enumerate([(13, 44), (14, 44), (13, 45), (14, 45)])}))
