"""Trace each shared bus and bank-specific control through a serialized four-bank GDS."""
import argparse
from collections import Counter, defaultdict
from pathlib import Path
import tempfile

import gdstk

from banks import assemble
from check_tile import run_drc, verify_core, verify_tile
from extract_layout import boolean
from column_io import LEFT, WRITE_WIDTH
from layout import BOUNDARY, END, M2, M3, M4, ROOT, SIDE, V2, V3, X, Y, box
from vrf_array import BANKS
from wordlines import DRIVER_DEPTH


def tracks(cell, metal):
    shapes = boolean(cell.get_polygons(layer=metal, datatype=0))
    for shape in shapes:
        x0, y0, x1, y1 = box(shape)
        if abs(shape.area() * 1e6 - (x1 - x0) * (y1 - y0)) > 1e-3:
            raise ValueError(f'Bent or shorted track on layer {metal}')
    return [box(p) for p in shapes]


def landing(rectangles, bounds):
    x0, y0, x1, y1 = bounds
    matches = [r for r in rectangles if r[0] <= x0 and r[1] <= y0 and r[2] >= x1 and r[3] >= y1]
    if len(matches) != 1:
        raise ValueError(f'Expected one landing at {bounds}')
    return matches[0]


def point(label):
    x, y = (round(v * 1000, 2) for v in label.origin)
    return x, y, x, y


def shift(bounds, x):
    return bounds[0] + x, bounds[1], bounds[2] + x, bounds[3]


