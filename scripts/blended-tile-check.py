#!/usr/bin/env python3
"""The page of scripts/blended-tile-check.sh, and the check of the frame Ravel showed of it (RAV-317).

  blended-tile-check.py url          print the page as a data: URL
  blended-tile-check.py check PNG    exit 0: every card is drawn, 1: some are missing, 2: not the page
"""
import struct
import sys
import urllib.parse
import zlib

CARD = (0, 160, 80)
BACKGROUND = (244, 241, 243)
COLUMNS, ROWS = 4, 4

# Each card holds a box that blends with what is below it, and an outlined circle, which the GPU draws multisampled.
PAGE = """<!doctype html><meta charset="utf-8"><title>Blended tiles</title><style>
* { box-sizing: border-box } body { margin: 0; background: rgb%s }
div { position: absolute; width: 200px; height: 120px; padding: 10px; background: rgb%s }
p { margin: 0; width: 60px; height: 30px; background: #888; mix-blend-mode: overlay }</style>%s"""


def left_and_top(column, row):
    return 20 + column * 220, 20 + row * 135


def url():
    card = (
        '<div style="left:%dpx;top:%dpx"><p></p><svg width="60" height="60">'
        '<circle cx="30" cy="30" r="20" fill="none" stroke="red" stroke-width="4"/></svg></div>'
    )
    cards = "".join(card % left_and_top(x, y) for y in range(ROWS) for x in range(COLUMNS))
    return "data:text/html;charset=utf-8," + urllib.parse.quote(PAGE % (BACKGROUND, CARD, cards))


def decode_png(data):
    """The width, height, and a function giving the RGB of a pixel, of a PNG with 8 bits per channel."""
    at, compressed = 8, b""
    width = height = channels = 0
    while at < len(data):
        size, kind = struct.unpack(">I4s", data[at : at + 8])
        body = data[at + 8 : at + 8 + size]
        if kind == b"IHDR":
            width, height, depth, color = struct.unpack(">IIBB", body[:10])
            if depth != 8 or color not in (2, 6) or body[12] != 0:
                raise ValueError(f"unexpected PNG: depth {depth}, color type {color}")
            channels = 3 if color == 2 else 4
        elif kind == b"IDAT":
            compressed += body
        at += size + 12
    raw, stride = zlib.decompress(compressed), width * channels
    rows, above = [], bytearray(stride)
    for y in range(height):
        start = y * (stride + 1)
        kind, row = raw[start], bytearray(raw[start + 1 : start + 1 + stride])
        for i in range(stride if kind else 0):
            left = row[i - channels] if i >= channels else 0
            corner = above[i - channels] if i >= channels else 0
            up = above[i]
            if kind == 1:
                guess = left
            elif kind == 2:
                guess = up
            elif kind == 3:
                guess = (left + up) // 2
            else:
                p = left + up - corner
                guess = min((left, up, corner), key=lambda value: abs(p - value))
            row[i] = (row[i] + guess) & 255
        rows.append(row)
        above = row
    return width, height, lambda x, y: tuple(rows[y][x * channels : x * channels + 3])


def check(path):
    with open(path, "rb") as file:
        width, height, pixel = decode_png(file.read())
    # The picture is of the whole window. Below the cards and between two of them the page shows only its background,
    # so that finds where the page starts.
    page_left = next((x for x in range(width) if pixel(x, height - 100) == BACKGROUND), width)
    column = page_left + left_and_top(1, 0)[0] - 10
    page_top = next((y for y in range(height) if column < width and pixel(column, y) == BACKGROUND), height)
    # A point near the bottom right corner of each card, away from the circle and the blended box.
    corners = [left_and_top(x, y) for y in range(ROWS) for x in range(COLUMNS)]
    points = [(page_left + left + 180, page_top + top + 105) for left, top in corners]
    if any(x >= width or y >= height - 100 for x, y in points):
        print(f"blended-tile-check: the {width}x{height} picture doesn't show the page; can't tell", file=sys.stderr)
        return 2
    missing = [point for point in points if pixel(*point) != CARD]
    print(f"blended-tile-check: {'FAIL' if missing else 'PASS'} ({len(points) - len(missing)} of {len(points)} cards drawn)")
    return 1 if missing else 0


if len(sys.argv) == 2 and sys.argv[1] == "url":
    print(url())
elif len(sys.argv) == 3 and sys.argv[1] == "check":
    sys.exit(check(sys.argv[2]))
else:
    sys.exit(__doc__)
