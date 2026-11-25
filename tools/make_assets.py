#!/usr/bin/env python3
"""Generate MariOS_kirisame 640x480 RGB565 wallpapers:
  - bin/marisa.bg : default wallpaper from assets/marisa.jpg (Marisa Kirisame starry night)
  - bin/waifu2.bg : second wallpaper from assets/mascot.jpg
"""
from pathlib import Path
from PIL import Image, ImageDraw, ImageEnhance

W, H = 640, 480
ROOT = Path(__file__).resolve().parents[1]


def rgb888_to_rgb565_bytes(img: Image.Image) -> bytes:
    img = img.convert("RGB").resize((W, H), Image.Resampling.LANCZOS)
    px = img.tobytes()
    out = bytearray(W * H * 2)
    j = 0
    for i in range(0, len(px), 3):
        r = px[i] >> 3
        g = px[i + 1] >> 2
        b = px[i + 2] >> 3
        val = (r << 11) | (g << 5) | b
        out[j] = val & 0xFF
        out[j + 1] = (val >> 8) & 0xFF
        j += 2
    return bytes(out)


def build_wallpaper(src_path: Path, dst_path: Path, crop_bias: float, left_alpha: int, right_alpha: int) -> None:
    """Center-crop and resize a source image into a 640x480 RGB565 MariOS wallpaper.

    Applies a subtle color/contrast boost and a horizontal dark gradient scrim
    (darker on the left for readable shell text, clearer on the right for artwork)
    before saving raw little-endian RGB565 pixels for `vbe_load_wallpaper_from_fs`.
    """
    src = Image.open(src_path).convert("RGB")
    sw, sh = src.size
    target_ratio = W / H
    src_ratio = sw / sh
    if src_ratio > target_ratio:
        new_w = int(sh * target_ratio)
        left = min(sw - new_w, max(0, int((sw - new_w) * crop_bias)))
        src = src.crop((left, 0, left + new_w, sh))
    else:
        new_h = int(sw / target_ratio)
        top = (sh - new_h) // 2
        src = src.crop((0, top, sw, top + new_h))

    img = src.resize((W, H), Image.Resampling.LANCZOS)
    img = ImageEnhance.Color(img).enhance(1.10)
    img = ImageEnhance.Contrast(img).enhance(1.05)

    # Subtle dark scrim on left where shell commands appear; clear on right so artwork shines
    overlay = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    od = ImageDraw.Draw(overlay)
    for x in range(W):
        t = x / (W - 1)
        alpha = int(left_alpha + (right_alpha - left_alpha) * t)
        od.line([(x, 0), (x, H - 1)], fill=(6, 9, 20, alpha))

    comp = Image.alpha_composite(img.convert("RGBA"), overlay).convert("RGB")
    dst_path.write_bytes(rgb888_to_rgb565_bytes(comp))
    print(f"Generated {dst_path} ({dst_path.stat().st_size} bytes) from {src_path.name}")


def main() -> None:
    out_dir = ROOT / "bin"
    out_dir.mkdir(parents=True, exist_ok=True)

    marisa_src = ROOT / "assets" / "marisa.jpg"
    mascot_src = ROOT / "assets" / "mascot.jpg"
    if not marisa_src.is_file():
        raise SystemExit(f"Missing default Marisa wallpaper source: {marisa_src}")
    if not mascot_src.is_file():
        raise SystemExit(f"Missing second wallpaper source: {mascot_src}")

    # Default wallpaper (/marisa.bg): Marisa Kirisame starry night (already dark & atmospheric!)
    build_wallpaper(marisa_src, out_dir / "marisa.bg", crop_bias=0.48, left_alpha=115, right_alpha=45)
    # Second wallpaper (/waifu2.bg): assets/mascot.jpg
    build_wallpaper(mascot_src, out_dir / "waifu2.bg", crop_bias=0.62, left_alpha=165, right_alpha=88)


if __name__ == "__main__":
    main()
