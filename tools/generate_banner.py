"""Generate assets/banner.png — pixel-art narwhal + wordmark, project palette."""

import random
from collections.abc import Iterable
from dataclasses import dataclass
from pathlib import Path
from typing import TypeAlias

from PIL import Image, ImageDraw, ImageFont

REPO_ROOT: Path = Path(__file__).resolve().parent.parent
FONT_PATH: Path = REPO_ROOT / "android/app/src/main/res/font/press_start_2p.ttf"
OUT_PATH: Path = REPO_ROOT / "assets/banner.png"

Color: TypeAlias = tuple[int, int, int]
Pixel: TypeAlias = tuple[int, int]


@dataclass(frozen=True)
class Palette:
    canvas: Color = (10, 10, 12)
    wordmark: Color = (255, 140, 0)
    wordmark_shadow: Color = (153, 76, 0)
    subtitle: Color = (255, 181, 33)
    body_light: Color = (223, 230, 238)
    body_mid: Color = (157, 176, 196)
    body_dark: Color = (90, 110, 132)
    speckle: Color = (74, 92, 116)
    tusk_ivory: Color = (242, 234, 216)
    tusk_stripe: Color = (200, 134, 42)
    eye: Color = (16, 24, 34)
    shine: Color = (255, 255, 255)
    sparkle_dim: Color = (46, 34, 16)
    sparkle_bright: Color = (60, 44, 20)


@dataclass(frozen=True)
class Silhouette:
    centerline: float = 27.0
    nose_x: int = 30
    melon_x: int = 40
    deepest_x: int = 58
    tail_x: int = 116

    def half_height(self, x: int) -> float:
        if x < self.nose_x or x > self.tail_x:
            return 0.0
        if x <= self.melon_x:
            t = (x - self.nose_x) / 10.0
            return 3.0 + (t**0.7) * 13.0
        if x <= self.deepest_x:
            t = (x - self.melon_x) / 18.0
            return 16.0 + t * 2.0
        t = (x - self.deepest_x) / 58.0
        return 18.0 * (1.0 - t) ** 1.25 + 3.0 * t

    def top(self, x: int) -> int:
        return round(self.centerline - self.half_height(x))

    def bottom(self, x: int) -> int:
        return round(self.centerline + self.half_height(x))

    def column(self, x: int) -> Iterable[int]:
        return range(self.top(x), self.bottom(x) + 1)


@dataclass(frozen=True)
class Tusk:
    base_x: int = 33
    y: int = 28
    length: int = 33
    max_thickness: float = 3.2
    stripe_period: int = 6
    stripe_width: int = 3

    def thickness_at(self, step: int) -> float:
        return (1.0 - step / self.length) * self.max_thickness

    def spans(self) -> Iterable[tuple[int, int, int]]:
        for step in range(self.length):
            half = self.thickness_at(step) / 2
            yield self.base_x - step, round(self.y - half), round(self.y + half)


@dataclass(frozen=True)
class NarwhalSpec:
    width: int = 132
    height: int = 56
    silhouette: Silhouette = Silhouette()
    tusk: Tusk = Tusk()
    speckle_seed: int = 1337
    speckle_attempts: int = 380


