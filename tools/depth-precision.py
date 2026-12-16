"""깊이 값 분해능 표 (M5-3, 결정 0005의 reversed-Z 측정 예정).

거리 d에 있는 점의 D32_FLOAT 깊이 값을 float32로 구하고, 바로 옆 float32 값(한 ULP)이 가리키는 거리와의 차이를 낸다.
그 차이가 그 거리에서 깊이 버퍼가 구분할 수 있는 가장 작은 간격이다 (z-fighting은 두 면의 간격이 이보다 작을 때 생긴다).

- 원근 (카메라): [0, 1] near → 0 (결정 0005, PerspectiveFovLH(n, f))과 reversed-Z (PerspectiveFovLH(f, n)).
- 직교 (섀도우맵 캐스케이드): z = (view z - near) / (2r). 깊이가 선형이라 간격은 ULP(z) × 2r다.

사용
  python tools/depth-precision.py [--near 0.1] [--far 100] [--radii 3.37,7.70,16.81,47.29]
출력은 표 한 벌 (UTF-8 텍스트).
"""
import argparse
import math
import struct


def f32(x):
    return struct.unpack('<f', struct.pack('<f', x))[0]


def next_f32(x, direction):
    """x(float32) 다음의 float32 (direction +1 위, -1 아래)."""
    bits = struct.unpack('<I', struct.pack('<f', x))[0]
    if x == 0.0:
        bits = 1 if direction > 0 else 0x80000001
    elif (x > 0) == (direction > 0):
        bits += 1
    else:
        bits -= 1
    return struct.unpack('<f', struct.pack('<I', bits))[0]


def standard_depth(d, n, f):
    # PerspectiveFovLH: z_ndc = f / (f - n) × (1 - n / d)
    return f32(f / (f - n) * (1.0 - n / d))


def standard_distance(z, n, f):
    return n / (1.0 - z * (f - n) / f)


def reversed_depth(d, n, f):
    # near와 far를 바꿔 넣은 PerspectiveFovLH: z = n / (n - f) × (1 - f / d)
    return f32(n / (n - f) * (1.0 - f / d))


def reversed_distance(z, n, f):
    return f / (1.0 + z * (f - n) / n)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--near', type=float, default=0.1)
    parser.add_argument('--far', type=float, default=100.0)
    parser.add_argument('--radii', default='3.37,7.70,16.81,47.29')
    args = parser.parse_args()
    n, f = args.near, args.far

    print(f'# 원근 깊이 분해능 (D32_FLOAT, near {n} m, far {f} m). 간격 = 그 거리에서 깊이 값 한 ULP가 가리키는 거리 차이')
    print('distance_m | standard_z | standard_step_mm | reversed_z | reversed_step_mm | ratio')
    for d in (0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 20.0, 30.0, 40.0, 60.0, 100.0):
        zs = standard_depth(d, n, f)
        # 멀어지는 쪽 이웃 (standard는 z가 커지는 쪽, reversed는 작아지는 쪽)
        step_s = abs(standard_distance(next_f32(zs, +1), n, f) - standard_distance(zs, n, f)) if zs < 1.0 else float('nan')
        zr = reversed_depth(d, n, f)
        step_r = abs(reversed_distance(next_f32(zr, -1), n, f) - reversed_distance(zr, n, f)) if zr > 0.0 else float('nan')
        ratio = step_s / step_r if step_r > 0 else float('nan')
        print(f'{d:g} | {zs:.9f} | {step_s * 1000:.6g} | {zr:.9g} | {step_r * 1000:.6g} | {ratio:.4g}')

    print()
    print('# 직교 섀도우 깊이 분해능 (캐스케이드 반지름 r, 깊이 범위 2r). [0, 1] 표준과 reversed(1 - z)는 z = 0.5와 끝에서 다르다')
    print('radius_m | step_at_z0.25_um | step_at_z0.5_um | step_near_1_um | step_near_0_um')
    for r in (float(v) for v in args.radii.split(',')):
        span = 2.0 * r

        def step(z):
            zf = f32(z)
            return abs(next_f32(zf, +1) - zf) * span * 1e6

        print(f'{r:g} | {step(0.25):.4g} | {step(0.5):.4g} | {step(0.999):.4g} | {step(0.001):.4g}')


if __name__ == '__main__':
    main()
