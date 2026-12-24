"""Trace the registered data inputs and four-way read latches across the actual bank buses."""
from collections import Counter
import math

from check_banks import check_gds, landing, point, tracks, verify_banks
from column_io import LEFT, WRITE_WIDTH
from datapath import GAP, INPUT_WIDTH, LATCH, NOR, OUTPUT_WIDTH, REGISTER_WIDTH, datapath
from extract_layout import Geometry
from layout import (ACTIVE, BOUNDARY, END, GATE, M2, M3, M4, NSEL, NWELL, PSEL,
                    SDT, SIDE, SRAMVT, V2, V3, X, Y, box)
from layout_spice import subcircuit
from vrf_array import BANKS, array
from wordlines import DRIVER_DEPTH


def expand_gates(kind, nodes, prefix, parameter=None):
    """Expand latch and inverter primitives with their actual port ordering."""
    header, lines = subcircuit(kind)
    if 'params:' in header:
        if parameter is None:
            parameter = int(header[-1].removeprefix('f='))
        header = header[:header.index('params:')]
    nets = dict(zip(header, nodes, strict=True))

    def wire(n):
        return nets.get(n, prefix + '_' + n)

    for parts in lines:
        if parts[0].startswith('X'):
            name, *signals = parts
            raw = signals.pop()[2:] if signals[-1].startswith('f=') else None
            f = parameter if raw == '{f}' else (int(raw) if raw else None)
            nested = signals.pop()
            yield from expand_gates(nested, [wire(s) for s in signals], prefix + '_' + name, f)
            continue
        _, d, g, s, body, model, length, fins = parts
        if (length != 'l=21n' or model not in ('pmos_rvt', 'nmos_rvt')
                or wire(body) not in (('vctrl', 'vcore') if model == 'pmos_rvt' else ('vss',))):
            raise ValueError('Invalid data path device')
        f = parameter if fins == 'nfin={f}' else int(fins.removeprefix('nfin='))
        yield model, f, wire(g), *sorted((wire(s), wire(d)))


def port_devices(size):
    """Expand the instances of the generated register file, including the clock polarities."""
    inputs, outputs = Counter(), Counter()
    for line in array():
        if not line.startswith(('Xdata', 'Xdinb', 'Xout')):
            continue
        instance, *args = line.split()
        count = int(args.pop()[2:]) if args[-1].startswith('f=') else None
        kind = args.pop()
        prefix = next(p for p in ('Xdata', 'Xdinb', 'Xout') if instance.startswith(p))
        bit = int(instance[len(prefix):])
        if bit >= size:
            continue
        if prefix == 'Xout':
            outputs.update(expand_gates(kind, args, f'out{bit}', count))
        else:
            inputs.update(expand_gates(kind, args, f'ff{bit}', count))
    if inputs.total() != 18 * size or outputs.total() != 18 * size:
        raise ValueError('Unexpected number of data devices')
    return inputs, outputs


def verify_input(block, size, wanted):
    geo = Geometry(block)

    def bind(layer, x, y, name):
        geo.bind(geo.node(layer, x, y), name)

    edge = GAP + REGISTER_WIDTH
    for clock, level in (('clk', 36), ('clkb', 108)):
        bind(M4, INPUT_WIDTH - 24, size * Y + level, clock)
    for y in (-180, size * Y + 180):
        bind(M3, edge + 90, y, 'vctrl')
    for bit in range(size):
        base = bit * Y
        bind_taps(geo, edge, base, 'vctrl')
        bind(M4, 20, base + 396, 'vss')
        bind(M4, INPUT_WIDTH - 24, base + 252, f'din{bit}')
        bind(M4, 20, base + (60 if bit % 2 else 348), f'd{bit}')
        bind(M4, 20, base + (348 if bit % 2 else 60), f'd{bit}b')
        bind(M2, GAP + LATCH, base + 315, f'ff{bit}_m')
        for i, pair in enumerate(('Xm', 'Xs')):
            offset = GAP + LATCH * i
            bind(M2, offset + 108, base + 225, f'ff{bit}_{pair}_gated')
            bind(M2, offset + 270, base + 270, f'ff{bit}_{pair}_qb')
    return compare_devices(geo, wanted, edge)


def bind_taps(geo, edge, base, supply):
    for level, dx, net in ((135, 90, supply), (360, 126, 'vss')):
        x, y = edge + 108, base + level
        well = net == supply
        if (not geo.at_point(ACTIVE, x, y) or not geo.at_point(NSEL if well else PSEL, x, y)
                or bool(geo.at_point(NWELL, x, y)) != well):
            raise ValueError(f'Bad port tap at ({x},{y})')
        geo.bind(geo.node(SDT, x, y), net)
        geo.bind(geo.node(V2, edge + dx, y), net)


