"""반사 디노이즈 화질 (M6-5, 결정 0047). PIL만 쓴다 (numpy 없이 'F' 이미지와 ImageMath).

캡처(back buffer, sRGB 8비트)를 읽는다. 영역은 아래 절반 (Sponza 바닥, M6-4 품질 측정과 같다).

  python tools/denoise-quality.py hf <png>...
      고주파 = 휘도(PIL 'L')의 |이미지 - 3x3 상자 흐림| 평균 (0~255, 아래 절반). M6-4(0046)의 지표와 같다.
      노이즈·에일리어싱이 늘면 커진다.

  python tools/denoise-quality.py average <out.png> <png>...
      선형 빛에서 평균한 뒤 sRGB로 다시 쓴다. 정지 카메라에서 프레임 번호만 바꿔 찍은 노이즈 입력(디노이즈 끔)을
      평균하면 수렴한 기준이 된다 (표본 N장이면 남은 노이즈 표준편차가 1/sqrt(N)).

  python tools/denoise-quality.py compare <reference.png> <test.png>...
      아래 절반에서 선형 빛 RMSE와 PSNR(선형 0~1, 최대 1), sRGB 8비트 평균 절대 오차, 평균 밝기 차(test - reference, 선형 %).
      --floor <normal.png>를 앞에 주면 아래 절반 대신 바닥(노멀 보기 --debug-view normal에서 위를 향한 픽셀, G >= 240)만 본다.
      디노이즈 입력은 톤매핑 앞 HDR이라 기준을 캡처 평균(톤매핑 뒤 평균)으로 만들면 Jensen 차이(평균 밝기 +6~10 %)가 생긴다.
      기준은 디노이즈 temporal, clamp off, history 64로 64프레임째를 찍은 것(HDR에서 균일 평균)을 쓴다.
      --floor 뒤에 --near <without.png> <T> <R>을 주면 (M10-3) 바닥 중 움직이는 물체의 반사 근처만 본다: 기준과 그 물체를 뺀 기준
      (without)의 sRGB 8비트 휘도 차가 T 넘는 픽셀을 R 픽셀 넓힌 영역 ∩ 바닥. 물체가 지나간 자리(꼬리)가 R 안에 들어오게 잡는다.
"""

import math
import sys

from PIL import Image, ImageChops, ImageFilter, ImageMath, ImageStat


def srgb_to_linear(v):
    c = v / 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def linear_to_srgb8(x):
    x = min(max(x, 0.0), 1.0)
    c = x * 12.92 if x <= 0.0031308 else 1.055 * x ** (1.0 / 2.4) - 0.055
    return int(round(c * 255.0))


DECODE = [srgb_to_linear(v) for v in range(256)]


