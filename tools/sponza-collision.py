"""Sponza 1층 충돌 상자를 glTF 정점에서 뽑고, 상자마다 메시 대비 근사 오차를 잰다 (M11-1, 결정 0082).

게임은 실행 중에 glTF를 읽지 않는다 (결정 0077: 시뮬레이션은 에셋을 읽지 않는다). 이 도구가 낸 C++ 표를
src/Game/SponzaLevel.cpp에 옮기고, 오차 표를 docs/measurements/M11/에 남긴다.

    python -I tools/sponza-collision.py <Sponza.gltf> [--octagon one|cross] [--out FILE]

방법 (Python 표준 라이브러리만, numpy 없음. 약 30초):
- 좌표: 엔진 좌표 = (x, y, -z) x 0.008 m (로더가 glTF z를 뒤집는다, Asset/CoordinateConversion.h).
- 삼각형마다 두 변을 따라 STEP(0.025 m) 간격으로 (u, v) 표본(u + v <= 1)을 찍는다.
- 물체: GROUPS의 primitive 묶음에서 "발자국 띠" 안의 표본을 0.05 m 칸에 찍고, 이웃(8방향) 칸끼리 이은 덩어리 하나가 상자 하나다.
  상자의 xz는 덩어리 표본의 범위다. 한 상자의 오차가 0.15 m를 넘으면 x나 z로 잘라 상자 둘로 나눠 보고, 최대 오차가 반 아래로
  줄거나 0.1 m 넘게 줄면 나눈다. 팔각 받침은 십자 상자 둘이다 (--octagon one이면 하나). 걸레받이 안쪽 면보다 나오지 않는 것은 벽 상자에 든다. y는 바닥 윗면(-0.02)부터 덩어리의 가장 높은 곳까지 (떠 있는 물체는 가장 낮은 곳부터).
  발자국 띠는 걷는 높이(0.03 ~ 1.3 m)가 기본이다: 그 위의 주두, 아치, 벽 받침(y 1.4 이상)은 충돌 상자가 아니다.
- 오차 (상자마다, 그 상자가 맡은 높이(상자 y 범위와 0.03 ~ 2.4 m의 겹침) 안의 표본으로, xz 투영):
  * 메시가 상자 밖으로: 상자 밖에 있는 표본의 상자까지 최대 거리. 캐릭터가 보이는 메시에 이만큼 파고든다.
  * 상자가 메시 밖으로: 상자 옆면(벽 속에 든 면 제외)을 0.025 m 간격으로 짚은 점에서 가장 가까운 표본까지 최대 거리.
    캐릭터가 보이지 않는 면에 이만큼 먼저 막힌다 (둥근 기둥의 모서리, 팔각 받침의 잘린 모서리).
"""

import argparse
import json
import math
import struct
import sys
from collections import defaultdict, deque

SCALE = 0.008
STEP = 0.025
CELL = 0.05
FLOOR_TOP = -0.02
BAND = (0.03, 2.4)                    # 캐릭터가 닿는 높이 (0.7배 키 1.26 m + 점프 1.1 m 남짓)
WALK = (0.03, 1.3)                    # 걷는 높이 (발자국 띠 기본)
HALL = (-11.43, 10.42, -4.59, 5.15)   # 1층 홀 안쪽 면 (벽)
SKIRT = (-11.39, 10.38, -4.56, 5.11)  # 걸레받이 안쪽 면: 벽 상자를 여기에 맞춘다 (0055: 턱을 넘지 못함)
WALL_TOP = 12.0                       # 바깥 벽 상자 꼭대기 (카메라 막이를 겸함: 중정 위는 하늘)
THICK = 1.0                           # 바닥·벽 두께
SPLIT_ABOVE = 0.15                    # 한 상자의 오차가 이보다 크면 둘로 나눠 본다 (m)

