"""Draw Xbox's buttons in the style of the game's own PlayStation ones: assets/icons/xbox-buttons.bin.

The game has one white picture for each button. While an Xbox controller is used, the renderer puts ours in their place
(src/runtime/gpu/button_icons.h). The file is in the repository: run this only to change the pictures. Needs Pillow and a bold font.

Usage: python tools/button_icons.py [--show sheet.png]
"""
import argparse
from pathlib import Path
import struct

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

root = Path(__file__).resolve().parent.parent
FONT = "C:/Windows/Fonts/arialbd.ttf"
FINE = 8  # drawn so many times larger

# The game's pictures: size and hash (FNV-1a, 64 bit) of their blocks in rows, and what to draw instead.
ICONS = {
    "ps_cross": (64, 0x4006E08F67DA6CA6, ("disc", "A")), "ps_circle": (64, 0xC729B503BB0AEC21, ("disc", "B")),
    "ps_square": (64, 0xD3D38F690821CF29, ("disc", "X")), "ps_triangle": (64, 0x73427F963F0ECC09, ("disc", "Y")),
    "ps_l1": (64, 0x312DDD663646EF9C, ("shoulder", "LB")), "ps_r1": (64, 0x277FFE191431B641, ("shoulder", "RB")),
    "ps_l2": (64, 0xDF48D8B67D48FB96, ("trigger", "LT")), "ps_r2": (64, 0x337298AB56E45DEE, ("trigger", "RT")),
    "ps_l3": (128, 0xFDEE927386CED274, ("stick", "LS")), "ps_r3": (128, 0x92F955847B25E0E4, ("stick", "RS")),
    "ps_dpad_up": (128, 0xBD8E68E8ACE611F1, ("dpad", "u")), "ps_dpad_down": (128, 0xEFBA193D0910AFD1, ("dpad", "d")),
    "ps_dpad_left": (128, 0x48D751F06B857A8E, ("dpad", "l")), "ps_dpad_right": (128, 0x66304ED6247EA49E, ("dpad", "r")),
    "ps_dpad_updown": (128, 0x2754079E85951B98, ("dpad", "ud")), "ps_dpad_leftright": (128, 0x4A099A174B8601DD, ("dpad", "lr")),
    "ps_options": (64, 0x255E1A8FA8327994, ("menu", "")), "ps_tpad": (64, 0xCAEE057CBF7A51E2, ("view", "")),
}


def shape(size, kind, text):
    """Where it is white."""
    mask = Image.new("L", (size * FINE, size * FINE))
    draw = ImageDraw.Draw(mask)

    def scaled(*points):
        return [p * FINE for p in points]

    def write(middle_x, middle_y, letters, height):
        font = ImageFont.truetype(FONT, round(height * FINE / 0.716))  # the height of a capital
        draw.text((middle_x * FINE, (middle_y + height / 2) * FINE), letters, 0, font, anchor="ms", stroke_width=round(height * FINE / 40), stroke_fill=0)

    if kind == "disc":
        draw.ellipse(scaled(8, 8, 56, 56), 255)
        write(32, 32, text, 24)
    elif kind == "shoulder":
        draw.ellipse(scaled(8, 14, 56, 54), 255)
        draw.rectangle(scaled(0, 34, 64, 64), 0)
        draw.rectangle(scaled(8, 34, 56, 40), 255)
        draw.rounded_rectangle(scaled(8, 34, 56, 50), 4 * FINE, 255)
        write(32, 33.5, text, 18.5)
    elif kind == "trigger":
        draw.ellipse(scaled(8, -32, 56, 56), 255)
        draw.rectangle(scaled(0, -40, 64, 12), 0)
        draw.rounded_rectangle(scaled(8, 8, 56, 20), 4 * FINE, 255)
        write(32, 27.5, text, 18.5)
    elif kind == "stick":
        draw.ellipse(scaled(32, 32, 96, 96), 255)
        write(64, 64, text, 19)
    elif kind == "dpad":
        draw.rounded_rectangle(scaled(32, 54, 96, 74), 4 * FINE, 255)
        draw.rounded_rectangle(scaled(54, 32, 74, 96), 4 * FINE, 255)
        arrow = [(64, 13), (71, 24), (57, 24)]
        turn = {"u": lambda x, y: (x, y), "d": lambda x, y: (x, 128 - y), "l": lambda x, y: (y, x), "r": lambda x, y: (128 - y, x)}
        for way in text:
            draw.polygon([tuple(scaled(*turn[way](x, y))) for x, y in arrow], 255)
    elif kind == "menu":
        draw.ellipse(scaled(8, 8, 56, 56), 255)
        for y in (23, 32, 41):
            draw.rounded_rectangle(scaled(20, y - 2, 44, y + 2), FINE, 0)
    elif kind == "view":
        draw.ellipse(scaled(8, 8, 56, 56), 255)
        draw.rounded_rectangle(scaled(19, 20, 38, 35), 2 * FINE, 0)
        draw.rounded_rectangle(scaled(22.5, 23.5, 34.5, 31.5), FINE, 255)
        draw.rounded_rectangle(scaled(24, 26, 47, 45), 3 * FINE, 255)
        draw.rounded_rectangle(scaled(26, 28, 45, 43), 2 * FINE, 0)
    return mask.resize((size, size), Image.Resampling.BOX)


