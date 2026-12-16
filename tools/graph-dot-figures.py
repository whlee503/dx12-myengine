# render graph dot(앱의 --graph-dot, RG::ToDot 형식)을 Graphviz 없이 그림(SVG)으로 그린다. (M4-4)
#
#   python tools/graph-dot-figures.py timeline <frame.dot> <out.svg> [--title T]
#       열 = 실행 순서의 패스, 행 = 리소스. 칸에 그 패스의 접근(읽기/쓰기, 밉), 행에 수명 막대, 머리에 그래프 배리어 수.
#   python tools/graph-dot-figures.py heap <aliasing-on.dot> <aliasing-off.dot> <out.svg> [--title T]
#       transient 메모리 배치: x = 실행 순서 위치, y = 힙 오프셋. aliasing 켬과 끔을 같은 축척으로 위아래에 그린다.
#
# RG::ToDot이 쓰는 라벨 형식만 읽는다 (일반 dot 파서가 아니다). 표준 라이브러리만 쓴다.
import html
import re
import sys

PASS_RE = re.compile(r'^\s*p(\d+) \[shape=box, (style="dashed,filled".*?|style=filled, fillcolor="(#[0-9a-f]+)"), label="(.*)"\];$')
RES_RE = re.compile(r'^\s*r(\d+)_(\d+) \[shape=([a-z]+)[^\]]*?label="(.*?)"(.*)\];$')
EDGE_RE = re.compile(r'^\s*(r(\d+)_(\d+)|p(\d+)) -> (r(\d+)_(\d+)|p(\d+)) \[label="(.*?)"(.*)\];$')
HEADER_RE = re.compile(r'^\s*// (.*)$')


def parse(path):
    passes = {}  # 선언 번호 -> dict
    resources = {}  # 리소스 번호 -> dict
    usages = []  # (pass, resource, access, range, write)
    header = []
    with open(path, encoding='utf-8') as f:
        for line in f:
            line = line.rstrip('\n')
            m = HEADER_RE.match(line)
            if m:
                header.append(m.group(1))
                continue
            m = PASS_RE.match(line)
            if m:
                p = int(m.group(1))
                label = m.group(4).split('\\n')
                culled = 'culled' in label
                order = None
                name = label[0]
                mm = re.match(r'#(\d+) (.*)', name)
                if mm:
                    order = int(mm.group(1))
                    name = mm.group(2)
                kind = label[1].strip('()').split(',')[0]
                passes[p] = dict(name=name, order=order, culled=culled, kind=kind)
                continue
            m = RES_RE.match(line)
            if m:
                r = int(m.group(1))
                label = m.group(4).split('\\n')
                info = resources.setdefault(r, dict(name=re.sub(r' v\d+$', '', label[0]), imported=m.group(3) == 'doubleoctagon',
                                                    first=None, last=None, offset=None, size=None, desc=''))
                for part in label[1:]:
                    lm = re.match(r'lifetime #(\d+)\.\.#(\d+)', part)
                    if lm:
                        info['first'], info['last'] = int(lm.group(1)), int(lm.group(2))
                    hm = re.match(r'heap @([\d.]+) MiB \+([\d.]+) MiB', part)
                    if hm:
                        info['offset'], info['size'] = float(hm.group(1)), float(hm.group(2))
                    if re.match(r'\d+x\d+ ', part) or part.startswith('buffer '):
                        info['desc'] = part
                continue
            m = EDGE_RE.match(line)
            if m:
                label = m.group(9).split('\\n')
                access = label[0]
                rng = label[1] if len(label) > 1 else ''
                if m.group(2) is not None:  # 리소스 -> 패스: 읽기
                    usages.append((int(m.group(8)), int(m.group(2)), access, rng, False))
                else:  # 패스 -> 리소스: 쓰기
                    usages.append((int(m.group(4)), int(m.group(6)), access, rng, True))
    return header, passes, resources, usages


