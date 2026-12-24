"""Check interior array topology and through tracks in the serialized GDS."""
import argparse
from collections import Counter, defaultdict
import hashlib
import os
from pathlib import Path
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET

import gdstk

from layout import (ACTIVE, BOUNDARY, END, FIN, GATE, CUT, LIG, LISD, M1, M2, M3, NSEL, NWELL, PSEL,
                    ROOT, SDT, SIDE, V0, V1, V2, X, Y, box, build_cell, terminate, tile)

DRC_SHA = 'b614f48ffebf07e371b0b9bdc7abfb21ae09a206b29e9e9149ea2740ff998cf5'


def overlap(a, b):
    return min(a[2], b[2]) > max(a[0], b[0]) and min(a[3], b[3]) > max(a[1], b[1])


def boolean(a, b=(), op='or'):
    return gdstk.boolean(a, b, op, precision=0.00025)


def devices():
    body = Path(__file__).with_name('cells.sp').read_text().split('.ends vrf8t')[0]
    for line in body.splitlines():
        if line.startswith('N'):
            _, d, g, s, bulk, model, length, fins = line.split()
            if length != 'l=21n' or bulk != ('vdd' if model == 'pmos_sram' else 'vss'):
                raise ValueError('Unexpected device contract')
            yield model, int(fins.split('=')[1]), g, sorted([s, d])


