"""캡처 PNG 비교 (M5-1). 최대 채널 차이, 다른 픽셀 수, PSNR을 한 줄씩 쓴다.

M4까지 비교할 때마다 손으로 쓰던 PIL ImageChops.difference 비교를 도구로 고정한 것이다.
측정 기록 형식: docs/measurements/M4/2026-11-18_m4-4_sponza-capture_image-diff.txt

사용
  python tools/image-diff.py A.png B.png                  두 파일
  python tools/image-diff.py --dirs DIR_A DIR_B           두 폴더에서 이름이 같은 PNG끼리 (한쪽에만 있으면 오류)
  python tools/image-diff.py A.png B.png --diff out.png   차이 이미지(채널별 |A-B|, 밝기 x scale)를 쓴다
  --expect-identical                                      하나라도 다르면 종료 코드 1
  --label TEXT                                            줄 앞에 붙일 이름 (파일 둘일 때)

출력 줄: <이름> | max R,G,B | N pixels differ (P%) | PSNR X dB | WxH
알파는 비교하지 않는다 (back buffer 캡처의 알파는 1).
"""

import argparse
import math
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageStat


def compare(path_a: Path, path_b: Path, diff_path: Path | None = None, diff_scale: int = 16):
    a = Image.open(path_a).convert("RGB")
    b = Image.open(path_b).convert("RGB")
    if a.size != b.size:
        return None, f"size differs {a.size[0]}x{a.size[1]} vs {b.size[0]}x{b.size[1]}"
    diff = ImageChops.difference(a, b)
    extrema = diff.getextrema()  # 채널마다 (min, max)
    max_rgb = [e[1] for e in extrema]
    # 다른 픽셀: 어느 채널이든 0이 아닌 픽셀.
    r, g, bch = diff.split()
    any_channel = ImageChops.lighter(ImageChops.lighter(r, g), bch)
    differing = any_channel.point(lambda v: 255 if v else 0).histogram()[255]
    # PSNR (8비트, RGB 평균 제곱 오차).
    stat = ImageStat.Stat(diff)
    mse = sum(stat.sum2) / (3 * a.size[0] * a.size[1])
    psnr = math.inf if mse == 0 else 10.0 * math.log10(255.0 * 255.0 / mse)
    if diff_path is not None:
        diff.point(lambda v: min(255, v * diff_scale)).save(diff_path)
    return {
        "max": max_rgb,
        "differing": differing,
        "pixels": a.size[0] * a.size[1],
        "psnr": psnr,
        "size": a.size,
    }, None


def format_result(label: str, result) -> str:
    psnr = "inf" if math.isinf(result["psnr"]) else f"{result['psnr']:.2f}"
    percent = 100.0 * result["differing"] / result["pixels"]
    return (f"{label} | max {result['max'][0]},{result['max'][1]},{result['max'][2]} | {result['differing']} pixels differ "
            f"({percent:.4f}%) | PSNR {psnr} dB | {result['size'][0]}x{result['size'][1]}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("paths", nargs="*", type=Path)
    parser.add_argument("--dirs", nargs=2, type=Path, metavar=("DIR_A", "DIR_B"))
    parser.add_argument("--diff", type=Path, help="차이 이미지 경로 (파일 둘일 때)")
    parser.add_argument("--diff-scale", type=int, default=16)
    parser.add_argument("--expect-identical", action="store_true")
    parser.add_argument("--label", default=None)
    args = parser.parse_args()

    pairs = []
    if args.dirs:
        dir_a, dir_b = args.dirs
        names_a = {p.name for p in dir_a.glob("*.png")}
        names_b = {p.name for p in dir_b.glob("*.png")}
        missing = sorted(names_a ^ names_b)
        if missing:
            print(f"error: only on one side: {', '.join(missing)}", file=sys.stderr)
            return 2
        pairs = [(name, dir_a / name, dir_b / name) for name in sorted(names_a)]
    elif len(args.paths) == 2:
        pairs = [(args.label or f"{args.paths[0].name} vs {args.paths[1].name}", args.paths[0], args.paths[1])]
    else:
        parser.error("파일 둘 또는 --dirs DIR_A DIR_B")

    all_identical = True
    for label, a, b in pairs:
        result, error = compare(a, b, args.diff if len(pairs) == 1 else None, args.diff_scale)
        if error:
            print(f"{label} | {error}")
            all_identical = False
            continue
        print(format_result(label, result))
        all_identical = all_identical and result["differing"] == 0
    if args.expect_identical and not all_identical:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
