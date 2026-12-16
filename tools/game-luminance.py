"""게임 캡처의 휘도 (M11-3, 결정 0087): 캐릭터 픽셀 평균과 화면 전체 평균.

캐릭터 픽셀 마스크는 같은 프레임을 캐릭터가 있을 때(--mask-with)와 없을 때(--mask-without, myengine_game --hide-character)
캡처해 다른 픽셀로 고른다. 두 캡처는 해를 아래에서 쏘아(--light-direction 0,1,0) 캐릭터 그림자가 생기지 않게 찍는다
(그림자가 있으면 바닥 픽셀이 마스크에 들어간다). 마스크는 조명과 상관없으므로 조명 값별 캡처에 같이 쓴다.

휘도는 sRGB 8비트를 선형으로 풀어 Rec.709 Y(0~1)로 잰다. 8비트 luma(감마 그대로, 0~255)도 같이 낸다.

사용
  python tools/game-luminance.py --mask-with W.png --mask-without WO.png [--threshold 6] A.png B.png ...
출력 줄: <이름> | character Y mean, luma mean, N px | screen Y mean, luma mean
"""

import argparse
import sys
from pathlib import Path

from PIL import Image


def srgb_to_linear_table():
    table = []
    for v in range(256):
        c = v / 255.0
        table.append(c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4)
    return table


LINEAR = srgb_to_linear_table()


def load(path: Path):
    image = Image.open(path).convert("RGB")
    return image.size, list(image.getdata())


def build_mask(with_path: Path, without_path: Path, threshold: int):
    size_a, a = load(with_path)
    size_b, b = load(without_path)
    if size_a != size_b:
        sys.exit(f"mask size differs: {size_a} vs {size_b}")
    mask = [max(abs(p[0] - q[0]), abs(p[1] - q[1]), abs(p[2] - q[2])) > threshold for p, q in zip(a, b)]
    return size_a, mask


def measure(pixels, mask):
    char_y = char_luma = screen_y = screen_luma = 0.0
    count = 0
    for p, m in zip(pixels, mask):
        y = 0.2126 * LINEAR[p[0]] + 0.7152 * LINEAR[p[1]] + 0.0722 * LINEAR[p[2]]
        luma = 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]
        screen_y += y
        screen_luma += luma
        if m:
            char_y += y
            char_luma += luma
            count += 1
    n = len(pixels)
    return (char_y / count if count else 0.0, char_luma / count if count else 0.0, count, screen_y / n, screen_luma / n)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mask-with", type=Path, required=True)
    parser.add_argument("--mask-without", type=Path, required=True)
    parser.add_argument("--threshold", type=int, default=6)
    parser.add_argument("images", type=Path, nargs="+")
    args = parser.parse_args()
    size, mask = build_mask(args.mask_with, args.mask_without, args.threshold)
    print(f"mask {args.mask_with.name}: {sum(mask)} px of {size[0]}x{size[1]} (threshold {args.threshold})")
    for path in args.images:
        image_size, pixels = load(path)
        if image_size != size:
            print(f"{path.name} | size differs {image_size}")
            continue
        cy, cl, count, sy, sl = measure(pixels, mask)
        print(f"{path.stem} | character Y {cy:.4f}, luma {cl:.1f}, {count} px | screen Y {sy:.4f}, luma {sl:.1f}")


if __name__ == "__main__":
    main()