class NarwhalRenderer:
    def __init__(self, spec: NarwhalSpec, palette: Palette) -> None:
        self._spec: NarwhalSpec = spec
        self._palette: Palette = palette
        self._image: Image.Image = Image.new(
            "RGBA", (spec.width, spec.height), (0, 0, 0, 0)
        )
        self._draw: ImageDraw.ImageDraw = ImageDraw.Draw(self._image)

    def render(self) -> Image.Image:
        self._fill_body()
        self._shade_belly()
        self._fill_tail_stock()
        self._draw_flukes()
        self._draw_dorsal_ridge()
        self._draw_pectoral_fin()
        self._scatter_speckles()
        self._draw_face()
        self._draw_tusk()
        return self._image

    def _fill_body(self) -> None:
        body = self._spec.silhouette
        for x in range(body.nose_x, body.tail_x + 1):
            for y in body.column(x):
                self._draw.point((x, y), fill=self._palette.body_light)

    def _shade_belly(self) -> None:
        body = self._spec.silhouette
        for x in range(body.nose_x + 4, body.tail_x):
            shade_top = round(body.centerline + body.half_height(x) * 0.25)
            for y in range(shade_top, body.bottom(x) + 1):
                self._draw.point((x, y), fill=self._palette.body_mid)

    def _fill_tail_stock(self) -> None:
        self._draw.polygon(
            [(104, 21), (126, 24), (126, 30), (104, 33)],
            fill=self._palette.body_light,
        )

    def _draw_flukes(self) -> None:
        mid = self._palette.body_mid
        light = self._palette.body_light
        for fill, polygons in (
            (
                mid,
                [[(110, 24), (131, 8), (124, 26)], [(110, 30), (131, 46), (124, 28)]],
            ),
            (
                light,
                [[(114, 25), (128, 12), (123, 25)], [(114, 29), (128, 42), (123, 29)]],
            ),
        ):
            for polygon in polygons:
                self._draw.polygon(polygon, fill=fill)

    def _draw_dorsal_ridge(self) -> None:
        body = self._spec.silhouette
        for x in range(56, 100, 7):
            self._draw.point(
                [(x, body.top(x) - 1), (x + 1, body.top(x) - 1)],
                fill=self._palette.body_mid,
            )

    def _draw_pectoral_fin(self) -> None:
        self._draw.polygon(
            [(48, 40), (60, 40), (53, 52), (49, 46)], fill=self._palette.body_mid
        )
        self._draw.polygon([(50, 41), (57, 41), (53, 49)], fill=self._palette.body_dark)

    def _scatter_speckles(self) -> None:
        body = self._spec.silhouette
        rng = random.Random(self._spec.speckle_seed)
        for _ in range(self._spec.speckle_attempts):
            x = rng.randint(46, 108)
            half = body.half_height(x)
            if half < 6.0:
                continue
            depth = rng.random() ** 1.6 * half * 1.1
            if rng.random() >= max(0.0, 1.0 - depth / (half * 0.55)):
                continue
            self._stamp_speckle(
                x, round(body.top(x) + depth), 1 if rng.random() < 0.9 else 2
            )

    def _stamp_speckle(self, x: int, y: int, size: int) -> None:
        for dx in range(size):
            for dy in range(size):
                if self._opaque(x + dx, y + dy):
                    self._draw.point((x + dx, y + dy), fill=self._palette.speckle)

    def _draw_face(self) -> None:
        eye_pixels = [(38, 24), (39, 24), (38, 25), (39, 25), (38, 26), (39, 26)]
        self._draw.point(eye_pixels, fill=self._palette.eye)
        self._draw.point((38, 24), fill=self._palette.shine)
        smile = self._smile_arc(origin=(31, 28), width=10)
        self._draw.point(smile, fill=self._palette.body_dark)

    @staticmethod
    def _smile_arc(origin: Pixel, width: int) -> list[Pixel]:
        ox, oy = origin
        profile = (3, 3, 4, 4, 3, 3, 2, 1, 0, 0)[:width]
        return [(ox + dx, oy + dy) for dx, dy in enumerate(profile)]

    def _draw_tusk(self) -> None:
        tusk = self._spec.tusk
        for x, y0, y1 in tusk.spans():
            for y in range(y0, y1 + 1):
                self._draw.point((x, y), fill=self._palette.tusk_ivory)
        for band in range(0, tusk.length - 1, tusk.stripe_period):
            self._paint_stripe_band(band)

    def _paint_stripe_band(self, band: int) -> None:
        tusk = self._spec.tusk
        for j in range(tusk.stripe_width):
            step = band + j
            x = tusk.base_x - step
            half = tusk.thickness_at(step) / 2
            y0, y1 = round(tusk.y - half), round(tusk.y + half)
            slant = (1 if j >= 1 else 0) - (1 if j == 2 else 0)
            for y in range(y0, y1 + 1):
                sy = y + slant
                if not y0 - 1 <= sy <= y1 + 1:
                    continue
                if self._color_at(x, sy) == self._palette.tusk_ivory:
                    self._draw.point((x, sy), fill=self._palette.tusk_stripe)

    def _opaque(self, x: int, y: int) -> bool:
        return bool(self._image.getpixel((x, y))[3] > 0)

    def _color_at(self, x: int, y: int) -> Color | None:
        pixel = self._image.getpixel((x, y))
        if not isinstance(pixel, tuple) or pixel[3] == 0:
            return None
        return (pixel[0], pixel[1], pixel[2])


