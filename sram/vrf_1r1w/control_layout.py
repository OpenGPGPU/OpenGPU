"""Final register-file controls. Layout dimensions are nm."""

import math
from collections import defaultdict
from dataclasses import dataclass

import gdstk

from column_io import LEFT, WRITE_WIDTH, via
from control_cells import body, logic
from datapath import INPUT_WIDTH, NOR, OUTPUT_WIDTH, datapath
from layout import BOUNDARY, END, M3, M4, M5, NSEL, PSEL, SIDE, V2, V3, V4, X, Y, rect
from vrf_array import BANKS, array
from wordlines import DRIVER_DEPTH, bus_y

LOW = LEFT - OUTPUT_WIDTH
PITCH = 64 * X + SIDE + WRITE_WIDTH - LEFT
RIGHT = LEFT + BANKS * PITCH
HIGH = RIGHT + INPUT_WIDTH
SPAN = HIGH - LOW
GAP = END + DRIVER_DEPTH + 162
TIERS = 3
# Allow for the outer gate cuts and align to the 54 x 270 nm ASAP7 site.
END_PAD = GAP + TIERS * Y + 54
BOUNDING_BOX = (LOW, -END_PAD, HIGH, 64 * Y + END_PAD)
OFFSET = (-LOW / 1000, END_PAD / 1000)
MACRO = 'gpu_vrf256x64'


@dataclass(frozen=True)
class Gate:
    name: str
    kind: str
    f: int
    signals: tuple

    def layout(self):
        return logic(self.kind, self.f)


def expand(line):
    """Map the SPICE instances to folded gates, with adjacent master and slave latches."""
    inst, *args = line.split()
    name = inst[1:]
    params = {}
    while '=' in args[-1]:
        key, value = args.pop().split('=')
        params[key] = int(value)
    kind = args.pop()
    if args[-2:] != ['vctrl', 'vss']:
        raise ValueError(line)
    nodes = tuple(args[:-2])

    def gate(suffix, primitive, fins, *signals):
        return Gate(name + suffix, primitive, fins, signals)

    if kind in ('inv', 'delay_inv', 'nand2'):
        return [gate('', kind, params.get('f', 2), *nodes)]
    if kind in ('and2', 'read_pulse', 'write_pulse'):
        a, b, y = nodes
        pulse = kind != 'and2'
        return [
            gate('_Xand', 'nand2', 10 if pulse else params['front'], a, b, name + '_yb'),
            gate('_Xbuf', kind + '_inv' if pulse else 'inv', 0 if pulse else params['f'], name + '_yb', y),
        ]
    if kind == 'posedge':
        d, clk, clkb, q = nodes
        return [
            gate('_Xm', 'latch', 0, d, clkb, clk, name + '_m'),
            gate('_Xs', 'latch', 0, name + '_m', clk, clkb, q),
        ]
    if kind == 'phase_start':
        re, we, clk, clkb, first = nodes
        return [
            gate('', 'nor', 4, re, we, name + '_idle'),
            gate('_Xany', 'inv', 2, name + '_idle', name + '_request'),
            gate('_Xarm', 'latch', 0, name + '_request', clkb, clk, name + '_active'),
            gate('_Xstart', 'nand2', 4, clk, name + '_active', first),
        ]
    raise ValueError(line)


