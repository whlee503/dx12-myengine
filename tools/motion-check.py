"""모션 벡터 확인 (M5-4, 결정 0039). --debug-view motion 캡처를 읽는다. PIL만 쓴다 (image-diff.py와 같다).

모션 벡터 보기의 인코딩 (shaders/TemporalAA.hlsl PSMotionView): back buffer 8비트 값 = 값 x 255,
  R = 0.5 + x 픽셀 / 32, G = 0.5 + y 픽셀 / 32 (+-16 px에서 포화, 한 단계 0.125 px), B = 모션이 정확히 0이면 255, 아니면 0.

  python tools/motion-check.py zero <motion.png>...
      정지 카메라: B가 255가 아닌 픽셀(모션이 정확히 0이 아닌 픽셀) 수. 하나라도 있으면 종료 코드 1.

  python tools/motion-check.py warp <frame N-1.png> <frame N.png> <frame N motion.png>
      재투영: 프레임 N의 픽셀마다 N-1 캡처를 (x, y) - 모션 위치에서 bilinear로 읽어 프레임 N과 비교한다.
      모션 없이(같은 자리) 비교한 값과 나란히 쓴다. 포화한 모션, 화면 밖으로 나가는 픽셀은 뺀다.
      카메라 경로(--camera-path)의 같은 실행 인자로 프레임만 바꿔 찍는다 (TAA 끔: jitter 없음).
"""

import math
import sys

from PIL import Image

RANGE_PX = 16.0


def decode(value):
    return (value / 255.0 - 0.5) * 2.0 * RANGE_PX


def zero_check(paths):
    failed = False
    for path in paths:
        image = Image.open(path).convert("RGB")
        r, g, b = image.split()
        nonzero = sum(count for level, count in enumerate(b.histogram()) if level != 255)
        rmin, rmax = r.getextrema()
        gmin, gmax = g.getextrema()
        max_x = max(abs(decode(rmin)), abs(decode(rmax)))
        max_y = max(abs(decode(gmin)), abs(decode(gmax)))
        print(f"{path}: {nonzero} pixels with non-zero motion of {image.size[0] * image.size[1]}, "
              f"max |decoded| x {max_x:.3f} px, y {max_y:.3f} px")
        failed = failed or nonzero != 0
    return 1 if failed else 0


def warp_check(previous_path, current_path, motion_path):
    previous = Image.open(previous_path).convert("RGB")
    current = Image.open(current_path).convert("RGB")
    motion = Image.open(motion_path).convert("RGB")
    w, h = current.size
    prev_px = previous.load()
    cur_px = current.load()
    mot_px = motion.load()
    compared = moving = saturated = 0
    sum_abs_warp = sum_sq_warp = sum_abs_same = sum_sq_same = 0.0
    lengths = []
    for y in range(h):
        for x in range(w):
            mr, mg, mb = mot_px[x, y]
            if mr in (0, 255) or mg in (0, 255):
                saturated += 1
                continue
            mx = decode(mr)
            my = decode(mg)
            sx = x - mx
            sy = y - my
            if sx < 0 or sy < 0 or sx > w - 1 or sy > h - 1:
                continue
            x0 = int(sx)
            y0 = int(sy)
            x1 = min(x0 + 1, w - 1)
            y1 = min(y0 + 1, h - 1)
            fx = sx - x0
            fy = sy - y0
            a = prev_px[x0, y0]
            b = prev_px[x1, y0]
            c = prev_px[x0, y1]
            d = prev_px[x1, y1]
            cur = cur_px[x, y]
            same = prev_px[x, y]
            for ch in range(3):
                top = a[ch] + (b[ch] - a[ch]) * fx
                bottom = c[ch] + (d[ch] - c[ch]) * fx
                value = top + (bottom - top) * fy
                e = value - cur[ch]
                sum_abs_warp += abs(e)
                sum_sq_warp += e * e
                e = same[ch] - cur[ch]
                sum_abs_same += abs(e)
                sum_sq_same += e * e
            compared += 1
            if mb != 255:
                moving += 1
            lengths.append(math.hypot(mx, my))
    lengths.sort()
    n = compared * 3

    def psnr(sum_sq):
        mse = sum_sq / n
        return math.inf if mse == 0 else 10.0 * math.log10(255.0 * 255.0 / mse)

    print(f"pixels compared {compared} of {w * h} ({100.0 * compared / (w * h):.2f} %), moving {moving}, saturated {saturated}, "
          f"median |motion| {lengths[len(lengths) // 2]:.3f} px, max {lengths[-1]:.3f} px")
    print(f"reprojected with motion: mean abs {sum_abs_warp / n:.3f}, PSNR {psnr(sum_sq_warp):.2f} dB")
    print(f"same pixel (no motion):  mean abs {sum_abs_same / n:.3f}, PSNR {psnr(sum_sq_same):.2f} dB")
    return 0


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "zero":
        return zero_check(sys.argv[2:])
    if len(sys.argv) == 5 and sys.argv[1] == "warp":
        return warp_check(sys.argv[2], sys.argv[3], sys.argv[4])
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