def svg_open(width, height):
    return [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}" '
            f'font-family="Consolas, Menlo, monospace" font-size="11">',
            f'<rect x="0" y="0" width="{width}" height="{height}" fill="#ffffff"/>']


def text(x, y, s, size=11, anchor='start', fill='#222222', weight='normal', rotate=None):
    t = f' transform="rotate({rotate} {x} {y})"' if rotate is not None else ''
    return (f'<text x="{x:.1f}" y="{y:.1f}" font-size="{size}" text-anchor="{anchor}" fill="{fill}" font-weight="{weight}"{t}>'
            f'{html.escape(s)}</text>')


def short_access(access):
    names = {'RenderTarget': 'RT', 'DepthWrite': 'DSV', 'DepthRead': 'DepthR', 'SrvPixel': 'SRV(PS)', 'SrvNonPixel': 'SRV(CS)',
             'Uav': 'UAV', 'CopySrc': 'CopySrc', 'CopyDst': 'CopyDst'}
    return '|'.join(names.get(a, a) for a in access.split('|'))


def timeline(dot_path, out_path, title, barriers_per_pass=None):
    header, passes, resources, usages = parse(dot_path)
    live = sorted((p for p in passes if not passes[p]['culled']), key=lambda p: passes[p]['order'])
    culled = [p for p in passes if passes[p]['culled']]
    columns = live + culled  # culling된 패스는 오른쪽 끝에 회색으로
    rows = sorted(resources)
    cell_w, cell_h = 100, 34
    left, top = 250, 130
    width = left + cell_w * len(columns) + 20
    height = top + cell_h * len(rows) + 70
    out = svg_open(width, height)
    out.append(text(12, 22, title, 14, weight='bold'))
    for i, h in enumerate(header):
        out.append(text(12, 40 + i * 14, h, 10, fill='#555555'))
    col_x = {p: left + i * cell_w for i, p in enumerate(columns)}
    row_y = {r: top + i * cell_h for i, r in enumerate(rows)}
    kind_fill = {'raster': '#cfe2ff', 'compute': '#d1f2d6', 'copy': '#ffe8c2'}
    for p in columns:
        x = col_x[p]
        info = passes[p]
        fill = '#eeeeee' if info['culled'] else kind_fill.get(info['kind'], '#ffffff')
        out.append(f'<rect x="{x + 2}" y="{top - 56}" width="{cell_w - 4}" height="50" rx="3" fill="{fill}" stroke="#888888"'
                   f'{" stroke-dasharray=\"4 3\"" if info["culled"] else ""}/>')
        label = info['name'].replace('Synth.', 'S.')
        out.append(text(x + cell_w / 2, top - 40, (f'#{info["order"]} ' if info['order'] is not None else '') + label, 10, 'middle'))
        out.append(text(x + cell_w / 2, top - 26, 'culled' if info['culled'] else info['kind'], 9, 'middle', '#555555'))
        if barriers_per_pass is not None and not info['culled']:
            n = barriers_per_pass.get(info['order'], 0)
            out.append(text(x + cell_w / 2, top - 13, f'{n} barrier' + ('' if n == 1 else 's'), 9, 'middle',
                            '#b04a1f' if n else '#999999', 'bold' if n else 'normal'))
    for r in rows:
        y = row_y[r]
        info = resources[r]
        out.append(f'<line x1="8" y1="{y + cell_h}" x2="{width - 8}" y2="{y + cell_h}" stroke="#e5e5e5"/>')
        kind = 'import' if info['imported'] else 'transient'
        out.append(text(12, y + 14, info['name'], 11, weight='bold'))
        sub = f'{kind}  {info["desc"]}'
        if info['offset'] is not None:
            sub = f'{kind}  heap @{info["offset"]:.2f}+{info["size"]:.2f} MiB'
        out.append(text(12, y + 27, sub[:40], 9, fill='#666666'))
        if info['first'] is not None:
            p_first = next(p for p in live if passes[p]['order'] == info['first'])
            p_last = next(p for p in live if passes[p]['order'] == info['last'])
            x0 = col_x[p_first] + 4
            x1 = col_x[p_last] + cell_w - 4
            color = '#c9b8f0' if info['imported'] else '#b9dcc4'
            out.append(f'<rect x="{x0}" y="{y + cell_h / 2 - 3}" width="{x1 - x0}" height="6" rx="3" fill="{color}"/>')
    cells = {}
    for p, r, access, rng, write in usages:
        cells.setdefault((p, r), []).append((access, rng, write))
    for (p, r), items in cells.items():
        if p not in col_x or r not in row_y:
            continue
        x, y = col_x[p], row_y[r]
        dead = passes[p]['culled']
        lines = []
        any_write = False
        for access, rng, write in items:
            any_write |= write
            lines.append(('W ' if write else 'R ') + short_access(access) + (f' {rng}' if rng else ''))
        fill = '#eeeeee' if dead else ('#ffd9cc' if any_write else '#dbe8ff')
        stroke = '#aaaaaa' if dead else ('#d9774f' if any_write else '#5b8bd9')
        out.append(f'<rect x="{x + 6}" y="{y + 3}" width="{cell_w - 12}" height="{cell_h - 6}" rx="3" fill="{fill}" stroke="{stroke}"/>')
        for i, s in enumerate(lines[:2]):
            out.append(text(x + cell_w / 2, y + 15 + i * 11 - (5 if len(lines) == 1 else 0) + (5 if len(lines) == 1 else 0), s, 8.5,
                            'middle', '#999999' if dead else '#222222'))
    ly = top + cell_h * len(rows) + 22
    legend = [('#ffd9cc', '#d9774f', '쓰기 (W)'), ('#dbe8ff', '#5b8bd9', '읽기 (R)'), ('#b9dcc4', None, 'transient 수명'),
              ('#c9b8f0', None, 'import 수명'), ('#eeeeee', '#aaaaaa', 'culling된 패스')]
    lx = 12
    for fill, stroke, label in legend:
        s = f' stroke="{stroke}"' if stroke else ''
        out.append(f'<rect x="{lx}" y="{ly - 10}" width="18" height="12" rx="2" fill="{fill}"{s}/>')
        out.append(text(lx + 24, ly, label, 10))
        lx += 150
    out.append(text(12, ly + 22, '열: 실행 순서의 패스 (머리의 배리어 수는 그 패스 앞에 넣는 ResourceBarrier 한 번의 개수), 행: 리소스. '
                    '그림: tools/graph-dot-figures.py', 9, fill='#777777'))
    out.append('</svg>')
    with open(out_path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')


def heap(on_path, off_path, out_path, title):
    panels = []
    for label, path in (('aliasing 켬 (크기 큰 것부터 first-fit, 기본)', on_path), ('aliasing 끔 (transient마다 따로)', off_path)):
        header, passes, resources, usages = parse(path)
        live = sorted((p for p in passes if not passes[p]['culled']), key=lambda p: passes[p]['order'])
        transients = [resources[r] for r in sorted(resources) if resources[r]['offset'] is not None]
        heap_line = next((h for h in header if h.startswith('transient heap')), '')
        panels.append((label, live, passes, transients, heap_line))
    max_mib = max(t['offset'] + t['size'] for _, _, _, ts, _ in panels for t in ts)
    max_mib = (int(max_mib / 10) + 1) * 10
    positions = max(len(live) for _, live, _, _, _ in panels)
    left, col_w, panel_h, scale = 70, 64, 330, 330 / max_mib
    width = left + col_w * positions + 30
    height = 40 + len(panels) * (panel_h + 120)
    out = svg_open(width, height)
    out.append(text(12, 22, title, 14, weight='bold'))
    palette = ['#8ecae6', '#ffb703', '#a7c957', '#f4a6a6', '#cdb4db', '#90be6d', '#f9c74f', '#bde0fe', '#e9c46a', '#adb5bd']
    color_of = {}
    for pi, (label, live, passes, transients, heap_line) in enumerate(panels):
        y0 = 50 + pi * (panel_h + 120)
        out.append(text(left, y0 + 4, f'{label}: {heap_line}', 11, weight='bold'))
        base = y0 + 16 + panel_h
        out.append(f'<rect x="{left}" y="{y0 + 16}" width="{col_w * positions}" height="{panel_h}" fill="#fafafa" stroke="#cccccc"/>')
        for mib in range(0, max_mib + 1, 10):
            y = base - mib * scale
            out.append(f'<line x1="{left - 4}" y1="{y:.1f}" x2="{left + col_w * positions}" y2="{y:.1f}" stroke="#eeeeee"/>')
            out.append(text(left - 8, y + 4, f'{mib}', 9, 'end', '#666666'))
        out.append(text(16, y0 + 16 + panel_h / 2, '힙 오프셋 (MiB)', 10, 'middle', '#444444', rotate=-90))
        for t in transients:
            name = t['name']
            color = color_of.setdefault(name, palette[len(color_of) % len(palette)])
            x = left + t['first'] * col_w + 2
            w = (t['last'] - t['first'] + 1) * col_w - 4
            y = base - (t['offset'] + t['size']) * scale
            h = t['size'] * scale
            out.append(f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{max(h, 1.5):.1f}" fill="{color}" fill-opacity="0.85" '
                       f'stroke="#333333" stroke-width="0.8"/>')
            if h >= 9:
                out.append(text(x + 4, y + min(h / 2 + 4, 12), f'{name.replace("Synth.", "S.")} {t["size"]:.2f}', 9))
            else:
                out.append(text(x + w + 3, y + 4, f'{name.replace("Synth.", "S.")} {t["size"]:.2f}', 8, fill='#333333'))
        for i, p in enumerate(live):
            x = left + i * col_w + col_w / 2
            out.append(text(x, base + 12, f'#{i}', 9, 'middle', '#666666'))
            out.append(text(x - 4, base + 22, passes[p]['name'].replace('Synth.', 'S.'), 9, 'start', '#444444', rotate=40))
    out.append(text(12, height - 10, 'x: 실행 순서 위치(패스), y: transient 힙 안 오프셋. 상자 = transient 하나의 수명 × 메모리. '
                    '그림: tools/graph-dot-figures.py', 9, fill='#777777'))
    out.append('</svg>')
    with open(out_path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')


def parse_shape_barriers(log_path):
    """앱 로그의 'Render graph (frame N): ... Pass [k barriers], ...' 첫 줄(프레임 1 이후)에서 실행 순서별 배리어 수를 읽는다."""
    with open(log_path, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = re.search(r'Render graph \(frame (\d+)\): \d+ passes \(\d+ culled\): (.*?), final \[(\d+) barriers\]', line)
            if m and int(m.group(1)) >= 1:
                counts = {}
                for i, item in enumerate(m.group(2).split(', ')):
                    bm = re.search(r'\[(\d+) barriers\]', item)
                    counts[i] = int(bm.group(1)) if bm else 0
                return counts
    return None


def main(argv):
    title = None
    log = None
    args = []
    i = 0
    while i < len(argv):
        if argv[i] == '--title':
            title = argv[i + 1]
            i += 2
        elif argv[i] == '--log':
            log = argv[i + 1]
            i += 2
        else:
            args.append(argv[i])
            i += 1
    if len(args) == 3 and args[0] == 'timeline':
        timeline(args[1], args[2], title or args[1], parse_shape_barriers(log) if log else None)
    elif len(args) == 4 and args[0] == 'heap':
        heap(args[1], args[2], args[3], title or 'transient heap')
    else:
        print(__doc__ if __doc__ else 'usage: see the comment at the top', file=sys.stderr)
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