@dataclass(frozen=True)
class Wordmark:
    text: str
    font: ImageFont.FreeTypeFont
    color: Color
    shadow: Color | None

    def width(self, draw: ImageDraw.ImageDraw) -> int:
        left, _, right, _ = draw.textbbox((0, 0), self.text, font=self.font)
        return right - left

    def paint(self, draw: ImageDraw.ImageDraw, x: int, y: int) -> None:
        if self.shadow is not None:
            draw.text((x + 6, y + 6), self.text, font=self.font, fill=self.shadow)
        draw.text((x, y), self.text, font=self.font, fill=self.color)


@dataclass(frozen=True)
class BannerLayout:
    width: int = 1280
    height: int = 720
    wordmark_size: int = 108
    subtitle_size: int = 30
    wordmark_y: int = 56
    subtitle_y: int = 200
    sprite_scale: int = 7
    sprite_y: int = 268
    sparkle_seed: int = 42
    sparkle_count: int = 40


def centered_x(canvas_width: int, content_width: int) -> int:
    return (canvas_width - content_width) // 2


def scatter_sparkles(
    draw: ImageDraw.ImageDraw,
    layout: BannerLayout,
    palette: Palette,
) -> None:
    rng = random.Random(layout.sparkle_seed)
    for _ in range(layout.sparkle_count):
        x = rng.randint(60, layout.width - 60)
        y = rng.randint(layout.sprite_y, layout.height - 24)
        if rng.random() < 0.5:
            draw.point((x, y), fill=palette.sparkle_bright)
        else:
            draw.rectangle([x, y, x + 2, y + 2], fill=palette.sparkle_dim)


def render_banner(layout: BannerLayout, palette: Palette) -> Image.Image:
    canvas = Image.new("RGB", (layout.width, layout.height), palette.canvas)
    draw = ImageDraw.Draw(canvas)

    wordmark = Wordmark(
        text="NARVAL",
        font=ImageFont.truetype(str(FONT_PATH), layout.wordmark_size),
        color=palette.wordmark,
        shadow=palette.wordmark_shadow,
    )
    wordmark.paint(
        draw, centered_x(layout.width, wordmark.width(draw)), layout.wordmark_y
    )

    subtitle = Wordmark(
        text="flipper zero runtime",
        font=ImageFont.truetype(str(FONT_PATH), layout.subtitle_size),
        color=palette.subtitle,
        shadow=None,
    )
    subtitle.paint(
        draw, centered_x(layout.width, subtitle.width(draw)), layout.subtitle_y
    )

    spec = NarwhalSpec()
    sprite = NarwhalRenderer(spec, palette).render()
    scale = layout.sprite_scale
    scaled = sprite.resize((spec.width * scale, spec.height * scale), Image.NEAREST)
    canvas.paste(
        scaled, (centered_x(layout.width, spec.width * scale), layout.sprite_y), scaled
    )

    scatter_sparkles(draw, layout, palette)
    return canvas


def main() -> None:
    banner = render_banner(BannerLayout(), Palette())
    OUT_PATH.parent.mkdir(parents=True, exist_ok=True)
    banner.save(OUT_PATH)
    print(f"saved {OUT_PATH}")


if __name__ == "__main__":
    main()
