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

    def ellipse_ring(self, cx, cy, radius_x, radius_y, width, alpha=1.0, colour=WHITE):
        """The outline of an ellipse, drawn as a stroke."""
        steps = int((radius_x + radius_y) * 6.0) + 8
        for index in range(steps):
            angle = 2.0 * math.pi * index / steps
            self.disc(
                cx + math.cos(angle) * radius_x,
                cy + math.sin(angle) * radius_y,
                width * 0.5,
                alpha,
                colour,
            )

    def erase_rect(self, x0, y0, x1, y1):
        """Punches a hole: the icon is a stencil, so a cut-out shows the panel behind."""
        for y in range(max(0, int(y0)), min(self.size, int(math.ceil(y1)))):
            for x in range(max(0, int(x0)), min(self.size, int(math.ceil(x1)))):
                self.pixels[y][x] = (0, 0, 0, 0)

    def erase_disc(self, cx, cy, radius):
        for y in range(self.size):
            for x in range(self.size):
                if math.hypot(x + 0.5 - cx, y + 0.5 - cy) <= radius:
                    self.pixels[y][x] = (0, 0, 0, 0)

    def ellipse(self, cx, cy, radius_x, radius_y, alpha=1.0, colour=WHITE):
        for y in range(self.size):
            for x in range(self.size):
                dx = (x + 0.5 - cx) / max(radius_x, 1e-6)
                dy = (y + 0.5 - cy) / max(radius_y, 1e-6)
                if dx * dx + dy * dy <= 1.0:
                    self.blend(x, y, colour, alpha)

    def rect(self, x0, y0, x1, y1, alpha=1.0, colour=WHITE):
        """A filled rectangle in pixel coordinates."""
        for y in range(max(0, int(y0)), min(self.size, int(math.ceil(y1)))):
            for x in range(max(0, int(x0)), min(self.size, int(math.ceil(x1)))):
                self.blend(x, y, colour, alpha)

    def outline(self, x0, y0, x1, y1, width=2.0, alpha=1.0, colour=WHITE):
        """A rectangle drawn as a stroke of `width`, centred on the edge."""
        half = width * 0.5
        self.rect(x0 - half, y0 - half, x1 + half, y0 + half, alpha, colour)
        self.rect(x0 - half, y1 - half, x1 + half, y1 + half, alpha, colour)
        self.rect(x0 - half, y0 - half, x0 + half, y1 + half, alpha, colour)
        self.rect(x1 - half, y0 - half, x1 + half, y1 + half, alpha, colour)

    def round_rect(self, x0, y0, x1, y1, radius, alpha=1.0, colour=WHITE):
        """A filled rounded rectangle."""
        self.rect(x0 + radius, y0, x1 - radius, y1, alpha, colour)
        self.rect(x0, y0 + radius, x1, y1 - radius, alpha, colour)
        for cx, cy in (
            (x0 + radius, y0 + radius),
            (x1 - radius, y0 + radius),
            (x0 + radius, y1 - radius),
            (x1 - radius, y1 - radius),
        ):
            self.disc(cx, cy, radius, alpha, colour)

    def arc(self, cx, cy, radius, width, from_angle, to_angle, alpha=1.0, colour=WHITE):
        """A stroke of a circle between two angles, in radians, y down."""
        steps = int(abs(to_angle - from_angle) * radius * 3.0) + 2
        for index in range(steps + 1):
            angle = from_angle + (to_angle - from_angle) * (index / steps)
            self.disc(cx + math.cos(angle) * radius, cy + math.sin(angle) * radius, width * 0.5, alpha, colour)

    def arrow(self, ax, ay, bx, by, width=2.0, head=5.0, alpha=1.0, colour=WHITE):
        """A line with a solid triangular head at (bx, by)."""
        self.segment(ax, ay, bx, by, width, alpha, colour)
        dx, dy = bx - ax, by - ay
        length = math.hypot(dx, dy)
        if length == 0.0:
            return
        ux, uy = dx / length, dy / length
        self.polygon(
            [
                (bx, by),
                (bx - ux * head - uy * head * 0.55, by - uy * head + ux * head * 0.55),
                (bx - ux * head + uy * head * 0.55, by - uy * head - ux * head * 0.55),
            ],
            alpha,
            colour,
        )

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