def draw(size, kind, text):
    """White with a soft black shadow to the lower right, as the game's."""
    white = shape(size, kind, text)
    shadow = ImageChops.offset(white, 1, 1).filter(ImageFilter.GaussianBlur(1.3)).point(lambda a: a * 45 // 100)
    black = Image.new("RGBA", white.size, (0, 0, 0, 255))
    black.putalpha(shadow)
    picture = Image.new("RGBA", white.size, (255, 255, 255, 255))
    picture.putalpha(white)
    return Image.alpha_composite(black, picture)


def block(texels):
    """BC3 of 16 grey texels with alpha."""
    alphas = [a for *_, a in texels]
    high, low = max(alphas), min(alphas)
    steps = [high, low] + [((7 - i) * high + i * low) // 7 for i in range(1, 7)]
    bits = 0
    if high > low:
        for i, a in enumerate(alphas):
            bits |= min(range(8), key=lambda s: abs(steps[s] - a)) << 3 * i
    seen = [t[0] for t in texels if t[3]] or [255]
    light, dark = max(seen), min(seen)
    colors = [(g * 31 + 127) // 255 << 11 | (g * 63 + 127) // 255 << 5 | (g * 31 + 127) // 255 for g in (light, dark)]
    greys = [light, dark, (2 * light + dark) // 3, (light + 2 * dark) // 3]
    which = 0
    if colors[0] > colors[1]:
        for i, t in enumerate(texels):
            which |= (min(range(4), key=lambda s: abs(greys[s] - t[0])) if t[3] else 0) << 2 * i
    return bytes((high, low)) + bits.to_bytes(6, "little") + struct.pack("<HHI", *colors, which)


def compress(picture):
    pixels, (width, height) = picture.load(), picture.size
    return b"".join(block([pixels[x + i % 4, y + i // 4] for i in range(16)]) for y in range(0, height, 4) for x in range(0, width, 4))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--show", help="also draw all of them into this picture")
    arguments = parser.parse_args()
    pictures = {name: draw(size, *what) for name, (size, _, what) in ICONS.items()}
    # "HBI1", how many, then for each: the hash, the bytes and where they begin.
    head, data = struct.pack("<4sI", b"HBI1", len(ICONS)), b""
    start = len(head) + 16 * len(ICONS)
    for name, picture in pictures.items():
        blocks = compress(picture)
        head += struct.pack("<QII", ICONS[name][1], len(blocks), start + len(data))
        data += blocks
    (root / "assets/icons/xbox-buttons.bin").write_bytes(head + data)
    if arguments.show:
        sheet = Image.new("RGBA", (6 * 140, 3 * 140), (61, 80, 118, 255))
        for i, picture in enumerate(pictures.values()):
            sheet.alpha_composite(picture.resize((128, 128), Image.Resampling.LANCZOS), (i % 6 * 140 + 6, i // 6 * 140 + 6))
        sheet.save(arguments.show)


if __name__ == "__main__":
    main()
