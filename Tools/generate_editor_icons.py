#!/usr/bin/env python3
"""Generates the viewport icon textures of 06-Renderer.md §6.12.4.

The icons are white shapes on a transparent background so the pass can tint
them with the colour of the light they stand for, and they are 32 x 32 because
that is the size the pass draws them at: one logical pixel per texel.

    python3 Tools/generate_editor_icons.py

writes Editor/Resources/Icons/*.png. They are engine content, not imported
assets: the icon pass reads the bytes with stb_image and uploads them itself,
because an icon that has to be imported before the viewport can show it is an
icon that is missing the first time the editor opens a scene.
"""

import math
import os
import struct
import zlib

SIZE = 32
OUT_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "Editor", "Resources", "Icons")

WHITE = (255, 255, 255)


class Canvas:
    def __init__(self, size=SIZE):
        self.size = size
        self.pixels = [[(0, 0, 0, 0) for _ in range(size)] for _ in range(size)]

    def blend(self, x, y, colour, alpha):
        """alpha in 0..1 over what is already there, so shapes can overlap."""
        if not (0 <= x < self.size and 0 <= y < self.size) or alpha <= 0.0:
            return
        alpha = min(1.0, alpha)
        r, g, b, a = self.pixels[y][x]
        out_a = alpha + (a / 255.0) * (1.0 - alpha)
        if out_a <= 0.0:
            return
        # Premultiplied-free straight alpha over: the new colour wins by its share.
        out = [
            int(round((colour[0] * alpha + r * (a / 255.0) * (1.0 - alpha)) / out_a)),
            int(round((colour[1] * alpha + g * (a / 255.0) * (1.0 - alpha)) / out_a)),
            int(round((colour[2] * alpha + b * (a / 255.0) * (1.0 - alpha)) / out_a)),
        ]
        self.pixels[y][x] = (min(255, out[0]), min(255, out[1]), min(255, out[2]), int(round(out_a * 255)))

    def disc(self, cx, cy, radius, alpha=1.0, colour=WHITE):
        for y in range(self.size):
            for x in range(self.size):
                if math.hypot(x + 0.5 - cx, y + 0.5 - cy) <= radius:
                    self.blend(x, y, colour, alpha)

    def ring(self, cx, cy, radius, width, alpha=1.0, colour=WHITE):
        for y in range(self.size):
            for x in range(self.size):
                distance = math.hypot(x + 0.5 - cx, y + 0.5 - cy)
                if abs(distance - radius) <= width * 0.5:
                    self.blend(x, y, colour, alpha)

    def segment(self, ax, ay, bx, by, width, alpha=1.0, colour=WHITE):
        dx, dy = bx - ax, by - ay
        length = math.hypot(dx, dy)
        if length == 0.0:
            return
        steps = int(length * 4) + 1
        for index in range(steps + 1):
            t = index / steps
            self.disc(ax + dx * t, ay + dy * t, width * 0.5, alpha, colour)

    def polygon(self, points, alpha=1.0, colour=WHITE):
        """Scanline fill of a convex polygon given in pixel coordinates."""
        ys = [p[1] for p in points]
        for y in range(max(0, int(math.floor(min(ys)))), min(self.size, int(math.ceil(max(ys))) + 1)):
            crossings = []
            for index in range(len(points)):
                ax, ay = points[index]
                bx, by = points[(index + 1) % len(points)]
                if (ay <= y + 0.5 < by) or (by <= y + 0.5 < ay):
                    t = (y + 0.5 - ay) / (by - ay)
                    crossings.append(ax + (bx - ax) * t)
            crossings.sort()
            for index in range(0, len(crossings) - 1, 2):
                for x in range(max(0, int(math.floor(crossings[index]))), min(self.size, int(math.ceil(crossings[index + 1])))):
                    self.blend(x, y, colour, alpha)

    def write_png(self, path):
        raw = b"".join(
            b"\x00" + b"".join(struct.pack("=4B", *pixel) for pixel in row) for row in self.pixels
        )

        def chunk(kind, payload):
            return (
                struct.pack(">I", len(payload))
                + kind
                + payload
                + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)
            )

        header = struct.pack(">IIBBBBB", self.size, self.size, 8, 6, 0, 0, 0)
        data = (
            b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(raw, 9))
            + chunk(b"IEND", b"")
        )
        with open(path, "wb") as handle:
            handle.write(data)


def directional_light():
    """A sun: a disc with eight rays, for a directional light."""
    canvas = Canvas()
    canvas.disc(16, 16, 6.5)
    for index in range(8):
        angle = index * math.pi / 4.0
        canvas.segment(
            16 + math.cos(angle) * 9.0,
            16 + math.sin(angle) * 9.0,
            16 + math.cos(angle) * 14.5,
            16 + math.sin(angle) * 14.5,
            2.2,
        )
    return canvas


def point_light():
    """A bulb with a glow ring around it."""
    canvas = Canvas()
    canvas.disc(16, 16, 5.5)
    canvas.ring(16, 16, 11.0, 2.0, alpha=0.75)
    return canvas


def spot_light():
    """A cone of light opening downwards from a point at the top."""
    canvas = Canvas()
    canvas.polygon([(16, 5), (27, 27), (5, 27)])
    canvas.disc(16, 6, 3.5)
    return canvas


def camera():
    """A side view of a camera: a body, a lens and a viewfinder hump."""
    canvas = Canvas()
    for y in range(11, 24):
        for x in range(5, 21):
            canvas.blend(x, y, WHITE, 1.0)
    canvas.polygon([(21, 13), (28, 8), (28, 25), (21, 20)])
    canvas.polygon([(8, 11), (14, 11), (14, 7), (10, 7)])
    return canvas


def audio_source():
    """A loudspeaker with two arcs of sound leaving it."""
    canvas = Canvas()
    canvas.polygon([(5, 12), (10, 12), (17, 5), (17, 27), (10, 20), (5, 20)])
    canvas.ring(18, 16, 6.0, 2.0, alpha=0.9)
    canvas.ring(18, 16, 11.0, 2.0, alpha=0.6)
    return canvas


ICONS = {
    "DirectionalLight": directional_light,
    "PointLight": point_light,
    "SpotLight": spot_light,
    "Camera": camera,
    "AudioSource": audio_source,
}


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    for name, build in ICONS.items():
        path = os.path.join(OUT_DIR, name + ".png")
        build().write_png(path)
        print("wrote", path)


if __name__ == "__main__":
    main()