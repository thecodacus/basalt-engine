#!/usr/bin/env python3
"""Generates the default game icon of 12-Export.md §12.3.4.

A project with no `Icon` of its own is exported with this one (§10.2.2, warning
W004), and the exporter resamples it to every size the platform layouts need. It
is engine content rather than an imported asset: the exporter reads the PNG
bytes directly, never through the asset pipeline.

    python3 Tools/generate_default_icon.py

writes Basalt/Resources/Branding/DefaultIcon.png at 1024 x 1024, RGBA.

The mark is three hexagonal basalt columns against a dark plate: the engine is
named after the rock, and a column is the shape a hexagonal prism reads as from
the front. It is drawn with signed distances and anti-aliased, so the same code
produces every size from 16 to 1024 without changing the design.
"""

import math
import os
import struct
import zlib

SIZE = 1024
OUT_PATH = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "Basalt", "Resources", "Branding", "DefaultIcon.png"
)

PLATE_TOP = (38, 42, 49)
PLATE_BOTTOM = (18, 21, 25)
COLUMN_TOP = (242, 183, 89)
COLUMN_BOTTOM = (198, 128, 42)
RIM = (255, 214, 148)


def clamp(value, low=0.0, high=1.0):
    return low if value < low else (high if value > high else value)


def smoothstep(edge0, edge1, value):
    """1 at `edge0`, 0 at `edge1`, linear in between; `edge1` may be below `edge0`.

    Read as "how far inside `edge0` this value is", which is what every call here
    wants: a signed distance against a feather in pixels.
    """
    if edge0 == edge1:
        return 1.0 if value <= edge0 else 0.0
    return clamp((edge1 - value) / (edge1 - edge0))


def mix(first, second, t):
    return tuple(int(round(first[index] + (second[index] - first[index]) * t)) for index in range(3))


def rounded_box_sd(x, y, half_x, half_y, radius):
    """Distance to the edge of a rounded box centred on the origin, negative inside."""
    dx = abs(x) - (half_x - radius)
    dy = abs(y) - (half_y - radius)
    outside_x = max(dx, 0.0)
    outside_y = max(dy, 0.0)
    return math.hypot(outside_x, outside_y) + min(max(dx, dy), 0.0) - radius


def column_sd(x, y, centre_x, half_width, top_y, bottom_y):
    """Distance to a column: the silhouette of a hexagonal prism from the front.

    Straight sides and a flat top, rounded by a pixel and a half so the corners
    survive resampling down to 16 px. The hexagon shows as the lighter facet on
    the top few percent, not as a change of silhouette: at icon sizes a sloped
    shoulder reads as a drawing error rather than as a prism.
    """
    centre_y = 0.5 * (top_y + bottom_y)
    return rounded_box_sd(x - centre_x, y - centre_y, half_width, 0.5 * (bottom_y - top_y), 1.5)


def render(size):
    """One pixel per (r, g, b, a), row by row from the top."""
    scale = size / float(SIZE)
    pixels = bytearray()

    plate_half = 0.44 * SIZE
    plate_radius = 0.22 * SIZE
    # Three columns, tall in the middle: the mark reads as a skyline at 16 px.
    # Wide enough to survive resampling to 16 px, narrow enough that the plate
    # still shows between them there.
    columns = ((0.30, 0.070, 0.42, 0.80), (0.50, 0.088, 0.26, 0.80), (0.70, 0.070, 0.50, 0.80))
    edge = 1.5 * scale

    for row in range(size):
        y = (row + 0.5) / scale - 0.5 * SIZE
        for col in range(size):
            x = (col + 0.5) / scale - 0.5 * SIZE

            plate = rounded_box_sd(x, y, plate_half, plate_half, plate_radius)
            alpha = smoothstep(edge, -edge, -plate)
            if alpha <= 0.0:
                pixels.extend((0, 0, 0, 0))
                continue

            # The plate: a vertical gradient with a slightly lighter top rim.
            vertical = clamp((y + plate_half) / (2.0 * plate_half))
            colour = mix(PLATE_TOP, PLATE_BOTTOM, vertical)
            # A rim band a few pixels inside the edge, which keeps the silhouette
            # readable at 16 px.
            rim = smoothstep(-edge, edge, plate + 2.0 * scale) - smoothstep(-edge, edge, plate + 9.0 * scale)
            colour = mix(colour, (72, 78, 88), clamp(rim) * 0.7)

            # A soft glow behind the columns, so they sit on the plate.
            glow = 0.0
            for centre_x_fraction, half_width, top_fraction, bottom_fraction in columns:
                centre_x = (centre_x_fraction - 0.5) * SIZE
                # y grows downwards here, so a fraction from the top is `(f - 0.5)`.
                top_y = (top_fraction - 0.5) * SIZE
                bottom_y = (bottom_fraction - 0.5) * SIZE
                distance = column_sd(x, y, centre_x, half_width * SIZE, top_y, bottom_y)
                body = smoothstep(edge, -edge, -distance)
                if body > 0.0:
                    height = clamp((y - top_y) / max(bottom_y - top_y, 1.0))
                    column_colour = mix(COLUMN_TOP, COLUMN_BOTTOM, height)
                    # The top facet: the hexagon's upper face, catching the light.
                    if y < top_y + 0.045 * SIZE:
                        column_colour = mix(column_colour, RIM, 0.55)
                    # The left half of the prism faces the light.
                    facet = clamp(1.0 - (x - centre_x + half_width * SIZE) / (2.0 * half_width * SIZE))
                    colour = mix(colour, mix(column_colour, RIM, facet * 0.18), body)
                # Full on the column, gone 14 px out: a halo, not a wash.
                glow = max(glow, smoothstep(0.0, 14.0 * scale, max(distance, 0.0)))
            if glow > 0.0:
                colour = mix(colour, (255, 176, 84), glow * 0.16)

            pixels.extend((colour[0], colour[1], colour[2], int(round(alpha * 255))))
    return bytes(pixels)


def chunk(kind, payload):
    return (struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF))


def write_png(path, size, rgba):
    header = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    raw = bytearray()
    stride = size * 4
    for row in range(size):
        raw.append(0)  # filter type none
        raw.extend(rgba[row * stride : (row + 1) * stride])
    data = zlib.compress(bytes(raw), 9)
    with open(path, "wb") as handle:
        handle.write(b"\x89PNG\r\n\x1a\n")
        handle.write(chunk(b"IHDR", header))
        handle.write(chunk(b"IDAT", data))
        handle.write(chunk(b"IEND", b""))


def main():
    os.makedirs(os.path.dirname(OUT_PATH), exist_ok=True)
    write_png(OUT_PATH, SIZE, render(SIZE))
    print("wrote", OUT_PATH)


if __name__ == "__main__":
    main()