def bottom_half(image):
    w, h = image.size
    return image.crop((0, h // 2, w, h))


def linear_channels(image):
    # 'L' → 'F' 표 변환 (256개 값).
    return [band.point(DECODE, "F") for band in image.convert("RGB").split()]


def float_mean(image):
    # ImageStat은 'F' 이미지를 8비트 히스토그램으로 보므로 쓰지 않는다. BOX 축소(1x1)가 평균이다.
    return image.resize((1, 1), Image.BOX).getpixel((0, 0))


def high_frequency(path):
    luma = bottom_half(Image.open(path).convert("RGB")).convert("L")
    blur = luma.filter(ImageFilter.BoxBlur(1))
    return ImageStat.Stat(ImageChops.difference(luma, blur)).mean[0]


def average(out_path, paths):
    sums = None
    for path in paths:
        channels = linear_channels(Image.open(path))
        if sums is None:
            sums = channels
        else:
            sums = [ImageMath.lambda_eval(lambda a: a["x"] + a["y"], x=s, y=c) for s, c in zip(sums, channels)]
    n = float(len(paths))
    # 선형 → sRGB 8비트: 'F'에는 표 변환이 없으므로 4096단으로 양자화한 뒤 'I' 표로 바꾼다.
    steps = 4096
    encode = [linear_to_srgb8(i / (steps - 1)) for i in range(steps)]
    bands = []
    for s in sums:
        q = ImageMath.lambda_eval(lambda a: (a["x"] * (float(steps - 1) / n) + 0.5), x=s).convert("I")
        q = ImageMath.lambda_eval(lambda a: a["min"](a["max"](a["x"], 0), steps - 1), x=q)
        values = q.get_flattened_data() if hasattr(q, "get_flattened_data") else q.getdata()
        band = Image.new("L", s.size)
        band.putdata([encode[int(v)] for v in values])
        bands.append(band)
    Image.merge("RGB", bands).save(out_path)
    print(f"average of {len(paths)} -> {out_path}")


def floor_mask(normal_path):
    # 노멀 보기의 G(위쪽 성분)가 큰 픽셀. 1/0 'F' 마스크와 비율.
    g = Image.open(normal_path).convert("RGB").split()[1]
    mask = g.point([1.0 if v >= 240 else 0.0 for v in range(256)], "F")
    return mask, float_mean(mask)


def near_mask(reference_path, without_path, threshold, radius):
    # 기준과 물체를 뺀 기준의 휘도 차 > threshold, MaxFilter로 radius만큼 넓힌다 (3x3을 radius번, 맨해튼이 아닌 체비쇼프 거리).
    ref = Image.open(reference_path).convert("L")
    without = Image.open(without_path).convert("L")
    near = ImageChops.difference(ref, without).point([255 if v > threshold else 0 for v in range(256)], "L")
    for _ in range(radius):
        near = near.filter(ImageFilter.MaxFilter(3))
    return near.point([1.0 if v else 0.0 for v in range(256)], "F")


def compare(reference_path, test_paths, mask_path=None, near=None):
    if mask_path is None:
        ref_image = bottom_half(Image.open(reference_path).convert("RGB"))
        mask, coverage = None, 1.0
    else:
        ref_image = Image.open(reference_path).convert("RGB")
        mask, coverage = floor_mask(mask_path)
        if near is not None:
            mask = ImageMath.lambda_eval(lambda a: a["x"] * a["y"], x=mask, y=near_mask(reference_path, *near))
            coverage = float_mean(mask)
    crop = (lambda im: im) if mask is not None else bottom_half

    def masked_mean(image):
        if mask is None:
            return float_mean(image)
        return float_mean(ImageMath.lambda_eval(lambda a: a["x"] * a["m"], x=image, m=mask)) / max(coverage, 1e-9)

    ref = linear_channels(ref_image)
    count = int(round(ref_image.size[0] * ref_image.size[1] * coverage))
    ref_mean = sum(masked_mean(c) for c in ref) / 3.0
    for path in test_paths:
        test_image = crop(Image.open(path).convert("RGB"))
        test = linear_channels(test_image)
        squared = 0.0
        signed = 0.0
        for r, t in zip(ref, test):
            d = ImageMath.lambda_eval(lambda a: a["x"] - a["y"], x=t, y=r)
            signed += masked_mean(d)
            sq = ImageMath.lambda_eval(lambda a: a["x"] * a["x"], x=d)
            squared += masked_mean(sq)
        mse = squared / 3.0
        rmse = math.sqrt(mse)
        psnr = float("inf") if mse == 0.0 else 10.0 * math.log10(1.0 / mse)
        if mask is None:
            mae8 = sum(ImageStat.Stat(ImageChops.difference(ref_image, test_image)).mean) / 3.0
        else:
            mae8 = sum(masked_mean(c.point(lambda v: v, "F")) for c in ImageChops.difference(ref_image, test_image).split()) / 3.0
        bias = 100.0 * (signed / 3.0) / ref_mean if ref_mean > 0.0 else 0.0
        print(f"{path} | linear RMSE {rmse:.5f} | PSNR {psnr:.2f} dB | MAE8 {mae8:.3f} | bias {bias:+.2f} % | {count} px")


def main(argv):
    if len(argv) >= 2 and argv[0] == "hf":
        for path in argv[1:]:
            print(f"{path} | HF {high_frequency(path):.3f}")
        return 0
    if len(argv) >= 3 and argv[0] == "average":
        average(argv[1], argv[2:])
        return 0
    if len(argv) >= 9 and argv[0] == "compare" and argv[1] == "--floor" and argv[3] == "--near":
        compare(argv[7], argv[8:], argv[2], (argv[4], int(argv[5]), int(argv[6])))
        return 0
    if len(argv) >= 5 and argv[0] == "compare" and argv[1] == "--floor":
        compare(argv[3], argv[4:], argv[2])
        return 0
    if len(argv) >= 3 and argv[0] == "compare":
        compare(argv[1], argv[2:])
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