# (이름, 종류, primitive 목록, 발자국 띠, 떠 있음, 꼭대기 고정값). 종류는 C++ LevelBoxKind 이름.
GROUPS = [
    ("door", "Wall", [38, 42], WALK, False, 2.31),                       # 문틀 (-Z 벽, +Z 벽, 걸레받이보다 6 cm 나옴)
    ("column", "Block", [7, 47], (0.03, 1.49), False, None),             # 기둥 (주두 아래 몸통)
    ("curtain", "Block", list(range(63, 73)), BAND, False, None),        # 커튼 (주름 전체)
    ("pot", "Block", [1, 2] + list(range(81, 95)), (0.03, 0.6), False, None),  # 화분 + 식물
    ("ornament", "Block", [73, 74, 75, 76, 77, 78, 79, 80], BAND, True, None),  # 기둥 앞 장식 (떠 있음)
    ("octagon", "Block", [95], (0.03, 1.1), False, None),                # 모서리 팔각 받침
    ("lion", "Block", [96, 98], BAND, True, None),                       # 끝 벽 사자 머리 (떠 있음)
    ("relief", "Block", [97, 99], BAND, True, None),                     # 끝 벽 부조 (떠 있음)
]


def load(path):
    path = path.replace('\\', '/')
    base = path.rsplit('/', 1)[0]
    gltf = json.load(open(path, encoding='utf-8'))
    buffers = [open(base + '/' + b['uri'], 'rb').read() for b in gltf['buffers']]

    def accessor(index):
        a = gltf['accessors'][index]
        view = gltf['bufferViews'][a['bufferView']]
        data = buffers[view['buffer']]
        offset = view.get('byteOffset', 0) + a.get('byteOffset', 0)
        comp = {5126: 'f', 5123: 'H', 5125: 'I', 5121: 'B'}[a['componentType']]
        n = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4}[a['type']]
        stride = view.get('byteStride', struct.calcsize(comp) * n)
        fmt = '<' + comp * n
        return [struct.unpack_from(fmt, data, offset + k * stride) for k in range(a['count'])]

    return gltf, accessor


def sample_primitive(gltf, accessor, prim_index):
    """primitive의 삼각형 표본 (엔진 좌표). 홀 둘레 0.4 m 안, y -0.1 ~ 3.0만."""
    prim = gltf['meshes'][0]['primitives'][prim_index]
    verts = [(x * SCALE, y * SCALE, -z * SCALE) for x, y, z in accessor(prim['attributes']['POSITION'])]
    idx = [i[0] for i in accessor(prim['indices'])]
    out = []
    for t in range(0, len(idx), 3):
        a, b, c = verts[idx[t]], verts[idx[t + 1]], verts[idx[t + 2]]
        lo = [min(a[k], b[k], c[k]) for k in range(3)]
        hi = [max(a[k], b[k], c[k]) for k in range(3)]
        if hi[1] < -0.1 or lo[1] > 3.0 or hi[0] < HALL[0] - 0.4 or lo[0] > HALL[1] + 0.4 or hi[2] < HALL[2] - 0.4 or lo[2] > HALL[3] + 0.4:
            continue
        e1 = [b[k] - a[k] for k in range(3)]
        e2 = [c[k] - a[k] for k in range(3)]
        n1 = max(1, int(math.sqrt(sum(x * x for x in e1)) / STEP) + 1)
        n2 = max(1, int(math.sqrt(sum(x * x for x in e2)) / STEP) + 1)
        for i in range(n1 + 1):
            u = i / n1
            for j in range(n2 + 1):
                w = j / n2
                if u + w > 1.0 + 1e-9:
                    break
                out.append((a[0] + e1[0] * u + e2[0] * w, a[1] + e1[1] * u + e2[1] * w, a[2] + e1[2] * u + e2[2] * w))
    return out


