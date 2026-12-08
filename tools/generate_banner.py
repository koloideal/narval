"""Generate assets/banner.png — pixel-art narwhal + wordmark, project palette."""

import random
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

REPO = Path(__file__).resolve().parent.parent
FONT_PATH = REPO / "android/app/src/main/res/font/press_start_2p.ttf"
OUT_PATH = REPO / "assets/banner.png"

W, H = 1280, 720
BLACK = (10, 10, 12)
ORANGE = (255, 140, 0)
ORANGE_DARK = (153, 76, 0)
AMBER = (255, 181, 33)

BODY_LIGHT = (223, 230, 238)
BODY_MID = (157, 176, 196)
BODY_DARK = (90, 110, 132)
SPECKLE = (74, 92, 116)
TUSK_IVORY = (242, 234, 216)
TUSK_STRIPE = (200, 134, 42)
EYE_DARK = (16, 24, 34)
SHINE = (255, 255, 255)

# Narwhal bitmap resolution (scaled up for the banner)
NW, NH = 132, 56


def body_half_height(x: int) -> float:
    """Narwhal silhouette: half-height of the body at column x, head at left."""
    if x < 30 or x > 116:
        return 0.0
    if x <= 40:
        # rounded melon forehead curving down to the nose
        t = (x - 30) / 10.0
        return 3.0 + (t ** 0.7) * 13.0
    if x <= 58:
        # deepest section just behind the head
        t = (x - 40) / 18.0
        return 16.0 + t * 2.0
    # long taper toward the tail stock
    t = (x - 58) / 58.0
    return 18.0 * (1.0 - t) ** 1.25 + 3.0 * t