def schedules():
    # Keep each port on its own side. The read side also holds the clock
    # chain and capture logic. Each position is in order of increasing x.
    cells = {
        line.split()[0][1:]: expand(line)
        for line in array(slice_view=True)
        if line.startswith('X')
        and not line.startswith(('Xbit', 'Xcol', 'Xdinb', 'Xdata', 'Xout'))
        and ' word drive=' not in line
    }

    def pair(p, i):
        yield from (f'{p}inv{i * 2 + j}' for j in range(2))
        for term in range(4):
            key = f'{p}p{i}_{term}'
            yield key + 'decode'
            yield key + 'ff'
            if i < 3:
                yield key + 'a'
                yield key + 'b'
            yield key

    order = {}
    for p in 'rw':
        drivers = [f'{p}{i}_{suffix}' for i in range(BANKS) for suffix in ('sel', 'pulse')]
        order[p, 0] = [p + 'en', p + 'win', *drivers]
        order[p, 1] = [*pair(p, 0), *pair(p, 3), *pair(p, 1)]
        phase = ['capb', 'cap', 'sample', *(f't{i}' for i in range(1, 54)), 'fire', 'win']
        order[p, 2] = [*phase, *pair(p, 2), 'clkb'] if p == 'r' else [*pair(p, 2)]
    result = {}
    for row, names in order.items():
        result[row] = [gate for name in names for gate in cells.pop(name)]
    if cells:
        raise ValueError(f'Unplaced gates {list(cells)}')
    return result


def place():
    # Adjacent master and slave latch pins abut directly on M2.
    placed = {}
    for row, gates in schedules().items():
        x = LOW + SIDE
        items = []
        if row[1] == 0:
            items.append((x, Gate('filler', 'fill', 108, ())))
            x += 108
        for gate in gates:
            # Spread bank selects to keep each pulse near its own bank.
            if gate.name.endswith('_sel_Xand'):
                bank = int(gate.name[1])
                target = bank * PITCH + (486 if row[0] == 'r' else 5130)
                if target > x:
                    items.append((x, Gate('filler', 'fill', target - x, ())))
                    x = target
            if (
                items
                and gate.kind == items[-1][1].kind == 'latch'
                and items[-1][1].signals[-1] != gate.signals[0]
            ):
                items.append((x, Gate('filler', 'fill', 108, ())))
                x += 108
            items.append((x, gate))
            x += gate.layout()[1]
        spare = HIGH - SIDE - x
        if spare < 0:
            raise ValueError(f'Row {row} exceeds width by {-spare}')
        if spare:
            items.append((x, Gate('end', 'fill', spare, ())))
        placed[row] = items
    return placed


def routing(placed):
    terminals = defaultdict(lambda: defaultdict(list))
    clocks = set()
    for row, cells in placed.items():
        for start, gate in cells:
            _, _, pins = gate.layout()
            for name, (x, y) in zip(gate.signals, pins, strict=True):
                if name == gate.name[:-3] + '_m' and gate.kind == 'latch':
                    continue
                terminals[name][row].append((start + x, y))
                if gate.kind == 'latch' and x in (162, 486):
                    clocks.add((row, start + x))

    # Vertical inter-row nets and escape pins on M5.
    xs = {}
    external = {}
    addr = [f'{p}a{b}' for p in 'rw' for b in range(8)]
    for port in 'rw':
        for code in range(12):
            name = f'{port}p{code // 4}_{code % 4}'
            external[name] = ('pre', port, code)
        for bank in range(BANKS):
            for signal in ('sel', 'pulse'):
                name = f'{port}{bank}_{signal}'
                external[name] = (signal, port, bank)
    for name in ('clk', 'clkb', 'cap', 'capb'):
        external[name] = ('edge', 'r', name)

    def assign(name, loc, lo=LOW + 36, hi=HIGH - 36):
        options = (
            x for x in range(-1908, HIGH, 24) if lo <= x <= hi and all(abs(x - t) >= 72 for t in xs.values())
        )
        xs[name] = min(options, key=lambda x: abs(x - loc))

    for name, loc in [
        ('cap', LEFT - NOR - 486),
        ('capb', LEFT - NOR - 162),
        ('clk', RIGHT + 1536),
        ('clkb', RIGHT + 1300),
        ('re', -1458),
        ('we', -1260),
        ('req', -270),
    ]:
        assign(name, loc)
    for p in 'rw':
        for bank in range(BANKS):
            base = PITCH * bank
            assign(f'{p}{bank}_sel', base + (-378 if p == 'r' else 7398))
    for name, nodes in terminals.items():
        if name in xs or (len(nodes) == 1 and name not in external and name not in addr):
            continue
        x0 = list(nodes.values())[0][0][0]
        if 'p3_' in name:
            x0 = list(nodes.values())[-1][0][0]
        # Opposite bank-select terms never cross the data path. Share the
        # x coordinate on the read and write edges to avoid a lateral detour.
        if name.startswith('wp3_') and ('r' + name[1:]) in xs:
            xs[name] = xs['r' + name[1:]]
            continue
        if name in external and external[name][0] == 'pulse':
            _, p, bank = external[name]
            assign(name, x0, PITCH * bank + LEFT + 36, PITCH * bank + 6048)
        elif name in external and external[name][0] == 'pre':
            assign(name, x0, LEFT + 36, RIGHT - 36)
        else:
            assign(name, x0)
    rownets = defaultdict(list)
    for name, nodes in terminals.items():
        for row, points in nodes.items():
            positions = [x for x, y in points]
            if name in xs:
                positions.append(xs[name])
            lo, hi = min(positions) - 24, max(positions) + 24
            # REQ reaches the second capture input. Extend its M4 run
            # left for 72 nm of parallel overlap with the adjacent CAPB.
            if row == ('r', 2) and name == 'req':
                lo -= 144
            rownets[row].append((lo, hi, name, points))
    routes = {}
    # Color the horizontal intervals on eight M4 tracks in each tier.
    for row, intervals in rownets.items():
        tracks = []
        for lo, hi, name, points in sorted(intervals):
            free = next((i for i, last in enumerate(tracks) if last + 48 <= lo), len(tracks))
            if free == len(tracks):
                tracks.append(0)
            tracks[free] = hi
            routes[row, name] = (36 + 48 * free, lo, hi, points)
        if len(tracks) > 8:
            raise ValueError(f'Too many M4 tracks for row {row}')
    return routes, xs, external, clocks