def components(points):
    """0.05 m 칸, 8방향 이웃으로 이은 덩어리. 덩어리마다 칸 집합."""
    cells = set((math.floor(p[0] / CELL), math.floor(p[2] / CELL)) for p in points)
    seen = set()
    result = []
    for start in sorted(cells):
        if start in seen:
            continue
        queue = deque([start])
        seen.add(start)
        members = set()
        while queue:
            c = queue.popleft()
            members.add(c)
            for dx in (-1, 0, 1):
                for dz in (-1, 0, 1):
                    n = (c[0] + dx, c[1] + dz)
                    if n in cells and n not in seen:
                        seen.add(n)
                        queue.append(n)
        result.append(members)
    return result


def in_cells(p, cells):
    return (math.floor(p[0] / CELL), math.floor(p[2] / CELL)) in cells


class Grid:
    """xz 최근접 표본 찾기 (0.1 m 칸 해시)."""

    def __init__(self, points, size=0.1):
        self.size = size
        self.cells = defaultdict(list)
        for p in points:
            self.cells[(math.floor(p[0] / size), math.floor(p[2] / size))].append((p[0], p[2]))

    def nearest(self, x, z, limit=1.0):
        best = limit
        cx, cz = math.floor(x / self.size), math.floor(z / self.size)
        for ring in range(int(limit / self.size) + 2):
            if (ring - 1) * self.size > best:
                break
            for dx in range(-ring, ring + 1):
                for dz in range(-ring, ring + 1):
                    if max(abs(dx), abs(dz)) != ring:
                        continue
                    for px, pz in self.cells.get((cx + dx, cz + dz), ()):
                        best = min(best, math.hypot(px - x, pz - z))
        return best


def xz_distance(box, p):
    (x0, _, z0), (x1, _, z1) = box
    return math.hypot(max(x0 - p[0], 0.0, p[0] - x1), max(z0 - p[2], 0.0, p[2] - z1))


def inside_xz(box, x, z):
    return box[0][0] < x < box[1][0] and box[0][2] < z < box[1][2]


def perimeter(box):
    """상자 옆면 둘레 점 (벽 속에 든 면은 뺀다: 보이지 않는다)."""
    (x0, _, z0), (x1, _, z1) = box
    edges = []
    if x0 > SKIRT[0] - 0.01:
        edges.append(((x0, z0), (x0, z1)))
    if x1 < SKIRT[1] + 0.01:
        edges.append(((x1, z0), (x1, z1)))
    if z0 > SKIRT[2] - 0.01:
        edges.append(((x0, z0), (x1, z0)))
    if z1 < SKIRT[3] + 0.01:
        edges.append(((x0, z1), (x1, z1)))
    for (ax, az), (bx, bz) in edges:
        n = max(1, int(math.hypot(bx - ax, bz - az) / STEP))
        for i in range(n + 1):
            t = i / n
            yield ax + (bx - ax) * t, az + (bz - az) * t


def errors(parts, points):
    """parts(상자 하나 또는 십자 둘)와 덩어리 표본의 (메시가 밖으로, 상자가 밖으로)."""
    lo = min(b[0][1] for b in parts)
    hi = max(b[1][1] for b in parts)
    band = [p for p in points if max(lo, BAND[0]) <= p[1] <= min(hi, BAND[1])]
    mesh_out = max((min(xz_distance(b, p) for b in parts) for p in band), default=0.0)
    grid = Grid(band)
    box_out = 0.0
    for b in parts:
        for x, z in perimeter(b):
            if any(inside_xz(o, x, z) for o in parts if o is not b):
                continue  # 십자 안쪽 모서리: 다른 상자 안이라 보이지 않는다
            box_out = max(box_out, grid.nearest(x, z))
    return mesh_out, box_out