# --------------------------------------------------------------------------------------
# The UI glyphs. They serve three consumers -- the hierarchy's rows, the content browser's
# items and the chrome's buttons -- and they share the viewport icons' 32 x 32 canvas and
# their solid white on transparent, because one atlas of one style is what makes a panel
# look like part of an editor rather than a list of words.
# --------------------------------------------------------------------------------------


def sky_light():
    """A sun behind a horizon line: an environment, not a lamp.

    The whole composition sits low in the cell, on purpose: every stroke belongs above the
    horizon, and a glyph whose ink is in the top two thirds of its cell draws high beside a
    row of text whatever the row's own centring is.
    """
    canvas = Canvas()
    canvas.arc(16, 23, 8.0, 2.4, math.pi, 2.0 * math.pi)
    canvas.rect(4, 23, 28, 25)
    for angle in (-math.pi * 0.75, -math.pi * 0.5, -math.pi * 0.25):
        canvas.segment(
            16 + math.cos(angle) * 11.0,
            23 + math.sin(angle) * 11.0,
            16 + math.cos(angle) * 15.0,
            23 + math.sin(angle) * 15.0,
            2.2,
        )
    return canvas


def empty_entity():
    """A hollow diamond: an entity with nothing in it."""
    canvas = Canvas()
    canvas.polygon([(16, 4), (28, 16), (16, 28), (4, 16)])
    canvas.polygon([(16, 9), (23, 16), (16, 23), (9, 16)])
    canvas.erase_disc(16, 16, 0.0)
    inner = Canvas()
    inner.polygon([(16, 9), (23, 16), (16, 23), (9, 16)])
    for y in range(canvas.size):
        for x in range(canvas.size):
            if inner.pixels[y][x][3] > 0:
                canvas.pixels[y][x] = (0, 0, 0, 0)
    return canvas


def _cube(canvas, inset=0.0, alpha=1.0):
    """An isometric cube: a top face, a left face and a right face."""
    top = 4 + inset
    bottom = 28 - inset
    middle = 16
    canvas.polygon([(16, top), (28, top + 6), (16, middle + 1), (4, top + 6)], alpha)
    canvas.polygon([(4, top + 8), (15, middle + 2), (15, bottom), (4, bottom - 6)], alpha * 0.72)
    canvas.polygon([(28, top + 8), (17, middle + 2), (17, bottom), (28, bottom - 6)], alpha * 0.45)


def mesh():
    """A cube: any primitive mesh."""
    canvas = Canvas()
    _cube(canvas)
    return canvas


def prefab():
    """A cube with a solid corner: a mesh that stands for other entities."""
    canvas = Canvas()
    _cube(canvas, inset=2.0)
    canvas.disc(24, 24, 5.0)
    return canvas


def sphere():
    """A ball with an equator, so it does not read as a flat disc."""
    canvas = Canvas()
    # A plain disc. Among a cube, a cone and a capsule the round one is the sphere; a
    # seam across it only makes it read as an egg with a mouth in it.
    canvas.disc(16, 16, 12.0)
    return canvas


def plane():
    """A ground plane in perspective."""
    canvas = Canvas()
    canvas.polygon([(3, 22), (12, 10), (29, 10), (20, 22)])
    return canvas


def capsule():
    """A pill standing up."""
    canvas = Canvas()
    canvas.round_rect(9, 3, 23, 29, 7.0)
    return canvas


def cylinder():
    """A cylinder seen from slightly above."""
    canvas = Canvas()
    # Outlined, because a solid one with a rounded top is a capsule with a hat on.
    canvas.rect(8, 9, 10, 23)
    canvas.rect(22, 9, 24, 23)
    canvas.ellipse_ring(16, 9, 7.0, 3.0, 2.0)
    canvas.ellipse_ring(16, 23, 7.0, 3.0, 2.0)
    canvas.erase_rect(11, 19, 21, 23)
    return canvas


def cone():
    """A cone: a triangle over an ellipse."""
    canvas = Canvas()
    canvas.polygon([(16, 3), (26, 23), (6, 23)])
    canvas.round_rect(6, 22, 26, 28, 3.0)
    return canvas


