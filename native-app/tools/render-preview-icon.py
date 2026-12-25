#!/usr/bin/env python3
"""Generate preview-build brand assets with preview markers.

Preview assets are derived from the release assets in native-app/webos/app/ and written to
native-app/tools/preview/ so release builds never carry the badge. Icons and logo carry the
diagonal PREVIEW ribbon; splash matches Option 3 Frame 0 with a subtle Preview Blue wave-base
tint across the bottom ~12% of the centered white mark on pure #000000 OLED black. Requires
Python 3, Pillow and Liberation Sans Bold (the brand splash font; pass --font to override).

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


def ribbon_text_layer(canvas, font_path, ratio):
    font = ImageFont.truetype(font_path, round(canvas * ratio))
    text = "PREVIEW"
    probe = ImageDraw.Draw(Image.new("RGBA", (1, 1)))
    bbox = probe.textbbox((0, 0), text, font=font)
    pad = round(canvas * ratio * 0.12)
    text_image = Image.new(
        "RGBA",
        (bbox[2] - bbox[0] + 2 * pad, bbox[3] - bbox[1] + 2 * pad),
        (0, 0, 0, 0),
    )
    ImageDraw.Draw(text_image).text(
        (pad - bbox[0], pad - bbox[1]), text, font=font, fill=PAPER
    )
    angle = math.degrees(math.atan2(0.5, 1.0))
    return text_image.rotate(angle, resample=Image.BICUBIC, expand=True)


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
    text_image = ribbon_text_layer(canvas, font_path, FONT_RATIO)
    layer.alpha_composite(
        text_image,
        (round(canvas / 2 - text_image.width / 2), round(canvas * 0.75 - text_image.height / 2)),
    )

    overlay = layer.resize((size, size), Image.LANCZOS)
    overlay.putalpha(ImageChops.multiply(overlay.getchannel("A"), base.getchannel("A")))
    out.parent.mkdir(parents=True, exist_ok=True)
    Image.alpha_composite(base, overlay).save(out, optimize=True)
    print(f"{out} ({size}x{size})")


def render_logo(source, out, font_path):
    base = Image.open(source).convert("RGBA")
    size = base.width
    if base.height != size:
        sys.exit(f"Expected a square logo: {source} is {base.width}x{base.height}")

    # Match the monochrome in-app brand mark: only the PREVIEW ribbon carries colour.
    monochrome = Image.new("RGBA", base.size, (255, 255, 255, 255))
    monochrome.putalpha(base.getchannel("A"))
    base = monochrome

    canvas = size * SUPERSAMPLE
    layer = Image.new("RGBA", (canvas, canvas), (0, 0, 0, 0))
    draw = ImageDraw.Draw(layer)
    draw.polygon(band_polygon(canvas, canvas * BAND_WIDTH), fill=PREVIEW_BLUE)
    text_image = ribbon_text_layer(canvas, font_path, FONT_RATIO)
    layer.alpha_composite(
        text_image,
        (round(canvas / 2 - text_image.width / 2), round(canvas * 0.75 - text_image.height / 2)),
    )

    overlay = layer.resize((size, size), Image.LANCZOS)
    out.parent.mkdir(parents=True, exist_ok=True)
    Image.alpha_composite(base, overlay).save(out, optimize=True)
    print(f"{out} ({size}x{size})")


def render_splash(source, out, font_path):
    del font_path
    original = Image.open(source)
    output_mode = original.mode
    base = original.convert("RGB")
    width, height = base.size

    # Option 3 Frame-0 cue: tint the bottom ~12% of the visible mark span (y=184..202 in 256px
    # mark space, placed at translate(768, 356) scale(1.50) on 1920x1080) with Preview Blue.
    scale_x = width / 1920.0
    scale_y = height / 1080.0
    mark_x0 = 768.0 * scale_x
    mark_y0 = 356.0 * scale_y
    mark_w = 384.0 * scale_x
    mark_scale_y = 1.50 * scale_y
    y_crest_base = mark_y0 + 184.0 * mark_scale_y
    y_bottom = mark_y0 + 204.0 * mark_scale_y
    wave_amp = 3.0 * scale_y
    feather = max(1.0, 2.0 * scale_y)

    blue_r, blue_g, blue_b = PREVIEW_BLUE[0] / 255.0, PREVIEW_BLUE[1] / 255.0, PREVIEW_BLUE[2] / 255.0
    px = base.load()
    y_start = max(0, int(math.floor(y_crest_base - wave_amp - feather)))
    y_end = min(height, int(math.ceil(y_bottom + feather)))
    x_start = max(0, int(math.floor(mark_x0)))
    x_end = min(width, int(math.ceil(mark_x0 + mark_w)))

    for y in range(y_start, y_end):
        for x in range(x_start, x_end):
            r, g, b = px[x, y]
            if r == 0 and g == 0 and b == 0:
                continue
            u = (x - mark_x0) / max(1.0, mark_w)
            crest_y = y_crest_base - math.sin(u * math.pi * 2.0) * wave_amp
            t = (y - crest_y) / feather
            if t <= 0.0:
                continue
            mix = 1.0 if t >= 1.0 else t
            tr = r * blue_r
            tg = g * blue_g
            tb = b * blue_b
            px[x, y] = (
                round(r + (tr - r) * mix),
                round(g + (tg - g) * mix),
                round(b + (tb - b) * mix),
            )

    result = base if output_mode == "RGB" else base.convert(output_mode)
    out.parent.mkdir(parents=True, exist_ok=True)
    result.save(out, optimize=True)
    print(f"{out} ({width}x{height})")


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
    render_logo(source_dir / "logo.png", out_dir / "logo.png", font_path)
    render_splash(source_dir / "splash.png", out_dir / "splash.png", font_path)


if __name__ == "__main__":
    main()