def extend_into_walls(lo, hi):
    """벽에 붙은 것은 벽 속까지 늘린다 (벽과 겹쳐 이음매가 없게)."""
    if lo[0] <= SKIRT[0] + 0.05:
        lo[0] = SKIRT[0] - 0.1
    if hi[0] >= SKIRT[1] - 0.05:
        hi[0] = SKIRT[1] + 0.1
    if lo[2] <= SKIRT[2] + 0.05:
        lo[2] = SKIRT[2] - 0.1
    if hi[2] >= SKIRT[3] - 0.05:
        hi[2] = SKIRT[3] + 0.1


def octagon_cross(points, ymin, top):
    """팔각 받침을 십자 상자 둘로. 짧은 쪽 반폭을 0.01 m 간격으로 바꿔 (메시가 밖으로, 상자가 밖으로)의 최대가 가장 작은 것."""
    xs = [p[0] for p in points]
    zs = [p[2] for p in points]
    x0, x1, z0, z1 = min(xs), max(xs), min(zs), max(zs)
    cx, cz = (x0 + x1) / 2, (z0 + z1) / 2
    best = None
    for w100 in range(10, 61):
        w = w100 / 100.0
        parts = (([x0, ymin, cz - w], [x1, top, cz + w]), ([cx - w, ymin, z0], [cx + w, top, z1]))
        e = errors(parts, points)
        if best is None or max(e) < max(best[1]):
            best = (parts, e)
    return best[0]


def best_split(points, ymin, top):
    """상자 둘로 나누기: x 또는 z의 자르는 자리(0.025 m 간격)마다 양쪽 표본의 범위로 상자를 만들고 오차 최대가 가장 작은 것."""
    best = None
    for axis in (0, 2):
        values = sorted(p[axis] for p in points)
        lo, hi = values[0], values[-1]
        n = int((hi - lo) / STEP)
        for i in range(2, n - 1):
            cut = lo + i * STEP
            sides = ([p for p in points if p[axis] < cut], [p for p in points if p[axis] >= cut])
            if min(len(s) for s in sides) < 8:
                continue
            parts = tuple(([min(q[0] for q in s), ymin, min(q[2] for q in s)], [max(q[0] for q in s), top, max(q[2] for q in s)]) for s in sides)
            e = errors(parts, points)
            if best is None or max(e) < max(best[1]):
                best = (parts, e)
    return best


