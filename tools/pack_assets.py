#!/usr/bin/env python3
"""Pack the read-only assets partition image for inkstick.

The `assets` data partition (0x820000 / 16 MB in partitions.csv) holds the
pre-rendered RLE frames and the DASHBOARD glyph atlas. This script builds the
single INKA container image flashed there; the firmware mmaps the partition
and reads the slices directly (no filesystem, no copying to RAM).

INKA container format (little-endian):

  header (12 bytes):
    magic[4]      "INKA"
    version       u8 = 1
    entry_count   u8 (1..8)
    reserved      u16 = 0
    total_size    u32 (container bytes, excluding trailing flash padding)

  entry table (entry_count * 16 bytes), starting at offset 12:
    id            u8   1=lightday.rle, 2=ui.rle, 3=dashboard_glyphs.bin
    reserved[3]   zero
    offset        u32  from the start of the image, 4-byte aligned (64 here)
    size          u32
    crc32         u32  IEEE 802.3 (zlib.crc32) over the payload bytes

  payloads: non-overlapping, in entry-table order, each aligned to 64 bytes.

The layout constants are mirrored in modules/assets/include/assets_image.h.
"""

from __future__ import annotations

import argparse
import os
import struct
import sys
import zlib
from pathlib import Path

MAGIC = b"INKA"
VERSION = 1
HEADER_FORMAT = "<4sBBHI"
HEADER_SIZE = struct.calcsize(HEADER_FORMAT)  # 12
ENTRY_FORMAT = "<B3xIII"
ENTRY_SIZE = struct.calcsize(ENTRY_FORMAT)  # 16
MAX_ENTRIES = 8
PAYLOAD_ALIGN = 64

ENTRY_DECK = 1
ENTRY_UI = 2
ENTRY_GLYPHS = 3


def fail(message: str) -> "NoReturn":
    print(f"pack_assets.py: error: {message}", file=sys.stderr)
    raise SystemExit(1)


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) // alignment * alignment


def load_blob(path: Path, label: str, magic: bytes) -> bytes:
    try:
        data = path.read_bytes()
    except OSError as exc:
        fail(f"cannot read {label} ({path}): {exc}")
    if len(data) < len(magic) or data[:4] != magic:
        fail(f"{label} ({path}) is not a {magic.decode('ascii')!r} blob")
    if data[4] != 1:
        fail(f"{label} ({path}) has unsupported format version {data[4]}")
    return data


def build_image(entries: list[tuple[int, bytes]]) -> bytes:
    if not 1 <= len(entries) <= MAX_ENTRIES:
        fail(f"entry count {len(entries)} outside 1..{MAX_ENTRIES}")
    header_end = HEADER_SIZE + ENTRY_SIZE * len(entries)
    cursor = align_up(header_end, PAYLOAD_ALIGN)
    placed: list[tuple[int, int, bytes, int]] = []
    for entry_id, data in entries:
        if not data:
            fail(f"entry {entry_id} is empty")
        offset = align_up(cursor, PAYLOAD_ALIGN)
        placed.append((entry_id, offset, data, zlib.crc32(data) & 0xFFFFFFFF))
        cursor = offset + len(data)
    total_size = cursor

    image = bytearray(total_size)
    struct.pack_into(HEADER_FORMAT, image, 0, MAGIC, VERSION, len(entries), 0, total_size)
    for index, (entry_id, offset, data, crc) in enumerate(placed):
        struct.pack_into(
            ENTRY_FORMAT,
            image,
            HEADER_SIZE + ENTRY_SIZE * index,
            entry_id,
            offset,
            len(data),
            crc,
        )
        image[offset : offset + len(data)] = data
    return bytes(image)


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--output", type=Path, required=True, help="output INKA image")
    parser.add_argument(
        "--max-size",
        type=lambda value: int(value, 0),
        default=None,
        help="maximum allowed image size (partition size, e.g. 0x1000000)",
    )
    parser.add_argument("--deck", type=Path, required=True, help="lightday.rle (INKF)")
    parser.add_argument("--ui", type=Path, required=True, help="ui.rle (INKF)")
    parser.add_argument(
        "--glyphs", type=Path, required=True, help="dashboard_glyphs.bin (INKG)"
    )
    return parser.parse_args(argv)


def main(argv: list[str]) -> int:
    args = parse_args(argv)
    deck = load_blob(args.deck, "deck", b"INKF")
    ui = load_blob(args.ui, "ui", b"INKF")
    glyphs = load_blob(args.glyphs, "glyphs", b"INKG")

    entries = [
        (ENTRY_DECK, deck),
        (ENTRY_UI, ui),
        (ENTRY_GLYPHS, glyphs),
    ]
    image = build_image(entries)

    if args.max_size is not None:
        if args.max_size <= 0:
            fail(f"--max-size must be positive (got {args.max_size})")
        if len(image) > args.max_size:
            fail(
                f"assets image is {len(image)} bytes, exceeding partition size "
                f"{args.max_size} bytes"
            )

    args.output.parent.mkdir(parents=True, exist_ok=True)
    temp = args.output.with_name(args.output.name + ".tmp")
    try:
        temp.write_bytes(image)
        os.replace(temp, args.output)
    except OSError as exc:
        try:
            temp.unlink()
        except OSError:
            pass
        fail(f"cannot write {args.output}: {exc}")

    print(
        f"assets image: {args.output} {len(image)} bytes "
        f"(deck {len(deck)} B, ui {len(ui)} B, glyphs {len(glyphs)} B)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