def compare_devices(geo, wanted, edge):
    found = Counter()
    for x, y, kind, fins in geo.channels():
        if geo.at_point(SRAMVT, x, y):
            raise ValueError('Wrong threshold in register')
        if kind == 'pmos' and geo.at_point(NWELL, x, y) != geo.at_point(NWELL, edge + 108, int(y // Y) * Y + 135):
            raise ValueError('Isolated register well')
        sides = sorted(geo.net(SDT, x + dx, y) for dx in (-27, 27))
        found[kind + '_rvt', fins, geo.net(GATE, x, y), *sides] += 1
    if found != wanted:
        raise ValueError(f'Unexpected {(found - wanted).most_common(2)}, missing {(wanted - found).most_common(2)}')
    return found.total()


def verify_output(block, size, wanted):
    geo = Geometry(block)

    def bind(layer, x, y, name):
        geo.bind(geo.node(layer, x, y), name)

    edge = NOR + LATCH
    for clock, x in (('cap', 486), ('capb', 162)):
        bind(M3, NOR + x, size * Y + 30, clock)
    for bit in range(size):
        base = bit * Y
        bind_taps(geo, edge, base, 'vcore')
        for level, supply in ((108, 'vcore'), (396, 'vss')):
            bind(M4, 20, base + level, supply)
        sources = [f'sense{bank}_{bit}' for bank in range(BANKS)]
        for i, name in enumerate(sources):
            bind(M4, 20, base + 156 + 48 * i, name)
        for i in range(3):
            bind(SDT, 108 + 54 * i, base + 135, f'out{bit}_s{i}')
        for node, x, y in (('yb', 54, 225), ('y', NOR, 315), ('Xhold_gated', NOR + 108, 225),
                           ('Xhold_qb', NOR + 270, 270)):
            bind(M2, x, base + y, f'out{bit}_{node}')
        bind(M2, OUTPUT_WIDTH - 24, base + 315, f'dout{bit}')
    return compare_devices(geo, wanted, edge)


def verify_datapath(block, size=64):
    """Verify the three child blocks and only allow M4 continuations at their seams."""
    right = LEFT + BANKS * (size * X + SIDE + WRITE_WIDTH - LEFT)
    height = size * Y
    x = right + GAP + REGISTER_WIDTH + 90
    depth = END + DRIVER_DEPTH
    intended = Counter([(BOUNDARY, (LEFT - OUTPUT_WIDTH, -depth, right + INPUT_WIDTH, height + depth))])
    for y in (-180, height + 180):
        intended[V3, (x - 9, y - 12, x + 9, y + 12)] += 1
        intended[M4, (right, y - 12, x + 24, y + 12)] += 1
    if (len(block.references) != 3 or block.paths or any(p.datatype for p in block.polygons)
            or Counter((p.layer, box(p)) for p in block.polygons) != intended):
        raise ValueError('Unexpected top-level routing')

    children = []
    for ref, dx in zip(sorted(block.references, key=lambda r: r.origin[0]), (LEFT, 0, right), strict=True):
        mirror = dx == LEFT
        if (ref.x_reflection != mirror or ref.repetition.size or ref.magnification != 1
                or ref.rotation != (math.pi if mirror else 0)
                or tuple(round(v * 1000, 2) for v in ref.origin) != (dx, 0)):
            raise ValueError('Wrong port placement')
        children.append(ref.cell)
    output, memory, write = children
    count = verify_banks(memory, size)
    inputs, outputs = port_devices(size)
    count += verify_input(write, size, inputs)
    count += verify_output(output, size, outputs)

    for cell in (output, write):
        for layer in (M2, M3):
            if any(track[0] <= 0 for track in tracks(cell, layer)):
                raise ValueError('Unexpected signal at the M4 interface')
    if any(box(p)[0] <= 0 for p in write.get_polygons(layer=NWELL, datatype=0)):
        raise ValueError('Control well not isolated from cell supply')

    buses = tracks(block, M4)
    pins = Counter()
    for pin in memory.labels:
        name = pin.text
        if name.startswith(('DIN', 'SENSE')):
            bit = int(name.split('[')[1][:-1])
            if name.startswith('SENSE'):
                y = bit * Y + 156 + int(name[5]) * 48
                pos = LEFT - 20
            else:
                y = bit * Y + (60 if bool(bit % 2) != name.startswith('DINB') else 348)
                pos = right + 20
            if landing(buses, point(pin)) != landing(buses, (pos, y, pos, y)):
                raise ValueError(f'Broken bus {name}')
        else:
            pins[name, pin.layer, point(pin)[:2]] += 1
    for bit in range(size):
        for track, end in ((108, LEFT + 20), (396, right + 20)):
            y = bit * Y + track
            landing(buses, (LEFT - 20, y, end, y))
        pins[f'DIN[{bit}]', M4, (right + INPUT_WIDTH - 24, bit * Y + 252)] += 1
        pins[f'DOUT[{bit}]', M2, (LEFT - OUTPUT_WIDTH + 24, bit * Y + 315)] += 1
    for y in (-180, height + 180):
        landing(buses, (right - 20, y, x + 9, y))
    for name, level in (('CLK', 36), ('CLKB', 108)):
        pins[name, M4, (right + INPUT_WIDTH - 24, height + level)] += 1
    for name, dx in (('CAP', 486), ('CAPB', 162)):
        pins[name, M3, (LEFT - NOR - dx, height + 30)] += 1
    if (any(p.texttype != 251 for p in block.labels)
            or Counter((p.text, p.layer, point(p)[:2]) for p in block.labels) != pins):
        raise ValueError('Missing, duplicated or misplaced datapath pin')
    return count


if __name__ == '__main__':
    count = check_gds(__doc__, datapath, verify_datapath)
    print(f'{count} transistor channels. Checked 64 edge registers, complements and four-way read latches.')