def build(gltf, accessor, octagon):
    rows = []  # (이름, 종류, 상자들, 표본)
    rows.append(("floor", "Floor", [([HALL[0] - THICK, FLOOR_TOP - THICK, HALL[2] - THICK], [HALL[1] + THICK, FLOOR_TOP, HALL[3] + THICK])], None))
    rows.append(("wall -X", "Wall", [([SKIRT[0] - THICK, FLOOR_TOP - THICK, SKIRT[2] - THICK], [SKIRT[0], WALL_TOP, SKIRT[3] + THICK])], None))
    rows.append(("wall +X", "Wall", [([SKIRT[1], FLOOR_TOP - THICK, SKIRT[2] - THICK], [SKIRT[1] + THICK, WALL_TOP, SKIRT[3] + THICK])], None))
    rows.append(("wall -Z", "Wall", [([SKIRT[0], FLOOR_TOP - THICK, SKIRT[2] - THICK], [SKIRT[1], WALL_TOP, SKIRT[2]])], None))
    rows.append(("wall +Z", "Wall", [([SKIRT[0], FLOOR_TOP - THICK, SKIRT[3]], [SKIRT[1], WALL_TOP, SKIRT[3] + THICK])], None))
    for name, kind, prims, foot, floating, fixed_top in GROUPS:
        points = []
        for p in prims:
            points.extend(q for q in sample_primitive(gltf, accessor, p)
                          if HALL[0] - 0.05 <= q[0] <= HALL[1] + 0.05 and HALL[2] - 0.05 <= q[2] <= HALL[3] + 0.05 and -0.05 <= q[1] <= BAND[1])
        footprint = [q for q in points if foot[0] <= q[1] <= foot[1]]
        groups = [c for c in components(footprint) if len(c) >= 8]
        groups.sort(key=lambda c: (min(z for _, z in c) > 0, min(x for x, _ in c)))
        objects = []
        for cells in groups:
            own = [q for q in footprint if in_cells(q, cells)]
            lo = [min(q[k] for q in own) for k in range(3)]
            hi = [max(q[k] for q in own) for k in range(3)]
            if hi[0] <= SKIRT[0] or lo[0] >= SKIRT[1] or hi[2] <= SKIRT[2] or lo[2] >= SKIRT[3]:
                continue  # 벽 상자 속에 다 들었다 (걸레받이 안쪽 면보다 나오지 않음)
            objects.append((own, lo, hi))
        for i, (own, lo, hi) in enumerate(objects):
            ymin = lo[1] if floating else FLOOR_TOP
            top = fixed_top if fixed_top is not None else hi[1]
            extend_into_walls(lo, hi)
            parts = (([lo[0], ymin, lo[2]], [hi[0], top, hi[2]]),)
            if name == "octagon" and octagon == "cross":
                parts = octagon_cross(own, ymin, top)
            elif max(errors(parts, own)) > SPLIT_ABOVE:
                # 한 상자의 오차가 크면 둘로 나눠 보고, 최대 오차가 반 아래로 줄거나 0.1 m 넘게 줄 때만 나눈다 (상자 수를 늘리는 값).
                one = max(errors(parts, own))
                split = best_split(own, ymin, top)
                if split is not None and (max(split[1]) < 0.5 * one or max(split[1]) < one - 0.1):
                    parts = split[0]
                print(f"  {name} {i}: one box {one:.3f} m, best split {max(split[1]) if split else float('nan'):.3f} m -> {len(parts)} box(es)",
                      file=sys.stderr)
            rows.append((f"{name} {i}", kind, list(parts), own))
    return rows


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    parser = argparse.ArgumentParser()
    parser.add_argument('gltf')
    parser.add_argument('--octagon', choices=['one', 'cross'], default='cross')
    parser.add_argument('--out')
    args = parser.parse_args()
    gltf, accessor = load(args.gltf)
    rows = build(gltf, accessor, args.octagon)

    cpp = []
    table = ["| 상자 | 종류 | min (x, y, z) | max (x, y, z) | 메시가 밖으로 (m) | 상자가 밖으로 (m) |", "| --- | --- | --- | --- | --- | --- |"]
    count = 0
    for name, kind, parts, points in rows:
        e = errors(parts, points) if points is not None else None
        for k, (lo, hi) in enumerate(parts):
            label = name if len(parts) == 1 else f"{name}{'ab'[k]}"
            lo = [round(v, 2) + 0.0 for v in lo]  # -0.00을 0.00으로
            hi = [round(v, 2) + 0.0 for v in hi]
            cpp.append(f"        Box({{ {lo[0]:.2f}f, {lo[1]:.2f}f, {lo[2]:.2f}f }}, {{ {hi[0]:.2f}f, {hi[1]:.2f}f, {hi[2]:.2f}f }}, LevelBoxKind::{kind}), // {label}")
            m = "—" if e is None else (f"{e[0]:.3f}" if k == 0 else "〃")
            b = "—" if e is None else (f"{e[1]:.3f}" if k == 0 else "〃")
            table.append(f"| {label} | {kind} | ({lo[0]:.2f}, {lo[1]:.2f}, {lo[2]:.2f}) | ({hi[0]:.2f}, {hi[1]:.2f}, {hi[2]:.2f}) | {m} | {b} |")
            count += 1
    text = "\n".join(cpp) + "\n\n" + "\n".join(table) + f"\n\n상자 {count}개 (팔각 받침 {args.octagon})\n"
    print(text)
    if args.out:
        open(args.out, 'w', encoding='utf-8').write(text)


if __name__ == '__main__':
    main()