def verify_banks(top, size=64):
    pitch = size * X + SIDE + WRITE_WIDTH - LEFT
    hi = LEFT + BANKS * pitch
    depth = END + DRIVER_DEPTH
    boundary = (LEFT, -depth, hi, size * Y + depth)
    shapes = defaultdict(list)
    if top.paths or len(top.references) != BANKS:
        raise ValueError('Expected four bank references')
    for p in top.polygons:
        if p.layer not in (M3, M4, V2, V3, BOUNDARY) or p.datatype:
            raise ValueError('Unexpected bank routing layer')
        x0, y0, x1, y1 = box(p)
        if abs(p.area() * 1e6 - (x1 - x0) * (y1 - y0)) > 1e-3:
            raise ValueError('Expected rectangular routing')
        if p.layer in (V2, V3) and (x1 - x0, y1 - y0) != (18, 18 if p.layer == V2 else 24):
            raise ValueError('Wrong bank via dimensions')
        shapes[p.layer].append((x0, y0, x1, y1))
    if shapes[BOUNDARY] != [boundary]:
        raise ValueError('Unexpected bank boundary')

    bank = top.references[0].cell
    offsets = [i * pitch for i in range(BANKS)]
    for ref, offset in zip(sorted(top.references, key=lambda r: r.origin[0]), offsets):
        if (ref.cell != bank or ref.rotation or ref.x_reflection or ref.magnification != 1
                or ref.repetition.size or tuple(round(v * 1000, 2) for v in ref.origin) != (offset, 0)):
            raise ValueError('Wrong bank placement')
    if size == 64:
        verify_core(bank, tapped=True, columns=True, decoded=True)
    count = verify_tile(bank, tapped=True, size=size, columns=True, decoded=True)

    # The banks abut on x. Restrict all new M3 metal to standalone drops.
    # M2 data pins on opposite edges must not touch across a bank boundary.
    child = {layer: tracks(bank, layer) for layer in (M2, M3)}
    left = [b for b in child[M2] if b[0] <= LEFT]
    right = [b for b in child[M2] if b[2] >= LEFT + pitch]
    if any(min(a[3], b[3]) >= max(a[1], b[1]) for a in left for b in right):
        raise ValueError('Short across bit edges')
    isolated = Counter(shift(b, x) for b in child[M3] for x in offsets)
    isolated.update(shapes[M3])
    if Counter(tracks(top, M3)) != isolated:
        raise ValueError('Short between M3 tracks')

    buses = tracks(top, M4)
    data, trunks, connections = {}, {}, defaultdict(Counter)
    pins = Counter()
    for label in bank.labels:
        local = point(label)
        if label.layer in child:
            metal = landing(child[label.layer], local)
        for i, dx in enumerate(offsets):
            name = label.text
            if label.layer == M4:
                connections[landing(buses, shift(local, dx))][i, name] += 1
            elif label.layer == M2:
                data[shift(metal, dx)] = (i, name)
            else:
                if name == 'vctrl!':
                    name += 'r' if local[1] > 0 else 'w'
                trunks[shift(metal, dx)] = (i, name)
        if label.text in ('WE', 'EVAL', 'RPULSE', 'WPULSE'):
            pins.update(f'{label.text}[{i}]' for i in range(BANKS))
        elif label.text.startswith('SENSE'):
            pins.update(label.text.replace('SENSE', f'SENSE{i}') for i in range(BANKS))
        elif label.text.startswith(('DIN', 'RPRE', 'WPRE')):
            pins[label.text] += 1
    pins.update({'vdd!': size, 'vss!': size, 'vctrl!': 2})
    if Counter(p.text for p in top.labels) != pins:
        raise ValueError('Missing or duplicated bank pins')

    drops = {}
    for via in shapes[V2]:
        track = landing(shapes[M3], via)
        if track in drops:
            raise ValueError('Multiple data pins on a single drop')
        drops[track] = data[landing(data, via)]
    if len(drops) != len(shapes[M3]) or len(drops) != len(data):
        raise ValueError('Missing data connection')
    unused = set(drops)
    contacted = set()
    vertical = [*trunks, *drops]
    for via in shapes[V3]:
        track = landing(vertical, via)
        bus = landing(buses, via)
        if (track, bus) in contacted:
            raise ValueError('Duplicate bus contact')
        contacted.add((track, bus))
        unused.discard(track)
        source = trunks[track] if track in trunks else drops[track]
        connections[bus][source] += 1
    if unused:
        raise ValueError('Unconnected M3 data drop')

    checked = set()
    for label in top.labels:
        name = label.text
        pos = point(label)
        if label.texttype != 251:
            raise ValueError('Wrong bank pin purpose')
        if name.startswith(('WE[', 'EVAL[')):
            bank_id, local = trunks[landing(trunks, pos)]
            if label.layer != M3 or name != f'{local}[{bank_id}]':
                raise ValueError(f'Wrong bank control {name}')
            continue
        bus = landing(buses, pos)
        if label.layer != M4 or bus in checked:
            raise ValueError(f'Shorted or misplaced bus {name}')
        checked.add(bus)
        if name.startswith('SENSE'):
            target = Counter([(int(name[5]), 'SENSE' + name[6:])])
        elif 'PULSE' in name:
            target = Counter([(int(name[-2]), name[:-3])])
        else:
            if name == 'vctrl!':
                name += 'r' if pos[1] > 0 else 'w'
            target = Counter({(i, name): 2 if name.startswith('v') else 1 for i in range(BANKS)})
        if connections[bus] != target:
            raise ValueError(f'Wrong fanout for {name} at {bus}')
    if checked != set(buses):
        raise ValueError('Unlabelled M4 bus')
    return count * BANKS


def check_gds(description, build, verify):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument('--output', type=Path, help='optional GDS output path')
    parser.add_argument('--drc', type=Path, help='also check the pinned public ASAP7 deck')
    parser.add_argument('--klayout', default='klayout')
    args = parser.parse_args()
    if args.output and (args.output.exists() or args.output.is_symlink()):
        parser.error('Output already exists')
    (ROOT / '.artifacts').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as scratch:
        path = Path(scratch) / 'banks.gds'
        top = build()
        lib = gdstk.Library(precision=0.25e-9)
        lib.add(top, *top.dependencies(True))
        lib.write_gds(path)
        block, = gdstk.read_gds(path).top_level()
        count = verify(block)
        if args.drc:
            run_drc(args.klayout, args.drc, path, block.name)
        if args.output:
            with args.output.open('xb') as output:
                output.write(path.read_bytes())
    return count


if __name__ == '__main__':
    count = check_gds(__doc__, assemble, verify_banks)
    print(f'4 identical banks, {count} transistor channels. Shared data and predecode buses checked.')
    print('Independent sense, pulse, write and evaluate signals checked at all banks.')