def supply_stripes(block, occupied):
    """Bring each rail to M5 twice per bank without crossing signal trunks."""
    # Feed near the centre of each group of 32 rows, leaving one unused
    # track between supplies. Align to CLK at the block's lower-left origin.
    for bank in range(BANKS):
        for half in range(2):
            lo = bank * PITCH + half * 32 * X
            hi = lo + 32 * X
            tracks = (
                x
                for x in range(LOW + 12, HIGH, 48)
                if lo + 96 < x < hi - 96 and all(abs(x - other) >= 192 for other in occupied)
            )
            center = min(tracks, key=lambda x: abs(x - (lo + hi) / 2))
            for dx, name in ((-96, 'vdd!'), (0, 'vss!'), (96, 'vctrl!')):
                x = center + dx
                block.add(rect(M5, x - 12, -204, x + 12, 64 * Y + 204))
                block.add(gdstk.Label(name, (x / 1000, 32 * Y / 1000), layer=M5, texttype=251))
                for label in block.labels:
                    if label.layer == M4 and label.text == name:
                        y = round(label.origin[1] * 1000)
                        block.add(rect(V4, x - 12, y - 12, x + 12, y + 12))


def controller():
    """Assemble the single-clock 256 x 64 prototype with shared M5 trunks."""
    logic.cache_clear()
    block = gdstk.Cell(MACRO)
    length = 64 * Y
    placed = place()
    routes, xs, external, clocks = routing(placed)
    base = datapath()
    block.add(gdstk.Reference(base))
    for pin in base.labels:
        if pin.text.startswith(('DIN[', 'DOUT[')):
            block.add(pin.copy())
        elif pin.text in ('vdd!', 'vss!', 'vctrl!'):
            block.add(gdstk.Label(pin.text, ((LOW + 24) / 1000, pin.origin[1]), layer=M4, texttype=251))
    block.add(rect(BOUNDARY, *BOUNDING_BOX))
    contacts = body()

    def m4via(x, y):
        block.add(rect(V3, x - 9, y - 12, x + 9, y + 12))

    def m5via(x, y):
        block.add(rect(V4, x - 12, y - 12, x + 12, y + 12))

    groups = defaultdict(list)
    for (port, tier), row in placed.items():
        sign = 1 if port == 'r' else -1
        edge = length if port == 'r' else 0
        offset = edge + sign * (GAP + tier * Y)
        for x, gate in row:
            cell, _, _ = gate.layout()
            block.add(gdstk.Reference(cell, origin=(x / 1000, offset / 1000), x_reflection=sign < 0))
        for x, mirror in ((LOW + SIDE, True), (HIGH - SIDE, False)):
            block.add(
                gdstk.Reference(
                    contacts,
                    origin=(x / 1000, offset / 1000),
                    rotation=math.pi if mirror else 0,
                    x_reflection=mirror ^ (sign < 0),
                )
            )
        if tier == 0:
            lo, hi = sorted((offset - sign * 27, offset))
            block.add(
                rect(NSEL, LOW + 108, lo, HIGH - 108, hi),
                rect(PSEL, LOW, lo, LOW + 108, hi),
                rect(PSEL, HIGH - 108, lo, HIGH, hi),
            )
            for dx in (90, 126):
                for x in (LOW + SIDE - dx, HIGH - SIDE + dx):
                    start = 144 if dx == 90 else 0
                    lo3, hi3 = sorted((edge + sign * start, offset + sign * (TIERS * Y - 20)))
                    block.add(rect(M3, x - 9, lo3, x + 9, hi3))
            sx = LOW + SIDE - 90
            sy = edge + sign * 180
            block.add(rect(M4, LOW, sy - 12, LEFT, sy + 12))
            m4via(sx, sy)
    for ((port, tier), name), (track, lo, hi, points) in routes.items():
        sign = 1 if port == 'r' else -1
        edge = length if port == 'r' else 0
        offset = edge + sign * (GAP + tier * Y)
        y = offset + sign * track
        block.add(rect(M4, lo, y - 12, hi, y + 12))
        for x, local in points:
            pin = offset + sign * local
            if ((port, tier), x) in clocks:
                # Latch enable fingers use the upper and lower gate contacts.
                levels = [pin, y, offset + sign * 396]
            else:
                levels = [pin, y]
                via(block, V2, x, pin)
            block.add(rect(M3, x - 9, min(levels) - 18, x + 9, max(levels) + 18))
            m4via(x, y)
        if name in xs:
            groups[name].append(y)
    for name, (kind, p, i) in external.items():
        sign = 1 if p == 'r' else -1
        edge = length if p == 'r' else 0
        if kind == 'pre':
            y = edge + sign * (END + bus_y(i))
        elif kind == 'pulse':
            y = edge + sign * (END + bus_y(12))
        elif name in ('clk', 'clkb'):
            y = length + (36 if name == 'clk' else 108)
        else:
            if name in ('cap', 'capb'):
                x = LEFT - NOR - (486 if name == 'cap' else 162)
            else:
                x = i * PITCH + (-378 if p == 'r' else 7398)
            y = edge + sign * 12
            m4via(x, y)
            block.add(rect(M4, min(xs[name], x) - 24, y - 12, max(xs[name], x) + 24, y + 12))
        groups[name].append(y)
    pins = {f'{p}a{b}': f'{p.upper()}A[{b}]' for p in 'rw' for b in range(8)}
    pins.update(clk='CLK', re='RE', we='WE')
    for name, levels in groups.items():
        x = xs[name]
        for y in levels:
            m5via(x, y)
        lo, hi = min(levels) - 24, max(levels) + 24
        if name in pins:
            if name.startswith('w'):
                lo = -END_PAD
                y = lo + 24
            else:
                hi = length + END_PAD
                y = hi - 24
            block.add(gdstk.Label(pins[name], (x / 1000, y / 1000), layer=M5, texttype=251))
        block.add(rect(M5, x - 12, lo, x + 12, hi))
    supply_stripes(block, xs.values())
    # Keep the GDS and the routing abstract at the same lower-left origin.
    return block.copy(MACRO, translation=OFFSET)
