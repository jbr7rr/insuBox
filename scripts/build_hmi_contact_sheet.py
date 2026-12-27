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

    # Group by prefix before first '_' when prefixes like A_ / C_ exist; otherwise flat grid.
    groups: dict[str, list[tuple[str, Image.Image]]] = {}
    for p in ppm_files:
        img = Image.open(p).convert("RGB")
        prefix, sep, rest = p.stem.partition("_")
        if sep and len(prefix) == 1 and prefix.isalpha():
            groups.setdefault(prefix, []).append((rest, img))
        else:
            groups.setdefault("Screens", []).append((p.stem, img))

    group_titles = {
        "A": "A   /   Wide trace",
        "B": "B   /   Samples",
        "C": "C   /   Violet samples",
        "D": "D   /   IOB below graph",
        "E": "E   /   IOB in status line",
        "F": "F   /   Samples with labels",
        "G": "G   /   Tall graph · 118 × 56",
        "H": "H   /   Wide graph · 190 × 38",
        "I": "I   /   Tall graph · 118 × 56",
        "J": "J   /   Wide graph · 190 × 38",
        "K": "K   /   BG left · 190 × 38",
    }

    title_font = load_font(28)
    label_font = load_font(20)

    first_img = next(iter(groups.values()))[0][1]
    w, h = first_img.size
    sw, sh = w * scale, h * scale

    pad = 24
    col_gap = 48
    header_h = 54
    label_h = 30
    cell_h = sh + label_h + pad

    group_keys = list(groups.keys())
    if set(group_keys) <= group_titles.keys() and cols >= 2:
        # Side-by-side comparison.
        max_rows = max(len(groups[k]) for k in group_keys)
        cols = min(cols, len(group_keys))
        sheet_w = pad * 2 + sw * cols + col_gap * (cols - 1)
        block_h = header_h + max_rows * cell_h
        sheet_h = pad * 2 + block_h * ((len(group_keys) + cols - 1) // cols)
        sheet = Image.new("RGB", (sheet_w, sheet_h), (20, 22, 28))
        draw = ImageDraw.Draw(sheet)

        colors = {"A": (50, 70, 110), "B": (45, 95, 78), "C": (88, 59, 135), "D": (79, 52, 113), "E": (88, 59, 135)}
        for idx, key in enumerate(group_keys):
            block, col_idx = divmod(idx, cols)
            top = pad + block * block_h
            x = pad + col_idx * (sw + col_gap)
            draw.rounded_rectangle([x, top, x + sw, top + 42], radius=6, fill=colors.get(key, (79, 52, 113)))
            draw.text((x + 14, top + 7), group_titles[key], font=title_font, fill=(255, 255, 255))

            for row_idx, (name, img) in enumerate(groups[key]):
                y = top + header_h + row_idx * cell_h
                pretty_name = name.lstrip("0123456789_").replace("_", " ")
                draw.text((x + 2, y + 2), pretty_name, font=label_font, fill=(220, 225, 235))
                zoomed = img.resize((sw, sh), Image.Resampling.NEAREST)
                draw.rectangle([x - 1, y + label_h - 1, x + sw, y + label_h + sh], outline=(90, 100, 120))
                sheet.paste(zoomed, (x, y + label_h))

        # Subtle vertical divider between candidates
        for col in range(1, cols):
            div_x = pad + (sw + col_gap) * col - col_gap // 2
            draw.line([(div_x, pad), (div_x, sheet_h - pad)], fill=(60, 66, 82), width=2)
    else:
        frames = [(p.stem, Image.open(p).convert("RGB")) for p in ppm_files]
        cell_w = sw + pad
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
    print(f"Wrote contact sheet to {output_path}")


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
