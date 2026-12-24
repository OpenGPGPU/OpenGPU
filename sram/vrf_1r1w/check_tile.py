"""Check interior array topology and through tracks in the serialized GDS."""
import argparse
from collections import Counter
from pathlib import Path
import tempfile

import gdstk

from layout import (ACTIVE, BOUNDARY, FIN, GATE, CUT, LIG, LISD, M1, M2, M3, NSEL, PSEL,
                    ROOT, SDT, V0, V1, V2, X, Y, box, build_cell, tile)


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


def verify_tile(tile):
    """Check rectilinear 4 x 4 sharing, channel fin counts and source/drain connectivity."""
    shapes = {layer: boolean(tile.get_polygons(layer=layer, datatype=0))
              for layer in (GATE, CUT, LIG, LISD, SDT, V0, M1, V1, M2, V2, M3, ACTIVE, FIN, NSEL, PSEL)}
    shapes[GATE] = boolean(shapes[GATE], shapes[CUT], 'not')
    # Conductive rectangles are merged on each layer. A via must have positive
    # landing area on both sides. Only these local contacts join across layers.
    layers = (GATE, LIG, LISD, SDT, V0, M1, V1, M2, V2, M3)
    boxes = {k: [box(p) for p in shapes[k]] for k in layers}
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
                for j, b in enumerate(boxes[other]):
                    if overlap(a, b) and boolean([shapes[left][i]], [shapes[other][j]], 'and'):
                        parent[root((left, i))] = root((other, j))
                        connected = True
            if via and not connected:
                raise ValueError(f'Open via {left} at {a}')

    join(LIG, [GATE, LISD])
    join(LISD, [SDT])
    for via, below, above in ((V0, [LIG, LISD], M1), (V1, [M1], M2), (V2, [M2], M3)):
        join(via, below, True)
        join(via, [above], True)

    def node(layer, x, y):
        found = [i for i, p in enumerate(shapes[layer]) if p.contain((x / 1000, y / 1000))]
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
    for row in range(4):
        for bit in range(4):
            def at(layer, x, y):
                return node(layer, row * X + (X - x if row % 2 else x), bit * Y + (Y - y if bit % 2 else y))
            for signal, x in (('wwl', 54), ('rwl', 90)):
                bind(at(M3, x, 135), (signal, row))
            for signal, y in (('wbl', 187), ('wblb', 83), ('rbl', 396),
                              ('vdd', 135), ('vss0', 36), ('vss1', 234), ('vss2', 360)):
                # The original lower VSS contact abuts its vertical mirror.
                bind(at(M2, 54, y), (signal, (bit + 1) // 2 if signal == 'vss0' else bit))
            for signal, y in (('q', 225), ('qb', 45), ('mid', 375)):
                bind(at(SDT, 54, y), (signal, row, bit))
            for model, fins, gate, sd in devices():
                wanted[row, bit, model, fins, gate, *sd] += 1

    def terminal(layer, x, y, row, bit):
        label = names.get(node(layer, x, y))
        if label is None:
            raise ValueError(f'Unconnected terminal at ({x},{y})')
        signal = label[0]
        scope = (row, bit) if signal in ('q', 'qb', 'mid') else (row,) if signal in ('wwl', 'rwl') else (bit,)
        if signal == 'vss0':
            scope = ((bit + 1) // 2,)
        if label[1:] != scope:
            raise ValueError(f'Wrong terminal owner {label} for {row}, {bit}')
        return 'vss' if signal.startswith('vss') else signal

    actual = Counter()
    for channel in boolean(shapes[ACTIVE], shapes[GATE], 'and'):
        x0, y0, x1, y1 = box(channel)
        x, y = (x0 + x1) / 2, (y0 + y1) / 2
        row, bit = int(x // X), int(y // Y)
        model, = [name for select, name in ((NSEL, 'nmos_sram'), (PSEL, 'pmos_sram'))
                  if boolean([channel], shapes[select], 'and')]
        fins = len(boolean([channel], shapes[FIN], 'and'))
        gate = terminal(GATE, x, y, row, bit)
        sides = sorted(terminal(SDT, x + dx, y, row, bit) for dx in (-27, 27))
        actual[row, bit, model, fins, gate, *sides] += 1
    if actual != wanted or actual.total() != 128:
        raise ValueError(f'Device mismatch. Unexpected {(actual - wanted).most_common(2)} '
                         f'missing {(wanted - actual).most_common(2)}')
    return actual.total()


def verify_core(core):
    width, height = 64 * X, 64 * Y
    sites = core.get_polygons(layer=BOUNDARY, datatype=0)
    if Counter(map(box, sites)) != Counter((x, y, x + X, y + Y)
                                         for x in range(0, width, X) for y in range(0, height, Y)):
        raise ValueError('Incomplete or overlapping 64 x 64 sites')
    # Expect the two wordlines and seven horizontal rails across every seam.
    # Ignore local M2 landing pads. All dimensions are on the GDS database grid.
    vertical = boolean(core.get_polygons(layer=M3, datatype=0))
    horizontal = boolean(core.get_polygons(layer=M2, datatype=0))
    wordlines = Counter()
    rails = Counter()
    for i in range(64):
        def offset(pitch, location):
            return i * pitch + (pitch - location if i % 2 else location)
        for x in (offset(X, 54), offset(X, 90)):
            wordlines[x - 9, -40, x + 9, height + 40] += 1
        for track in (36, 83.5, 135, 186.5, 234, 360, 396):
            y = offset(Y, track)
            edge = 26 if track in (83.5, 186.5) else 27
            rails[-edge, y - 9, width + edge, y + 9] += 1
    if Counter(map(box, vertical)) != wordlines:
        raise ValueError('M3 wordline discontinuity or short')
    if Counter(box(p) for p in horizontal if box(p)[2] - box(p)[0] > X) != rails:
        raise ValueError('M2 horizontal discontinuity or short')


def main():
    parser = argparse.ArgumentParser(description='Check the experimental read-isolated bitcell and mirrored abutments.')
    parser.add_argument('--output', type=Path, help='optional unstrapped 64 x 64 array GDS')
    args = parser.parse_args()
    if args.output and (args.output.exists() or args.output.is_symlink()):
        parser.error('Output already exists')
    cell = build_cell()
    (ROOT / '.artifacts').mkdir(exist_ok=True)
    # Reopen a real GDS to exercise reflection, repetition vectors and grid quantization.
    with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as scratch:
        path = Path(scratch) / 'tile.gds'
        lib = gdstk.Library(precision=0.25e-9)
        lib.add(cell, tile(cell, 4, 4))
        lib.write_gds(path)
        check, = gdstk.read_gds(path).top_level()
        count = verify_tile(check)
        lib = gdstk.Library(precision=0.25e-9)
        lib.add(cell, tile(cell, 64, 64))
        lib.write_gds(path)
        core, = gdstk.read_gds(path).top_level()
        verify_core(core)
        if args.output:
            with args.output.open('xb') as output:
                output.write(path.read_bytes())
    net_area = 256 * 64 * X * Y / 1e6
    print(f'{count} devices matched. Cell pitch {X} x {Y} nm. Net array area {net_area:.3f} um^2.')
    print('4096 sites, 128 M3 wordlines and 448 M2 data and supply rails checked.')


if __name__ == '__main__':
    main()