def text_entity():
    """A capital T on a baseline."""
    canvas = Canvas()
    canvas.rect(5, 6, 27, 10)
    canvas.round_rect(14, 6, 18, 27, 1.0)
    return canvas


# --- asset types ---------------------------------------------------------------------


def folder():
    """A closed folder: a tab on the left and a body below it."""
    canvas = Canvas()
    canvas.round_rect(3, 6, 15, 14, 1.5)
    canvas.round_rect(3, 11, 29, 26, 2.0)
    return canvas


def folder_open():
    """The same folder with its front panel tilted open."""
    canvas = Canvas()
    canvas.round_rect(3, 5, 15, 13, 1.5)
    canvas.round_rect(3, 10, 29, 19, 2.0)
    canvas.polygon([(2, 27), (7, 14), (29, 14), (24, 27)])
    # The gap between the back and the open front panel, or the two merge into a blob.
    canvas.erase_rect(6, 13, 29, 14)
    return canvas


def _document(canvas, lines=0, alpha=1.0):
    """A sheet with a folded top-right corner."""
    canvas.polygon([(7, 3), (20, 3), (26, 9), (26, 29), (7, 29)], alpha)
    canvas.polygon([(20, 3), (20, 9), (26, 9)], alpha * 0.4)
    del lines


def scene_asset():
    """A sheet framing a cube: a scene holds entities."""
    canvas = Canvas()
    _document(canvas)
    canvas.erase_rect(10, 13, 23, 25)
    canvas.outline(10, 13, 23, 25, 1.6)
    canvas.polygon([(16.5, 15), (21, 17.5), (16.5, 20), (12, 17.5)])
    canvas.rect(12, 18, 16, 23, alpha=0.7)
    canvas.rect(17, 18, 21, 23, alpha=0.45)
    return canvas


def script_asset():
    """A sheet with lines of code on it."""
    canvas = Canvas()
    _document(canvas)
    canvas.rect(10, 14, 20, 16)
    canvas.rect(13, 18, 23, 20)
    canvas.rect(10, 22, 18, 24)
    return canvas


def material_asset():
    """A swatch split on the diagonal: a surface, not a shape."""
    canvas = Canvas()
    canvas.round_rect(4, 4, 28, 28, 3.0, alpha=0.45)
    canvas.polygon([(4, 28), (28, 4), (28, 28)])
    return canvas


def texture_asset():
    """A picture: a frame, a sun and a hill."""
    canvas = Canvas()
    canvas.outline(4, 6, 28, 26, 2.4)
    canvas.disc(11, 13, 2.6)
    canvas.polygon([(6, 24), (14, 15), (19, 21), (23, 17), (26, 24)])
    return canvas


def environment_asset():
    """A globe with a meridian: an environment map."""
    canvas = Canvas()
    canvas.ring(16, 16, 12.0, 2.4)
    canvas.ellipse_ring(16, 16, 5.0, 11.0, 1.8)
    canvas.rect(5, 15, 27, 17)
    return canvas


def audio_asset():
    """A waveform."""
    canvas = Canvas()
    for x, height in ((5, 8), (10, 16), (15, 24), (20, 14), (25, 9)):
        canvas.round_rect(x, 16 - height * 0.5, x + 3, 16 + height * 0.5, 1.5)
    return canvas


def font_asset():
    """A capital A."""
    canvas = Canvas()
    canvas.polygon([(16, 4), (26, 28), (21, 28), (16, 15), (11, 28), (6, 28)])
    canvas.rect(11, 20, 21, 23)
    return canvas


def generic_asset():
    """A plain sheet: a type the browser has no glyph for."""
    canvas = Canvas()
    _document(canvas)
    return canvas


# --- chrome glyphs -------------------------------------------------------------------


def play():
    canvas = Canvas()
    canvas.polygon([(9, 5), (27, 16), (9, 27)])
    return canvas


def pause():
    canvas = Canvas()
    canvas.round_rect(8, 6, 14, 26, 1.5)
    canvas.round_rect(18, 6, 24, 26, 1.5)
    return canvas


def stop():
    canvas = Canvas()
    canvas.round_rect(7, 7, 25, 25, 2.0)
    return canvas


