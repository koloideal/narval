"""Generate launcher mipmaps — the banner narwhal with reduced detail.

Reuses NarwhalRenderer from generate_banner but skips the fine texture
(speckles, dorsal ridge, pectoral fin): at 48-192 px those read as noise
instead of detail. The sprite is upscaled by an integer factor with NEAREST
so the pixel edges survive, then the master is downscaled per density.
"""

from pathlib import Path

from PIL import Image, ImageDraw

from generate_banner import NarwhalRenderer, NarwhalSpec, Palette

REPO_ROOT: Path = Path(__file__).resolve().parent.parent
RES_ROOT: Path = REPO_ROOT / "android/app/src/main/res"

MASTER_SIZE: int = 768
SPRITE_SCALE: int = 5

DENSITIES: tuple[tuple[str, int], ...] = (
    ("mdpi", 48),
    ("hdpi", 72),
    ("xhdpi", 96),
    ("xxhdpi", 144),
    ("xxxhdpi", 192),
)


class IconNarwhalRenderer(NarwhalRenderer):
    """Same body, tusk and face — no speckles, dorsal ridge or fin."""

    def render(self) -> Image.Image:
        self._fill_body()
        self._shade_belly()
        self._fill_tail_stock()
        self._draw_flukes()
        self._draw_face()
        self._draw_tusk()
        return self._image


def render_master(palette: Palette) -> Image.Image:
    spec = NarwhalSpec()
    # Full banner detail: speckles, dorsal ridge, fin — the icon is a
    # straight scaled copy of the banner narwhal.
    sprite = NarwhalRenderer(spec, palette).render()
    scaled = sprite.resize(
        (spec.width * SPRITE_SCALE, spec.height * SPRITE_SCALE), Image.NEAREST
    )

    canvas = Image.new("RGB", (MASTER_SIZE, MASTER_SIZE), palette.canvas)
    x = (MASTER_SIZE - scaled.width) // 2
    # Optical centering: the mass reads better slightly above geometric
    # center, and the tusk tip needs the horizontal margin for round crops.
    y = (MASTER_SIZE - scaled.height) // 2 - 20
    canvas.paste(scaled, (x, y), scaled)

    # Sparse ambient water: a few bubbles climbing off the blowhole plus a
    # handful of dim sparkles in the voids — the same language as the banner,
    # just far fewer marks.
    draw = ImageDraw.Draw(canvas)
    mouth_x = x + 34 * SPRITE_SCALE
    mouth_y = y + 24 * SPRITE_SCALE
    for i, (dx, dy, s) in enumerate(((6, -34, 6), (-10, -78, 5), (10, -126, 4))):
        bx = mouth_x + dx * SPRITE_SCALE // 2
        by = mouth_y + dy * SPRITE_SCALE // 2
        draw.rectangle([bx, by, bx + s, by + s], fill=(120, 160, 184))
    import random

    rng = random.Random(7)
    for _ in range(9):
        sx = rng.randint(70, MASTER_SIZE - 70)
        sy = rng.choice((rng.randint(60, 200), rng.randint(MASTER_SIZE - 210, MASTER_SIZE - 60)))
        if rng.random() < 0.5:
            draw.point((sx, sy), fill=palette.sparkle_bright)
        else:
            draw.rectangle([sx, sy, sx + 3, sy + 3], fill=palette.sparkle_dim)
    return canvas


def main() -> None:
    master = render_master(Palette())
    preview = master.resize((192, 192), Image.LANCZOS)
    preview_path = REPO_ROOT / "assets/launcher_preview.png"
    preview.save(preview_path)

    for density, size in DENSITIES:
        out = master.resize((size, size), Image.LANCZOS)
        target = RES_ROOT / f"mipmap-{density}" / "ic_launcher.png"
        out.save(target)
        print(f"saved {target}")
    print(f"saved {preview_path}")


if __name__ == "__main__":
    main()