def draw_narwhal() -> Image.Image:
    img = Image.new("RGBA", (NW, NH), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    cy = 27.0

    # --- body: column-by-column teardrop silhouette ---
    for x in range(30, 117):
        h = body_half_height(x)
        top = round(cy - h)
        bot = round(cy + h)
        for y in range(top, bot + 1):
            d.point((x, y), fill=BODY_LIGHT)

    # --- belly shading: darker lower band following the silhouette ---
    for x in range(34, 116):
        h = body_half_height(x)
        bot = round(cy + h)
        shade_top = round(cy + h * 0.25)
        for y in range(shade_top, bot + 1):
            d.point((x, y), fill=BODY_MID)

    # --- tail stock junction filler ---
    d.polygon([(104, 21), (126, 24), (126, 30), (104, 33)], fill=BODY_LIGHT)

    # --- tail flukes: two triangular lobes fanning up/down at the right ---
    d.polygon([(110, 24), (131, 8), (124, 26)], fill=BODY_MID)
    d.polygon([(110, 30), (131, 46), (124, 28)], fill=BODY_MID)
    d.polygon([(114, 25), (128, 12), (123, 25)], fill=BODY_LIGHT)
    d.polygon([(114, 29), (128, 42), (123, 29)], fill=BODY_LIGHT)

    # --- dorsal ridge: small bumps along the back instead of a fin ---
    for bx in range(56, 100, 7):
        h = body_half_height(bx)
        top = round(cy - h)
        d.point([(bx, top - 1), (bx + 1, top - 1)], fill=BODY_MID)

    # --- pectoral fin: small flipper hanging below, behind the head ---
    d.polygon([(48, 40), (60, 40), (53, 52), (49, 46)], fill=BODY_MID)
    d.polygon([(50, 41), (57, 41), (53, 49)], fill=BODY_DARK)

    # --- mottled speckles: dense on the back, fading toward the belly ---
    rng = random.Random(1337)
    for _ in range(380):
        x = rng.randint(46, 108)
        h = body_half_height(x)
        if h < 6.0:
            continue
        top = cy - h
        # pick a depth in the upper 55% of the body at this column
        depth = rng.random() ** 1.6 * h * 1.1
        y = round(top + depth)
        density = max(0.0, 1.0 - depth / (h * 0.55))
        if rng.random() < density:
            size = 1 if rng.random() < 0.9 else 2
            for dx in range(size):
                for dy in range(size):
                    if img.getpixel((x + dx, y + dy))[3] > 0:
                        d.point((x + dx, y + dy), fill=SPECKLE)

    # --- face: eye with shine, smiling mouth ---
    d.point([(38, 24), (39, 24), (38, 25), (39, 25), (38, 26), (39, 26)], fill=EYE_DARK)
    d.point((38, 24), fill=SHINE)
    for x in range(32, 43):
        y = 33 + max(0, (x - 37)) // 3
        d.point((x, y), fill=BODY_DARK)

    # --- tusk: long straight cone, tapering to a point at the tip ---
    tusk_y = 28
    tusk_len = 33
    base_x = 33
    for i in range(tusk_len):
        x = base_x - i
        frac = 1.0 - i / tusk_len
        thick = frac * 3.2
        y0 = round(tusk_y - thick / 2)
        y1 = round(tusk_y + thick / 2)
        for y in range(y0, y1 + 1):
            d.point((x, y), fill=TUSK_IVORY)
    # spiral grooves: alternating diagonal bands along the tusk
    period = 6
    for i in range(0, tusk_len - 1, period):
        for j in range(3):
            x = base_x - i - j
            frac = 1.0 - (i + j) / tusk_len
            thick = frac * 3.2
            y0 = round(tusk_y - thick / 2)
            y1 = round(tusk_y + thick / 2)
            # paint the band slanted: shift down as j grows
            for y in range(y0, y1 + 1):
                sy = y + (1 if j >= 1 else 0) - (1 if j == 2 else 0)
                if not y0 - 1 <= sy <= y1 + 1:
                    continue
                pixel = img.getpixel((x, sy))
                if pixel[3] > 0 and pixel[:3] == TUSK_IVORY:
                    d.point((x, sy), fill=TUSK_STRIPE)

    return img


def pixel_text(
    draw: ImageDraw.ImageDraw,
    xy: tuple[int, int],
    text: str,
    font: ImageFont.FreeTypeFont,
    fill: tuple,
    shadow: tuple | None = None,
) -> None:
    x, y = xy
    if shadow is not None:
        draw.text((x + 6, y + 6), text, font=font, fill=shadow)
    draw.text((x, y), text, font=font, fill=fill)


def main() -> None:
    img = Image.new("RGB", (W, H), BLACK)
    d = ImageDraw.Draw(img)

    font_big = ImageFont.truetype(str(FONT_PATH), 108)
    font_small = ImageFont.truetype(str(FONT_PATH), 30)

    # wordmark
    text = "NARVAL"
    bbox = d.textbbox((0, 0), text, font=font_big)
    tw = bbox[2] - bbox[0]
    pixel_text(d, ((W - tw) // 2, 56), text, font_big, fill=ORANGE, shadow=ORANGE_DARK)

    # subtitle
    sub = "flipper zero runtime"
    sbbox = d.textbbox((0, 0), sub, font=font_small)
    sw = sbbox[2] - sbbox[0]
    pixel_text(d, ((W - sw) // 2, 200), sub, font_small, fill=AMBER)

    # narwhal, big and centered
    narwhal = draw_narwhal()
    scale = 8
    big = narwhal.resize((NW * scale, NH * scale), Image.NEAREST)
    nx = (W - NW * scale) // 2
    ny = 252
    img.paste(big, (nx, ny), big)

    # sparse amber sparkle pixels around the narwhal
    rng = random.Random(42)
    for _ in range(40):
        x = rng.randint(60, W - 60)
        y = rng.randint(252, H - 24)
        if rng.random() < 0.5:
            d.point((x, y), fill=(60, 44, 20))
        else:
            d.rectangle([x, y, x + 2, y + 2], fill=(46, 34, 16))

    OUT_PATH.parent.mkdir(parents=True, exist_ok=True)
    img.save(OUT_PATH)
    print(f"saved {OUT_PATH}")


if __name__ == "__main__":
    main()
