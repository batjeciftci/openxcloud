#!/usr/bin/env python3
"""Generate the webOS preview-build icons with a diagonal PREVIEW ribbon.

Preview icons are derived from the release icons in native-app/webos/app/ and written to
native-app/tools/preview/ so release builds never carry the badge. Requires Python 3,
Pillow and Liberation Sans Bold (the brand splash font; pass --font to override).

Usage: native-app/tools/render-preview-icon.py [--source-dir DIR] [--out-dir DIR] [--font FILE]
"""
import argparse
import math
import sys
from pathlib import Path

try:
    from PIL import Image, ImageChops, ImageDraw, ImageFont
except ImportError:
    sys.exit("Pillow is required: python3 -m pip install Pillow")

APP_DIR = Path(__file__).resolve().parent.parent
DEFAULT_SOURCE = APP_DIR / "webos" / "app"
DEFAULT_OUT = APP_DIR / "tools" / "preview"
ICONS = (("icon.png", 80), ("icon_large.png", 130))
FONT_CANDIDATES = (
    "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    "/usr/share/fonts/truetype/liberation2/LiberationSans-Bold.ttf",
    "/usr/share/fonts/TTF/LiberationSans-Bold.ttf",
    "/Library/Fonts/LiberationSans-Bold.ttf",
)
# Preview-only accent; release icons and the brand palette remain unchanged.
PREVIEW_BLUE = (22, 104, 240, 255)
PAPER = (244, 247, 251, 255)
SUPERSAMPLE = 4
BAND_WIDTH = 0.20
FONT_RATIO = 0.15


def find_font(override):
    if override:
        if not Path(override).is_file():
            sys.exit(f"Font not found: {override}")
        return override
    for candidate in FONT_CANDIDATES:
        if Path(candidate).is_file():
            return candidate
    sys.exit("Liberation Sans Bold not found; pass --font /path/to/LiberationSans-Bold.ttf")


def band_polygon(size, width):
    # Diagonal from the bottom-left corner to the right edge midpoint (slope -0.5).
    p0 = (-0.12 * size, 1.06 * size)
    p1 = (1.12 * size, 0.44 * size)
    dx, dy = p1[0] - p0[0], p1[1] - p0[1]
    length = math.hypot(dx, dy)
    nx, ny = -dy / length, dx / length
    half = width / 2
    return [
        (p0[0] + nx * half, p0[1] + ny * half),
        (p1[0] + nx * half, p1[1] + ny * half),
        (p1[0] - nx * half, p1[1] - ny * half),
        (p0[0] - nx * half, p0[1] - ny * half),
    ]


def render_icon(source, out, font_path, label):
    base = Image.open(source).convert("RGBA")
    size = base.width
    if base.height != size:
        sys.exit(f"Expected a square icon: {source} is {base.width}x{base.height}")
    if size != label:
        sys.exit(f"Expected {source} to be {label}px, got {size}px")

    canvas = size * SUPERSAMPLE
    layer = Image.new("RGBA", (canvas, canvas), (0, 0, 0, 0))
    draw = ImageDraw.Draw(layer)
    draw.polygon(band_polygon(canvas, canvas * BAND_WIDTH), fill=PREVIEW_BLUE)

    font = ImageFont.truetype(font_path, round(canvas * FONT_RATIO))
    text = "PREVIEW"
    bbox = draw.textbbox((0, 0), text, font=font)
    pad = round(canvas * 0.02)
    text_image = Image.new(
        "RGBA",
        (bbox[2] - bbox[0] + 2 * pad, bbox[3] - bbox[1] + 2 * pad),
        (0, 0, 0, 0),
    )
    ImageDraw.Draw(text_image).text(
        (pad - bbox[0], pad - bbox[1]), text, font=font, fill=PAPER
    )
    angle = math.degrees(math.atan2(0.5, 1.0))
    text_image = text_image.rotate(angle, resample=Image.BICUBIC, expand=True)
    layer.alpha_composite(
        text_image,
        (round(canvas / 2 - text_image.width / 2), round(canvas * 0.75 - text_image.height / 2)),
    )

    overlay = layer.resize((size, size), Image.LANCZOS)
    overlay.putalpha(ImageChops.multiply(overlay.getchannel("A"), base.getchannel("A")))
    out.parent.mkdir(parents=True, exist_ok=True)
    Image.alpha_composite(base, overlay).save(out, optimize=True)
    print(f"{out} ({size}x{size})")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", default=str(DEFAULT_SOURCE))
    parser.add_argument("--out-dir", default=str(DEFAULT_OUT))
    parser.add_argument("--font")
    args = parser.parse_args()
    source_dir = Path(args.source_dir)
    out_dir = Path(args.out_dir)
    font_path = find_font(args.font)
    for filename, size in ICONS:
        render_icon(source_dir / filename, out_dir / filename, font_path, size)


if __name__ == "__main__":
    main()