def verify_tile(tile, *, tapped=False, size=4):
    """Reconstruct channel fin counts and terminal owners across a square array."""
    shapes = {layer: boolean(tile.get_polygons(layer=layer, datatype=0))
              for layer in (GATE, CUT, LIG, LISD, SDT, V0, M1, V1, M2, V2, M3,
                            ACTIVE, FIN, NSEL, PSEL, NWELL)}
    shapes[GATE] = boolean(shapes[GATE], shapes[CUT], 'not')
    # Conductive rectangles are merged on each layer. A via must have positive
    # landing area on both sides. Only these local contacts join across layers.
    layers = (GATE, LIG, LISD, SDT, V0, M1, V1, M2, V2, M3)
    # Bucket conductors by bitcell site, including the negative-coordinate
    # edge straps. Perform the actual intersections on the GDS polygons.
    def buckets(bounds):
        x0, y0, x1, y1 = bounds
        for x in range(int(x0 // X), int(x1 // X) + 1):
            for y in range(int(y0 // Y), int(y1 // Y) + 1):
                yield x, y

    boxes = {k: [box(p) for p in group] for k, group in shapes.items()}
    spatial = defaultdict(list)
    for k, group in boxes.items():
        for i, bounds in enumerate(group):
            for site in buckets(bounds):
                spatial[k, site].append(i)

    def candidates(layer, bounds):
        return {i for site in buckets(bounds) for i in spatial.get((layer, site), ())
                if overlap(bounds, boxes[layer][i])}

    parent = {(k, i): (k, i) for k in layers for i in range(len(shapes[k]))}

    def root(x):
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x

    def join(left, right, via=False):
        for i, a in enumerate(boxes[left]):
            connected = False
            for other in right:
                for j in candidates(other, a):
                    if boolean([shapes[left][i]], [shapes[other][j]], 'and'):
                        parent[root((left, i))] = root((other, j))
                        connected = True
            if via and not connected:
                raise ValueError(f'Open via {left} at {a}')

    join(LIG, [GATE, LISD])
    join(LISD, [SDT])
    for via, below, above in ((V0, [LIG, LISD], M1), (V1, [M1], M2), (V2, [M2], M3)):
        join(via, below, True)
        join(via, [above], True)

    def at_point(layer, x, y):
        site = int(x // X), int(y // Y)
        return [i for i in spatial.get((layer, site), ()) if shapes[layer][i].contain((x / 1000, y / 1000))]

    def node(layer, x, y):
        found = at_point(layer, x, y)
        if len(found) != 1:
            raise ValueError(f'Expected one conductor at layer {layer}, ({x},{y})')
        return root((layer, found[0]))

    names, nets = {}, {}

    def bind(point, label):
        if names.setdefault(point, label) != label:
            raise ValueError(f'Short from {names[point]} to {label}')
        if nets.setdefault(label, point) != point:
            raise ValueError(f'Open net {label}')

    wanted = Counter()
    netlist = list(devices())
    if tapped:
        for x, sign in [(0, -1), (size * X, 1)]:
            bind(node(M3, x + sign * 90, 0), ('vdd',))
            bind(node(M3, x + sign * 126, 0), ('vss',))
            for bit in range(size):
                for y, rail in [(36, 'vss'), (135, 'vdd'), (234, 'vss'), (360, 'vss')]:
                    level = bit * Y + (Y - y if bit % 2 else y)
                    tap = x + sign * 108
                    is_well = rail == 'vdd'
                    implant = NSEL if is_well else PSEL
                    if (not at_point(ACTIVE, tap, level) or not at_point(implant, tap, level)
                            or bool(at_point(NWELL, tap, level)) != is_well):
                        raise ValueError(f'Bad body tap at ({tap},{level})')
                    bind(node(SDT, tap, level), (rail,))
                    # A missing local via can be hidden by the opposite edge strap.
                    bind(node(V2, x + sign * (90 if is_well else 126), level), (rail,))
    for row in range(size):
        for bit in range(size):
            def at(layer, x, y):
                return node(layer, row * X + (X - x if row % 2 else x), bit * Y + (Y - y if bit % 2 else y))
            for signal, x in (('wwl', 42), ('rwl', 78)):
                bind(at(M3, x, 135), (signal, row))
            for signal, y in (('wbl', 187), ('wblb', 83), ('rbl', 396),
                              ('vdd', 135), ('vss0', 36), ('vss1', 234), ('vss2', 360)):
                if tapped and signal.startswith('v'):
                    bind(at(M2, 54, y), (signal[:3],))
                else:
                    # The original lower VSS contact abuts its vertical mirror.
                    bind(at(M2, 54, y), (signal, (bit + 1) // 2 if signal == 'vss0' else bit))
            for signal, y in (('q', 225), ('qb', 45), ('mid', 375)):
                bind(at(SDT, 54, y), (signal, row, bit))
            for model, fins, gate, sd in netlist:
                wanted[row, bit, model, fins, gate, *sd] += 1

    if tapped:
        expected = Counter((signal, i) for signal in ('rbl', 'wbl', 'wblb', 'rwl', 'wwl')
                           for i in range(size))
        expected.update({('vdd',): 2, ('vss',): 2})
        for label in tile.labels:
            match = re.fullmatch(r'(RBL|WBLB?|RWL|WWL)\[(\d+)\]', label.text)
            x, y = (round(v * 1000, 2) for v in label.origin)
            if match:
                signal = match[1].lower()
                target = (signal, int(match[2]))
                if signal.endswith('wl'):
                    edge = y > size * Y if signal == 'rwl' else y < 0
                    layer = M3
                else:
                    edge = x < 0 if signal == 'rbl' else x > size * X
                    layer = M2
            elif label.text in ('vdd!', 'vss!'):
                target, edge, layer = (label.text[:3],), True, M3
            else:
                raise ValueError(f'Unexpected pin {label.text}')
            if (not edge or label.layer != layer or label.texttype != 251
                    or names.get(node(layer, x, y)) != target):
                raise ValueError(f'Wrong physical pin {label.text}')
            expected[target] -= 1
        if any(expected.values()):
            raise ValueError('Missing or duplicated array pins')

    def terminal(layer, x, y, row, bit):
        label = names.get(node(layer, x, y))
        if label is None:
            raise ValueError(f'Unconnected terminal at ({x},{y})')
        signal = label[0]
        scope = (row, bit) if signal in ('q', 'qb', 'mid') else (row,) if signal in ('wwl', 'rwl') else (bit,)
        if signal == 'vss0':
            scope = ((bit + 1) // 2,)
        if tapped and signal in ('vss', 'vdd'):
            scope = ()
        if label[1:] != scope:
            raise ValueError(f'Wrong terminal owner {label} for {row}, {bit}')
        return 'vss' if signal.startswith('vss') else signal

    actual = Counter()
    for channel in boolean(shapes[ACTIVE], shapes[GATE], 'and'):
        bounds = box(channel)
        x0, y0, x1, y1 = bounds
        x, y = (x0 + x1) / 2, (y0 + y1) / 2
        row, bit = int(x // X), int(y // Y)

        def intersect(layer):
            local = [shapes[layer][i] for i in candidates(layer, bounds)]
            return boolean([channel], local, 'and')

        model, = [name for select, name in ((NSEL, 'nmos_sram'), (PSEL, 'pmos_sram'))
                  if intersect(select)]
        if bool(at_point(NWELL, x, y)) != (model == 'pmos_sram'):
            raise ValueError(f'Wrong well at ({x},{y})')
        fins = len(intersect(FIN))
        gate = terminal(GATE, x, y, row, bit)
        sides = sorted(terminal(SDT, x + dx, y, row, bit) for dx in (-27, 27))
        actual[row, bit, model, fins, gate, *sides] += 1
    if actual != wanted or actual.total() != 8 * size * size:
        raise ValueError(f'Device mismatch. Unexpected {(actual - wanted).most_common(2)} '
                         f'missing {(wanted - actual).most_common(2)}')
    return actual.total()


def verify_core(core, *, tapped=False):
    width, height = 64 * X, 64 * Y
    sites = core.get_polygons(layer=BOUNDARY, datatype=0)
    expected = Counter((x, y, x + X, y + Y) for x in range(0, width, X) for y in range(0, height, Y))
    if tapped:
        expected[-SIDE, -END, width + SIDE, height + END] = 1
    if Counter(map(box, sites)) != expected:
        raise ValueError('Incomplete or overlapping 64 x 64 sites')
    # Expect the two wordlines and seven horizontal rails across every seam.
    # Ignore local M2 landing pads. All dimensions are on the GDS database grid.
    vertical = boolean(core.get_polygons(layer=M3, datatype=0))
    horizontal = boolean(core.get_polygons(layer=M2, datatype=0))
    wordlines = Counter()
    rails = Counter()
    if tapped:
        for x in (-126, -90, width + 90, width + 126):
            wordlines[x - 9, -40, x + 9, height + 40] += 1
    for i in range(64):
        def offset(pitch, location):
            return i * pitch + (pitch - location if i % 2 else location)
        for track in (42, 78):
            x = offset(X, track)
            bottom = END if tapped and track == 42 else 40
            top = END if tapped and track == 78 else 40
            wordlines[x - 9, -bottom, x + 9, height + top] += 1
        for track in (36, 83.5, 135, 186.5, 234, 360, 396):
            y = offset(Y, track)
            write = track in (83.5, 186.5)
            left = 26 if write else SIDE if tapped else 27
            right = SIDE if tapped and track != 396 else 26 if write else 27
            rails[-left, y - 9, width + right, y + 9] += 1
    if Counter(map(box, vertical)) != wordlines:
        raise ValueError('M3 wordline discontinuity or short')
    if Counter(box(p) for p in horizontal if box(p)[2] - box(p)[0] > X) != rails:
        raise ValueError('M2 horizontal discontinuity or short')


def check_report(report, top):
    db = ET.parse(report).getroot()
    rules = {c.text for c in db.findall('categories/category/name')}
    if (db.tag != 'report-database' or db.findtext('description') != 'ASAP7 DRC runset'
            or db.findtext('top-cell') != top or top not in [c.text for c in db.findall('cells/cell/name')]
            or len(rules) != 258 or db.find('items') is None):
        raise ValueError('Unexpected or incomplete KLayout report')
    markers = db.findall('items/item')
    if markers:
        counts = Counter(m.findtext('category') for m in markers)
        raise ValueError(f'{len(markers)} DRC markers including {counts.most_common(5)}')
    print(f'{top} passed the public KLayout deck ({len(rules)} categories, zero markers).')


def run_drc(executable, deck, path, top):
    if hashlib.sha256(deck.read_bytes()).hexdigest() != DRC_SHA:
        raise ValueError('Expected the pinned KLayout ASAP7 deck')
    report = path.with_suffix('.lyrdb')
    home = path.parent / 'klayout'
    home.mkdir()
    subprocess.run([executable, '-b', '-r', str(deck.resolve()), '-rd', f'input={path}',
                    '-rd', f'topcell={top}', '-rd', f'output={report}'],
                   cwd=path.parent, env={**os.environ, 'KLAYOUT_HOME': str(home)}, check=True)
    check_report(report, top)


def main():
    parser = argparse.ArgumentParser(description='Check the experimental read-isolated bitcell and mirrored abutments.')
    parser.add_argument('--output', type=Path, help='optional 64 x 64 array GDS with supply straps')
    parser.add_argument('--drc', type=Path, help='also run the pinned public KLayout ASAP7 deck')
    parser.add_argument('--klayout', default='klayout', help='KLayout on PATH or absolute executable path')
    args = parser.parse_args()
    if args.output and (args.output.exists() or args.output.is_symlink()):
        parser.error('Output already exists')
    cell = build_cell()
    (ROOT / '.artifacts').mkdir(exist_ok=True)
    # Reopen a real GDS to exercise reflection, repetition vectors and grid quantization.
    with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as scratch:
        path = Path(scratch) / 'tile.gds'
        lib = gdstk.Library(precision=0.25e-9)
        large = terminate(tile(cell, 64, 64), 64, 64)
        lib.add(large, *large.dependencies(True))
        lib.write_gds(path)
        core, = gdstk.read_gds(path).top_level()
        verify_core(core, tapped=True)
        count = verify_tile(core, tapped=True, size=64)
        if args.drc:
            run_drc(args.klayout, args.drc, path, core.name)
        if args.output:
            with args.output.open('xb') as output:
                output.write(path.read_bytes())
    net_area = 256 * 64 * X * Y / 1e6
    print(f'{count} devices matched. Cell pitch {X} x {Y} nm. Net array area {net_area:.3f} um^2.')
    area = 4 * (64 * X + 2 * SIDE) * (64 * Y + 2 * END) / 1e6
    print('4096 sites, 128 wordlines, 4 supply straps and 448 horizontal rails checked.')
    print('320 indexed signal pins traced to their owning rows and bit positions.')
    print(f'Four subarray boundaries including taps {area:.3f} um^2 before peripherals.')


if __name__ == '__main__':
    main()
