#!/usr/bin/env python3
"""Stitch raw 284x76 PPM frames from native_sim HMI VFB tests into a labelled PNG contact sheet."""

import argparse
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont


def load_font(size: int) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    for path in (
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/noto/NotoSans-Bold.ttf",
    ):
        if Path(path).exists():
            return ImageFont.truetype(path, size)
    return ImageFont.load_default(size=size)


def build_contact_sheet(input_dir: Path, output_path: Path, scale: int = 3, cols: int = 2) -> None:
    ppm_files = sorted(input_dir.glob("*.ppm"))
    if not ppm_files:
        raise SystemExit(f"No .ppm files found in {input_dir}")

    frames = [(p.stem, Image.open(p).convert("RGB")) for p in ppm_files]
    label_font = load_font(20)

    w, h = frames[0][1].size
    sw, sh = w * scale, h * scale

    pad = 24
    label_h = 30
    cell_w = sw + pad
    cell_h = sh + label_h + pad

    rows = (len(frames) + cols - 1) // cols
    sheet_w = cols * cell_w + pad
    sheet_h = rows * cell_h + pad

    sheet = Image.new("RGB", (sheet_w, sheet_h), (20, 22, 28))
    draw = ImageDraw.Draw(sheet)

    for idx, (name, img) in enumerate(frames):
        row = idx // cols
        col = idx % cols
        x = pad + col * cell_w
        y = pad + row * cell_h
        draw.text((x + 2, y + 2), name.replace("_", " "), font=label_font, fill=(220, 225, 235))
        zoomed = img.resize((sw, sh), Image.Resampling.NEAREST)
        draw.rectangle([x - 1, y + label_h - 1, x + sw, y + label_h + sh], outline=(90, 100, 120))
        sheet.paste(zoomed, (x, y + label_h))

    output_path.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(output_path)
    print(f"Wrote contact sheet ({len(frames)} screens) to {output_path}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input-dir", type=Path, default=Path("/tmp/insubox_hmi_vfb"))
    parser.add_argument("--output", type=Path, default=Path("/tmp/insubox_hmi_vfb/contact_sheet.png"))
    parser.add_argument("--scale", type=int, default=3)
    parser.add_argument("--cols", type=int, default=2)
    args = parser.parse_args()
    build_contact_sheet(args.input_dir, args.output, args.scale, args.cols)


if __name__ == "__main__":
    main()
