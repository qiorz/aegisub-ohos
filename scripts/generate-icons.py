"""Regenerate Muke artwork with Python 3 and Pillow (tested with 12.3.0)."""
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[1]
MEDIA = ROOT / "entry/src/main/resources/base/media"
RELEASE = ROOT.parent / "muke-release"
SIZE, SCALE = 1024, 4
INK = "#083149"
IVORY = "#FFF9E9"
MINT = "#68F5D0"


def foreground():
    layer = Image.new("RGBA", (SIZE * SCALE,) * 2)
    draw = ImageDraw.Draw(layer)

    def scale(values):
        return tuple(v * SCALE for v in values)

    def pill(x, y, w, h, color, radius=None):
        radius = radius if radius is not None else min(w, h) // 2
        draw.rounded_rectangle(scale((x, y, x+w, y+h)), radius * SCALE, fill=color)

    def rounded_polygon(points, radius):
        vertices = [scale(p) for p in points]
        draw.polygon(vertices, fill=MINT)
        draw.line(vertices + vertices[:1], fill=MINT, width=2*radius*SCALE)
        for x, y in points:
            pill(x-radius, y-radius, 2*radius, 2*radius, MINT)

    # Play key shares the optical height of the two subtitle lines.
    rounded_polygon([(237, 361), (237, 525), (368, 443)], 30)
    for y, end in [(319, 822), (477, 771)]:
        pill(444, y, 165, 90, IVORY, 32)
        pill(713, y, end-713, 90, IVORY, 29)

    # The edit needle occupies negative space in both lines.
    pill(642, 277, 38, 461, MINT)
    rounded_polygon([(611, 248), (711, 248), (661, 306)], 15)
    for i in range(-6, 3):
        if i:
            height = 91 if i % 3 == 0 else 54
            pill(644 + 70*i, 738-height, 34, height, MINT)

    return layer.resize((SIZE, SIZE), Image.Resampling.LANCZOS)


def main():
    fg = foreground()
    bg = Image.new("RGB", fg.size, INK)
    icon = Image.composite(fg.convert("RGB"), bg, fg.getchannel("A"))
    RELEASE.mkdir(exist_ok=True)
    fg.save(MEDIA / "foreground.png")
    bg.save(MEDIA / "background.png")
    icon.save(ROOT / "AppScope/resources/base/media/app_icon.png")
    icon.save(RELEASE / "Muke-icon-1024.png")
    icon.resize((512, 512), Image.Resampling.LANCZOS).save(RELEASE / "Muke-icon-512.png")
    icon.resize((144, 144), Image.Resampling.LANCZOS).save(MEDIA / "startIcon.png")


if __name__ == "__main__":
    main()