def step():
    canvas = Canvas()
    canvas.polygon([(7, 6), (21, 16), (7, 26)])
    canvas.rect(23, 6, 26, 26)
    return canvas


def translate():
    """Three arrows out of one corner."""
    canvas = Canvas()
    canvas.arrow(7, 25, 27, 25, head=6.0)
    canvas.arrow(7, 25, 7, 5, head=6.0)
    canvas.arrow(7, 25, 20, 12, width=1.8, head=5.0)
    return canvas


def rotate():
    """A circle with an arrowhead: an orbit."""
    canvas = Canvas()
    canvas.arc(16, 16, 10.5, 2.6, math.radians(20), math.radians(320))
    canvas.polygon([(24.0, 5.0), (27.5, 13.5), (18.5, 11.0)])
    return canvas


def scale():
    """A square with a smaller square at its far corner."""
    canvas = Canvas()
    canvas.outline(4, 14, 19, 28, 2.4)
    canvas.round_rect(17, 4, 28, 15, 1.5)
    return canvas


def grid():
    canvas = Canvas()
    for offset in (6, 15, 24):
        canvas.rect(offset, 5, offset + 2, 27)
        canvas.rect(5, offset, 27, offset + 2)
    return canvas


def chart():
    """Three bars: statistics."""
    canvas = Canvas()
    canvas.rect(5, 26, 27, 28)
    canvas.rect(7, 16, 11, 26)
    canvas.rect(14, 9, 18, 26)
    canvas.rect(21, 19, 25, 26)
    return canvas


def plus():
    canvas = Canvas()
    canvas.round_rect(14, 5, 18, 27, 1.5)
    canvas.round_rect(5, 14, 27, 18, 1.5)
    return canvas


def search():
    canvas = Canvas()
    canvas.ring(14, 14, 8.5, 2.6)
    canvas.arrow(20, 20, 27, 27, width=2.6, head=3.0)
    return canvas


def refresh():
    """Two arrows chasing each other round a circle."""
    canvas = Canvas()
    canvas.arc(16, 16, 10.0, 2.4, math.radians(200), math.radians(340))
    canvas.arc(16, 16, 10.0, 2.4, math.radians(20), math.radians(160))
    canvas.polygon([(26, 10), (27, 19), (19, 14)])
    canvas.polygon([(6, 22), (5, 13), (13, 18)])
    return canvas


def chevron_right():
    canvas = Canvas()
    canvas.polygon([(12, 6), (22, 16), (12, 26), (12, 21), (17, 16), (12, 11)])
    return canvas


def chevron_down():
    canvas = Canvas()
    canvas.polygon([(6, 12), (16, 22), (26, 12), (21, 12), (16, 17), (11, 12)])
    return canvas


def browse_folder():
    """A folder with an ellipsis: choose a directory."""
    canvas = Canvas()
    canvas.round_rect(3, 6, 15, 14, 1.5)
    canvas.round_rect(3, 11, 29, 26, 2.0)
    for x in (9, 16, 23):
        canvas.erase_disc(x, 19, 1.9)
    return canvas


def save():
    """A disk: a square, a shutter and a label."""
    canvas = Canvas()
    canvas.polygon([(5, 5), (23, 5), (27, 9), (27, 27), (5, 27)])
    canvas.erase_rect(10, 5, 21, 12)
    canvas.outline(10, 5, 21, 12, 1.6)
    canvas.erase_rect(15, 6, 18, 11)
    canvas.erase_rect(9, 16, 23, 27)
    canvas.outline(9, 16, 23, 27, 1.6)
    canvas.rect(12, 19, 20, 20)
    canvas.rect(12, 22, 20, 23)
    return canvas


def trash():
    canvas = Canvas()
    canvas.rect(11, 4, 21, 7)
    canvas.rect(6, 9, 26, 12)
    canvas.polygon([(8, 13), (24, 13), (22, 28), (10, 28)])
    return canvas


def close():
    canvas = Canvas()
    canvas.segment(8, 8, 24, 24, 3.0)
    canvas.segment(24, 8, 8, 24, 3.0)
    return canvas


