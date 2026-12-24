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

from layout import (ACTIVE, BOUNDARY, END, FIN, GATE, CUT, LIG, LISD, M1, M2, M3, M4, NSEL, NWELL, PSEL,
                    ROOT, SDT, SIDE, SRAMVT, V0, V1, V2, V3, X, Y, box, build_cell, terminate, tile)
from column_io import LEFT, READ_WIDTH, WRITE_WIDTH, attach_columns
from layout_spice import cell_devices, column_devices, word_devices
from wordlines import DRIVER_DEPTH, DRIVER_HEIGHT, GROUP_ROWS, GROUP_WIDTH, attach_rows

DRC_SHA = 'b614f48ffebf07e371b0b9bdc7abfb21ae09a206b29e9e9149ea2740ff998cf5'


def overlap(a, b):
    return min(a[2], b[2]) > max(a[0], b[0]) and min(a[3], b[3]) > max(a[1], b[1])


def boolean(a, b=(), op='or'):
    return gdstk.boolean(a, b, op, precision=0.00025)


def bind_drivers(size, bind, node, at_point):
    """Name series nodes and check taps on the independent control supplies."""
    for port, edge, sign in (('r', size * Y + END, 1), ('w', -END, -1)):
        for index in range(GROUP_ROWS):
            def level(offset):
                return edge + sign * (index * DRIVER_HEIGHT + offset)

            for side, x in ((-1, 0), (1, size * X)):
                tap = x + side * 108
                for rail, dy, dx in ((('vctrl', port), 135, 90), (('vss',), 405, 126)):
                    y = level(dy)
                    well = rail[0] == 'vctrl'
                    if (not at_point(ACTIVE, tap, y) or not at_point(NSEL if well else PSEL, tap, y)
                            or bool(at_point(NWELL, tap, y)) != well):
                        raise ValueError(f'Bad driver tap at ({tap},{y})')
                    bind(node(SDT, tap, y), rail)
                    bind(node(V2, x + side * dx, y), rail)
            for group in range(size // GROUP_ROWS):
                row = group * GROUP_ROWS + index
                for i in range(3):
                    bind(node(SDT, group * GROUP_WIDTH + 108 + i * 54, level(333)), (f's{i}', port, row))
                bind(node(M2, group * GROUP_WIDTH + 162, level(234)), ('y', port, row))


def driver_pin(label, x, y, size, bind, node):
    if -END - DRIVER_DEPTH <= y < -END:
        port = 'w'
    elif size * Y + END < y <= size * Y + END + DRIVER_DEPTH:
        port = 'r'
    else:
        raise ValueError(f'Wrong physical pin {label.text}')
    if label.text == 'vctrl!':
        return ('vctrl', port), True, M3
    match = re.fullmatch(r'([RW])(?:PRE\[(\d+)\]|PULSE)', label.text)
    if not match or match[1].lower() != port:
        raise ValueError(f'Unexpected driver pin {label.text}')
    target = ('pre', port, int(match[2])) if match[2] is not None else ('pulse', port)
    bind(node(M4, x, y), target)
    return target, x < -SIDE or x > size * X + SIDE, M4


def verify_tile(tile, *, tapped=False, size=4, columns=False, decoded=False):
    """Reconstruct channel fin counts and terminal owners across a square array."""
    if decoded and not columns:
        raise ValueError('Wordline drivers require the column-terminated array')
    shapes = {layer: boolean(tile.get_polygons(layer=layer, datatype=0))
              for layer in (GATE, CUT, LIG, LISD, SDT, V0, M1, V1, M2, V2, M3, V3, M4,
                            ACTIVE, FIN, NSEL, PSEL, NWELL, SRAMVT)}
    shapes[GATE] = boolean(shapes[GATE], shapes[CUT], 'not')
    # Conductive rectangles are merged on each layer. A via must have positive
    # landing area on both sides. Only these local contacts join across layers.
    layers = (GATE, LIG, LISD, SDT, V0, M1, V1, M2, V2, M3, V3, M4)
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
    for via, below, above in ((V0, [LIG, LISD], M1), (V1, [M1], M2), (V2, [M2], M3), (V3, [M3], M4)):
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
    netlist = list(cell_devices())
    right = size * X + SIDE
    if decoded:
        bind_drivers(size, bind, node, at_point)
        wanted.update(word_devices(size))
    if columns:
        if not tapped:
            raise ValueError('Column circuits require supply and body contacts')
        bind(node(M3, LEFT + 216, 0), ('eval',))
        bind(node(M3, right + 324, 0), ('we',))
        netlist_columns = list(column_devices())
        for bit in range(size):
            for signal, x, y in [('sense', LEFT + 20, 270), ('din', right + 628, 396), ('dinb', right + 628, 45),
                                 ('Xwb_mid', right + 108, 315), ('Xw_mid', right + 432, 315)]:
                level = bit * Y + (Y - y if bit % 2 else y)
                bind(node(M2, x, level), (signal, bit))
            for side, *spec in netlist_columns:
                wanted[side, bit, *spec] += 1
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
        data = ('sense', 'din', 'dinb') if columns else ('rbl', 'wbl', 'wblb')
        indexed = data if decoded else (*data, 'rwl', 'wwl')
        expected = Counter((signal, i) for signal in indexed for i in range(size))
        if decoded:
            codes = {4 * p + ((row >> (2 * p)) & 3) for row in range(size) for p in range(3)}
            for port in 'rw':
                expected.update({('vctrl', port): 2, ('pulse', port): 1})
                expected.update(('pre', port, code) for code in codes)
        if columns:
            expected.update([('eval',), ('we',)])
        expected.update({('vdd',): 2, ('vss',): 2})
        supplies = set()
        for label in tile.labels:
            match = re.fullmatch(r'(RBL|SENSE|DINB?|WBLB?|RWL|WWL)\[(\d+)\]', label.text)
            x, y = (round(v * 1000, 2) for v in label.origin)
            if match:
                signal = match[1].lower()
                target = (signal, int(match[2]))
                if signal.endswith('wl'):
                    edge = y > size * Y if signal == 'rwl' else y < 0
                    layer = M3
                else:
                    if signal in ('sense', 'rbl'):
                        edge = x < (-SIDE if columns else 0)
                    else:
                        edge = x > (right if columns else size * X)
                    layer = M2
            elif columns and label.text in ('EVAL', 'WE'):
                target = (label.text.lower(),)
                edge = x < -SIDE if label.text == 'EVAL' else x > right
                layer = M3
            elif label.text in ('vdd!', 'vss!'):
                target, edge, layer = (label.text[:3],), True, M3
            elif decoded:
                target, edge, layer = driver_pin(label, x, y, size, bind, node)
            else:
                raise ValueError(f'Unexpected pin {label.text}')
            if (not edge or label.layer != layer or label.texttype != 251
                    or names.get(node(layer, x, y)) != target):
                raise ValueError(f'Wrong physical pin {label.text}')
            if target[0] in ('vss', 'vdd', 'vctrl'):
                location = target, x
                offset = 126 if target[0] == 'vss' else 90
                if x not in (-offset, size * X + offset) or location in supplies:
                    raise ValueError(f'Wrong supply pin {label.text}')
                supplies.add(location)
            expected[target] -= 1
        if any(expected.values()):
            raise ValueError('Missing or duplicated array pins')

    def net(layer, x, y):
        label = names.get(node(layer, x, y))
        if label is None:
            raise ValueError(f'Unconnected terminal at ({x},{y})')
        return label

    def terminal(layer, x, y, row, bit):
        label = net(layer, x, y)
        signal = label[0]
        scope = (row, bit) if signal in ('q', 'qb', 'mid') else (row,) if signal in ('wwl', 'rwl') else (bit,)
        if signal == 'vss0':
            scope = ((bit + 1) // 2,)
        if tapped and signal in ('vss', 'vdd', 'eval', 'we'):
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

        kind, = [name for select, name in ((NSEL, 'nmos'), (PSEL, 'pmos')) if intersect(select)]
        driver = decoded and (y < -END or y > size * Y + END)
        peripheral = driver or (columns and (x < -SIDE or x > right))
        if bool(at_point(SRAMVT, x, y)) == peripheral:
            raise ValueError(f'Wrong threshold marker at ({x},{y})')
        model = kind + ('_rvt' if peripheral else '_sram')
        if bool(at_point(NWELL, x, y)) != (kind == 'pmos'):
            raise ValueError(f'Wrong well at ({x},{y})')
        if driver:
            port, edge, sign = ('w', -END, -1) if y < 0 else ('r', size * Y + END, 1)
            index = int(sign * (y - edge) // DRIVER_HEIGHT)
            row = int(x // GROUP_WIDTH) * GROUP_ROWS + index
            tap_y = edge + sign * (index * DRIVER_HEIGHT + 135)
            if kind == 'pmos' and at_point(NWELL, x, y) != at_point(NWELL, -108, tap_y):
                raise ValueError(f'Isolated driver well at ({x},{y})')
            sides = sorted(net(SDT, x + dx, y) for dx in (-27, 27))
            actual[port, row, model, len(intersect(FIN)), net(GATE, x, y), *sides] += 1
            continue
        if peripheral:
            row, tap = (-1, -108) if x < -SIDE else (-2, size * X + 108)
            level = bit * Y + (Y - 135 if bit % 2 else 135)
            if kind == 'pmos' and at_point(NWELL, x, y) != at_point(NWELL, tap, level):
                raise ValueError(f'Isolated peripheral well at ({x},{y})')
        fins = len(intersect(FIN))
        gate = terminal(GATE, x, y, row, bit)
        sides = sorted(terminal(SDT, x + dx, y, row, bit) for dx in (-27, 27))
        actual[row, bit, model, fins, gate, *sides] += 1
    channels = 8 * size * size + (22 * size if columns else 0) + (32 * size if decoded else 0)
    if actual != wanted or actual.total() != channels:
        raise ValueError(f'Device mismatch. Unexpected {(actual - wanted).most_common(2)} '
                         f'missing {(wanted - actual).most_common(2)}')
    return actual.total()


def verify_core(core, *, tapped=False, columns=False, decoded=False):
    width, height = 64 * X, 64 * Y
    right = width + SIDE
    sites = core.get_polygons(layer=BOUNDARY, datatype=0)
    expected = Counter((x, y, x + X, y + Y) for x in range(0, width, X) for y in range(0, height, Y))
    if tapped:
        end = END + (DRIVER_DEPTH if decoded else 0)
        expected[LEFT if columns else -SIDE, -end, right + (WRITE_WIDTH if columns else 0), height + end] = 1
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
            ground = x in (-126, width + 126)
            end = END + DRIVER_DEPTH - 36 if decoded and ground else 40
            wordlines[x - 9, -end, x + 9, height + end] += 1
    if columns:
        for x in (LEFT + 216, right + 324):
            wordlines[x - 9, -40, x + 9, height + 40] += 1
    for i in range(64):
        def offset(pitch, location):
            return i * pitch + (pitch - location if i % 2 else location)
        for track in (42, 78):
            x = offset(X, track)
            end = END + ((i % GROUP_ROWS) * DRIVER_HEIGHT + 333 if decoded else 0)
            bottom = end if tapped and track == 42 else 40
            top = end if tapped and track == 78 else 40
            wordlines[x - 9, -bottom, x + 9, height + top] += 1
        if columns:
            for x, y0 in ((LEFT + 162, 210), (right + 288, 30)):
                lo, hi = sorted((offset(Y, y0), offset(Y, 411)))
                wordlines[x - 9, lo, x + 9, hi] += 1
            y = offset(Y, 225)
            rails[LEFT + 90, y - 9, LEFT + 286, y + 9] += 1
            for start, end, track in ((83, 304, 45), (407, 648, 45), (272, 648, 396),
                                      (105, 462, 245), (90, 232, 315), (414, 556, 315)):
                y = offset(Y, track)
                rails[right + start, y - 9, right + end, y + 9] += 1
        for track in (36, 83.5, 135, 186.5, 234, 360, 396):
            y = offset(Y, track)
            write = track in (83.5, 186.5)
            left = 26 if write else SIDE if tapped else 27
            if columns and track in (135, 360, 396):
                left = -LEFT - (146 if track == 396 else 90)
            extension = 26 if write else 27
            if tapped and track != 396:
                extension = SIDE
            if columns:
                extension += {83.5: 286, 186.5: 610, 135: 556, 360: 504}.get(track, 0)
            rails[-left, y - 9, width + extension, y + 9] += 1

    def crosses_core(bounds):
        return bounds[1] < height and bounds[3] > 0

    if Counter(b for b in map(box, vertical) if crosses_core(b)) != wordlines:
        raise ValueError('M3 wordline discontinuity or short')
    if Counter(b for b in map(box, horizontal) if crosses_core(b) and b[2] - b[0] > X) != rails:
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
    parser.add_argument('--columns', action='store_true', help='attach precharge, sense and write circuits')
    parser.add_argument('--decoded', action='store_true', help='include columns, final decoders and wordline drivers')
    parser.add_argument('--drc', type=Path, help='also run the pinned public KLayout ASAP7 deck')
    parser.add_argument('--klayout', default='klayout', help='KLayout on PATH or absolute executable path')
    args = parser.parse_args()
    columns = args.columns or args.decoded
    if args.output and (args.output.exists() or args.output.is_symlink()):
        parser.error('Output already exists')
    cell = build_cell()
    (ROOT / '.artifacts').mkdir(exist_ok=True)
    # Reopen a real GDS to exercise reflection, repetition vectors and grid quantization.
    with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as scratch:
        path = Path(scratch) / 'tile.gds'
        lib = gdstk.Library(precision=0.25e-9)
        large = terminate(tile(cell, 64, 64), 64, 64)
        if columns:
            attach_columns(large, 64)
        if args.decoded:
            attach_rows(large, 64)
        lib.add(large, *large.dependencies(True))
        lib.write_gds(path)
        core, = gdstk.read_gds(path).top_level()
        verify_core(core, tapped=True, columns=columns, decoded=args.decoded)
        count = verify_tile(core, tapped=True, size=64, columns=columns, decoded=args.decoded)
        if args.drc:
            run_drc(args.klayout, args.drc, path, core.name)
        if args.output:
            with args.output.open('xb') as output:
                output.write(path.read_bytes())
    net_area = 256 * 64 * X * Y / 1e6
    print(f'{count} transistor channels matched. Cell pitch {X} x {Y} nm. Net array area {net_area:.3f} um^2.')
    width = 64 * X + 2 * SIDE + (READ_WIDTH + WRITE_WIDTH if columns else 0)
    height = 64 * Y + 2 * END + (2 * DRIVER_DEPTH if args.decoded else 0)
    area = 4 * width * height / 1e6
    print('4096 sites, 128 wordlines, 4 supply straps and 448 horizontal rails checked.')
    if args.decoded:
        print('192 data pins, 24 predecode terms, two pulses and 128 final row drivers checked.')
    else:
        print('320 indexed signal pins traced to their owning rows and bit positions.')
    if columns:
        print('64 precharges, 64 sense inverters, 128 write NANDs and shared EVAL / WE checked.')
    print(f'Four subarray boundaries {area:.3f} um^2 before remaining peripherals.')


if __name__ == '__main__':
    main()
