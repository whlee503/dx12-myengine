"""TAA 화질 비교 (M5-4, 결정 0040, 0034의 R11G11B10F 누적). PIL만 쓴다.

기준은 같은 시점을 N배 해상도로 TAA 없이 찍어 N x N 상자로 줄인 슈퍼샘플 이미지다 (선형 빛에서 평균한 뒤 sRGB로 다시 인코딩).
화면 비율이 같으면 투영이 같으므로 줄인 기준의 픽셀 하나가 저해상도 픽셀 하나를 N x N 샘플로 덮는다.
톤매핑 뒤(back buffer) 값을 평균하므로 TAA(톤매핑 앞 HDR에서 섞는다)와 밝기 대비가 큰 가장자리에서 조금 다르다.

  python tools/taa-quality.py downsample <hi.png> <N> <out.png>
  python tools/taa-quality.py compare <reference.png> <test.png>...
      PSNR(8비트 sRGB), 평균 절대 오차, 채널별 평균 부호 오차(test - reference, 색 치우침), 4 단계 넘게 다른 픽셀 비율.
"""

import math
import sys

from PIL import Image


def srgb_to_linear(v):
    c = v / 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def linear_to_srgb8(x):
    x = min(max(x, 0.0), 1.0)
    c = x * 12.92 if x <= 0.0031308 else 1.055 * x ** (1.0 / 2.4) - 0.055
    return int(round(c * 255.0))


DECODE = [srgb_to_linear(v) for v in range(256)]


def downsample(src, factor, dst):
    image = Image.open(src).convert("RGB")
    w, h = image.size
    ow, oh = w // factor, h // factor
    px = image.load()
    out = Image.new("RGB", (ow, oh))
    opx = out.load()
    inv = 1.0 / (factor * factor)
    for oy in range(oh):
        for ox in range(ow):
            r = g = b = 0.0
            for dy in range(factor):
                for dx in range(factor):
                    p = px[ox * factor + dx, oy * factor + dy]
                    r += DECODE[p[0]]
                    g += DECODE[p[1]]
                    b += DECODE[p[2]]
            opx[ox, oy] = (linear_to_srgb8(r * inv), linear_to_srgb8(g * inv), linear_to_srgb8(b * inv))
    out.save(dst)
    print(f"{src} {w}x{h} -> {dst} {ow}x{oh} (box {factor}x{factor}, linear)")


def compare(reference, tests):
    ref = Image.open(reference).convert("RGB")
    rdata = list(getattr(ref, "get_flattened_data", ref.getdata)())
    for path in tests:
        test = Image.open(path).convert("RGB")
        if test.size != ref.size:
            print(f"{path}: size differs {test.size} vs {ref.size}")
            continue
        tdata = list(getattr(test, "get_flattened_data", test.getdata)())
        sq = 0.0
        ab = 0.0
        signed = [0.0, 0.0, 0.0]
        large = 0
        for t, r in zip(tdata, rdata):
            worst = 0
            for ch in range(3):
                e = t[ch] - r[ch]
                sq += e * e
                ab += abs(e)
                signed[ch] += e
                worst = max(worst, abs(e))
            if worst > 4:
                large += 1
        n = len(tdata)
        mse = sq / (3 * n)
        psnr = math.inf if mse == 0 else 10.0 * math.log10(255.0 * 255.0 / mse)
        print(f"{path} | PSNR {psnr:.2f} dB | mean abs {ab / (3 * n):.3f} | mean signed R {signed[0] / n:+.3f} G {signed[1] / n:+.3f} "
              f"B {signed[2] / n:+.3f} | >4 levels {100.0 * large / n:.2f} %")


def main():
    if len(sys.argv) == 5 and sys.argv[1] == "downsample":
        downsample(sys.argv[2], int(sys.argv[3]), sys.argv[4])
        return 0
    if len(sys.argv) >= 4 and sys.argv[1] == "compare":
        compare(sys.argv[2], sys.argv[3:])
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