def info():
    """An 'i' in a circle: section 20.7.1's info toast."""
    canvas = Canvas()
    canvas.ring(16, 16, 12.5, 2.5)
    canvas.disc(16, 10.5, 1.9)
    canvas.segment(16, 14.5, 16, 22.5, 2.6)
    return canvas


def success():
    """A tick in a circle: section 20.7.1's success toast."""
    canvas = Canvas()
    canvas.ring(16, 16, 12.5, 2.5)
    canvas.segment(9.5, 16.5, 14, 21, 2.6)
    canvas.segment(14, 21, 22.5, 11, 2.6)
    return canvas


def warning():
    """A triangle with the exclamation cut out of it.

    Filled rather than outlined, and the mark is a hole rather than a stroke, because
    at the 16 px a toast draws it an outlined triangle is one pixel of line and the
    exclamation inside it is not readable at all.
    """
    canvas = Canvas()
    canvas.polygon([(16, 3.5), (30, 28), (2, 28)])
    canvas.erase_rect(14.6, 12.5, 17.4, 21)
    canvas.erase_disc(16, 24.4, 1.8)
    return canvas


def error():
    """A cross in a circle: section 20.7.1's error toast."""
    canvas = Canvas()
    canvas.ring(16, 16, 12.5, 2.5)
    canvas.segment(11.5, 11.5, 20.5, 20.5, 2.6)
    canvas.segment(20.5, 11.5, 11.5, 20.5, 2.6)
    return canvas


def duplicate():
    """Two sheets, the back one offset."""
    canvas = Canvas()
    canvas.outline(11, 5, 27, 21, 2.2)
    canvas.erase_rect(4, 10, 23, 28)
    canvas.polygon([(5, 11), (18, 11), (22, 15), (22, 27), (5, 27)])
    canvas.erase_rect(9, 16, 18, 18)
    canvas.erase_rect(9, 20, 18, 22)
    return canvas


def settings():
    """A gear: a ring with eight teeth."""
    canvas = Canvas()
    canvas.ring(16, 16, 8.0, 3.0)
    for index in range(8):
        angle = index * math.pi / 4.0
        canvas.segment(
            16 + math.cos(angle) * 9.0,
            16 + math.sin(angle) * 9.0,
            16 + math.cos(angle) * 14.0,
            16 + math.sin(angle) * 14.0,
            3.4,
        )
    return canvas


def console_icon():
    """A prompt in a frame."""
    canvas = Canvas()
    canvas.outline(4, 6, 28, 26, 2.4)
    canvas.polygon([(9, 12), (15, 16), (9, 20)])
    canvas.rect(17, 19, 24, 21)
    return canvas


ICONS = {
    "DirectionalLight": directional_light,
    "PointLight": point_light,
    "SpotLight": spot_light,
    "Camera": camera,
    "AudioSource": audio_source,
    "SkyLight": sky_light,
    "Empty": empty_entity,
    "Mesh": mesh,
    "Prefab": prefab,
    "Sphere": sphere,
    "Plane": plane,
    "Capsule": capsule,
    "Cylinder": cylinder,
    "Cone": cone,
    "Text": text_entity,
    "Folder": folder,
    "FolderOpen": folder_open,
    "Scene": scene_asset,
    "Script": script_asset,
    "Material": material_asset,
    "Texture": texture_asset,
    "EnvironmentMap": environment_asset,
    "AudioClip": audio_asset,
    "Font": font_asset,
    "Asset": generic_asset,
    "Play": play,
    "Pause": pause,
    "Stop": stop,
    "Step": step,
    "Translate": translate,
    "Rotate": rotate,
    "Scale": scale,
    "Grid": grid,
    "Chart": chart,
    "Plus": plus,
    "Search": search,
    "Refresh": refresh,
    "ChevronRight": chevron_right,
    "ChevronDown": chevron_down,
    "BrowseFolder": browse_folder,
    "Save": save,
    "Trash": trash,
    "Close": close,
    "Duplicate": duplicate,
    "Settings": settings,
    "Console": console_icon,
    "Info": info,
    "Success": success,
    "Warning": warning,
    "Error": error,
}


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    for name, build in ICONS.items():
        path = os.path.join(OUT_DIR, name + ".png")
        build().write_png(path)
        print("wrote", path)


if __name__ == "__main__":
    main()