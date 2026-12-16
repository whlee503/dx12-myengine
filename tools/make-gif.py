"""프레임 PNG 폴더에서 README용 GIF를 만든다.

사용: python -I tools/make-gif.py <프레임 폴더> <출력 gif> [--width 800] [--colors 128] [--range 0-104,110-149]

프레임 파일 이름은 f0000.png, f0001.png ... 순서다. --range는 쓸 프레임 번호 구간(쉼표로 이어 붙인다).
"""
import argparse
import sys
from pathlib import Path

from PIL import Image


def parse_ranges(text):
    out = []
    for part in text.split(","):
        a, _, b = part.partition("-")
        out.extend(range(int(a), int(b or a) + 1))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("frames_dir")
    ap.add_argument("out")
    ap.add_argument("--width", type=int, default=800)
    ap.add_argument("--colors", type=int, default=128)
    ap.add_argument("--range", default="0-9999")
    ap.add_argument("--delay-ms", type=int, default=67)
    args = ap.parse_args()

    d = Path(args.frames_dir)
    imgs = []
    for k in parse_ranges(args.range):
        p = d / f"f{k:04d}.png"
        if not p.exists():
            continue
        im = Image.open(p).convert("RGB")
        h = round(im.height * args.width / im.width)
        imgs.append(im.resize((args.width, h), Image.LANCZOS))
    if not imgs:
        sys.exit("프레임이 없다")
    # 모든 프레임이 같은 팔레트를 쓰게 해서 크기를 줄인다 (프레임마다 팔레트를 두면 수 배로 커진다).
    step = max(1, len(imgs) // 12)
    sample = imgs[::step]
    mosaic = Image.new("RGB", (args.width, sample[0].height * len(sample)))
    for i, im in enumerate(sample):
        mosaic.paste(im, (0, i * im.height))
    base = mosaic.quantize(args.colors, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    pal = [im.quantize(palette=base, dither=Image.Dither.NONE) for im in imgs]
    pal[0].save(args.out, save_all=True, append_images=pal[1:], duration=args.delay_ms, loop=0, optimize=True)
    print(len(imgs), "frames,", Path(args.out).stat().st_size, "bytes")


if __name__ == "__main__":
    main()
