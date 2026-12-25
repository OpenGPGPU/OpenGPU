"""Check the VRF ports, supplies and transistor connections of the single-clock 256 x 64 layout."""

from collections import Counter

from check_banks import check_gds, point
from check_ports import verify_datapath
from control_layout import (
    BOUNDING_BOX,
    GAP,
    HIGH,
    LOW,
    MACRO,
    OFFSET,
    PITCH,
    controller,
    place,
)
from extract_layout import Geometry, boolean
from layout import (
    ACTIVE,
    BOUNDARY,
    GATE,
    LVT,
    M2,
    M3,
    M4,
    M5,
    NSEL,
    NWELL,
    PSEL,
    SDT,
    SLVT,
    SRAMVT,
    V2,
    V3,
    V4,
    X,
    Y,
    box,
    rect,
)
from layout_spice import subcircuit
from vrf_array import array, ports


def expand_control(words, prefix, env, parameters):
    """Expand the actual SPICE element without relying on layout folding choices."""

    def num(raw):
        return parameters[raw[1:-1]] if raw.startswith('{') else int(raw)

    def wire(n):
        return env.get(n, prefix + '_' + n)

    if words[0].startswith('N'):
        _, d, g, s, b, model, length, fins = words
        if (
            length != 'l=21n'
            or model not in ('pmos_rvt', 'nmos_rvt', 'pmos_lvt', 'nmos_lvt')
            or wire(b) != ('vctrl' if model.startswith('pmos_') else 'vss')
        ):
            raise ValueError('Unexpected control device')
        count = fins.removeprefix('nfin=')
        n = 2 * parameters['f'] if count == '{2*f}' else num(count)
        yield (model, wire(g), *sorted((wire(s), wire(d)))), n
        return
    name, *args = words
    path = (prefix + '_' if prefix else '') + (name if prefix else name[1:])
    params = {}
    while '=' in args[-1]:
        key, val = args.pop().split('=')
        params[key] = num(val)
    kind = args.pop()
    header, lines = subcircuit(kind)
    if 'params:' in header:
        idx = header.index('params:')
        for p in header[idx + 1 :]:
            k, v = p.split('=')
            params.setdefault(k, int(v))
        header = header[:idx]
    pins = dict(zip(header, (wire(a) if prefix else a for a in args), strict=True))
    for row in lines:
        yield from expand_control(row, path, pins, params)


def expected_controls():
    totals = Counter()
    count = 0
    for line in array(slice_view=True):
        if (
            line.startswith('X')
            and not line.startswith(('Xbit', 'Xcol', 'Xdinb', 'Xdata', 'Xout'))
            and ' word drive=' not in line
        ):
            for key, f in expand_control(line.split(), '', {}, {}):
                totals[key] += f
                count += 1
    if count != 1120:
        raise ValueError(f'Unexpected schematic control inventory {count}')
    return totals


def check_pins(top, data):
    pins = Counter()
    for pin in data.labels:
        x, y = point(pin)[:2]
        if pin.text.startswith(('DIN[', 'DOUT[')):
            pins[pin.text, pin.layer, x, y] += 1
        elif pin.text.endswith('!'):
            pins[pin.text, M4, LOW + 24, y] += 1
    signals = {f'{p}A[{i}]' for p in 'RW' for i in range(8)} | {'RE', 'WE', 'CLK'}
    supplies = {
        (name, bank, half) for name in ('vdd!', 'vctrl!', 'vss!') for bank in range(4) for half in range(2)
    }
    (_, lo, _, hi) = BOUNDING_BOX
    for pin in top.labels:
        if pin.texttype != 251:
            raise ValueError('Wrong macro pin purpose')
        if pin.text in signals:
            signals.remove(pin.text)
            y = lo + 24 if pin.text.startswith('W') else hi - 24
            pins[pin.text, M5, point(pin)[0], y] += 1
        elif pin.layer == M5 and pin.text.endswith('!'):
            x = point(pin)[0]
            bank, local = divmod(x, PITCH)
            key = pin.text, bank, local // (32 * X)
            if key not in supplies or (x - LOW) % 48 != 12:
                raise ValueError('Wrong supply stripe')
            supplies.remove(key)
            pins[pin.text, M5, x, 32 * Y] += 1
    if signals or supplies or Counter((p.text, p.layer, *point(p)[:2]) for p in top.labels) != pins:
        raise ValueError('Missing, duplicated or misplaced macro pin')
    if {pin_net(p.text) for p in top.labels} != set(ports(64)):
        raise ValueError('Macro pins differ from SPICE interface')


def pin_net(name):
    return 'vcore' if name == 'vdd!' else name.lower().removesuffix('!').replace('[', '').replace(']', '')


def check_boundary(top):
    boundary = [p for p in top.polygons if p.layer == BOUNDARY]
    x0, y0, x1, y1 = BOUNDING_BOX
    if (
        len(boundary) != 1
        or box(boundary[0]) != BOUNDING_BOX
        or box(top) != BOUNDING_BOX
        or abs(boundary[0].area() * 1e6 - (x1 - x0) * (y1 - y0)) > 1e-3
        or (x1 - x0) % 54
        or (y1 - y0) % 270
    ):
        raise ValueError('Wrong macro boundary or overhanging geometry')
    if top.paths or any(
        p.datatype or p.layer not in (BOUNDARY, NSEL, PSEL, V2, M3, V3, M4, V4, M5) for p in top.polygons
    ):
        raise ValueError('Unexpected macro routing')


def verify_macro(block, routed=None):
    if block.name != MACRO:
        raise ValueError('Wrong macro top cell')
    # Return to the local bitcell coordinates used for the device checks.
    top = block.copy('local', translation=tuple(-v for v in OFFSET))
    check_boundary(top)
    macro = top.copy('controls_check')
    (ref,) = [r for r in macro.references if r.cell.name == 'gpu_vrf8t_256x64_ports']
    if (
        ref.rotation
        or ref.x_reflection
        or ref.repetition.size
        or ref.magnification != 1
        or any(round(v * 1000, 2) for v in ref.origin)
    ):
        raise ValueError('Invalid data block placement')
    data = ref.cell
    macro.remove(ref)
    if data.get_polygons(layer=LVT, datatype=0) or top.get_polygons(layer=SLVT, datatype=0):
        raise ValueError('Unexpected low threshold on data path or SLVT in macro')
    check_pins(top, data)
    count = verify_controls(macro, data, routed)
    return count + verify_datapath(data)


def verify_controls(macro, data, routed=None):
    # Bring the interface layers into the control extraction. Lower layers
    # are checked once in the data path and separated by the end strips.
    for layer in (M3, V3, M4):
        macro.add(*data.get_polygons(layer=layer, datatype=0))
    geo = Geometry(macro)

    def bind(layer, x, y, wire):
        geo.bind(geo.node(layer, x, y), wire)

    for label in macro.labels:
        x, y = point(label)[:2]
        if label.layer == M2:  # DOUT is checked inside the datapath.
            continue
        wire = pin_net(label.text)
        bind(label.layer, x, y, wire)
        if label.layer == M5 and label.text.endswith('!'):
            # All crossings must be contacted, even when neighboring
            # stripes would keep the rail connected after a missing via.
            for pin in data.labels:
                if pin.text == label.text:
                    level = point(pin)[1]
                    bind(M4, x, level, wire)
                    bind(V4, x, level, wire)
                    bind(M5, x, level, wire)
        elif label.layer == M5:
            bind(M5, x, y + (23 if y > 0 else -23), wire)

    # Prevent a misplaced control or supply connection to a shared data bus.
    (memory,) = [r.cell for r in data.references if r.origin == (0, 0)]
    for label in memory.labels:
        if label.text.startswith(('DIN', 'SENSE')):
            bind(M4, *point(label)[:2], label.text)

    for label in data.labels:
        name = label.text.lower()
        if name.startswith(('din[', 'dout[')):
            continue
        if name.endswith(']'):
            key, n = name[:-1].split('[')
            if key in ('rpre', 'wpre'):
                wire = f'{key[0]}p{int(n) // 4}_{int(n) % 4}'
            elif key in ('rpulse', 'wpulse'):
                wire = f'{key[0]}{n}_pulse'
            elif key in ('we', 'eval'):
                wire = ('w' if key == 'we' else 'r') + n + '_sel'
            else:
                raise ValueError(name)
        else:
            wire = pin_net(label.text)
        bind(label.layer, *point(label)[:2], wire)
    lvt_masks = []
    for (port, tier), cells in place().items():
        sign = 1 if port == 'r' else -1
        base = (64 * Y if port == 'r' else 0) + sign * (GAP + tier * Y)
        for left, gate in cells:
            _, width, pins = gate.layout()
            if gate.kind in ('delay_inv', 'write_pulse_inv'):
                lo, hi = sorted((base, base + sign * Y))
                lvt_masks.append(rect(LVT, left, lo, left + width, hi))
            for (dx, dy), wire in zip(pins, gate.signals, strict=True):
                bind(M2, left + dx, base + sign * dy, wire)
            if gate.kind in ('nand2', 'nor'):
                level = 315 if gate.kind == 'nand2' else 135
                bind(SDT, left + 108, base + sign * level, gate.name + '_mid')
            if gate.kind == 'latch':
                bind(M2, left + 108, base + sign * 225, gate.name + '_gated')
                bind(M2, left + 270, base + sign * 270, gate.name + '_qb')

        for x, side in ((LOW + 54, 1), (HIGH - 54, -1)):
            for dy, name, dx, select in ((135, 'vctrl', 18, NSEL), (360, 'vss', -18, PSEL)):
                y = base + sign * dy
                if (
                    not geo.at_point(ACTIVE, x, y)
                    or not geo.at_point(select, x, y)
                    or bool(geo.at_point(NWELL, x, y)) != (name == 'vctrl')
                ):
                    raise ValueError(f'Bad control tap at ({x},{y})')
                bind(SDT, x, y, name)
                bind(V2, x + side * dx, y, name)
    # A marker that merely covers a channel center could miss an outer fin.
    if len(lvt_masks) != 56 or boolean(geo.shapes[LVT], lvt_masks, 'xor'):
        raise ValueError('Wrong control threshold coverage')
    # Compare parallel fingers by total fin count for each terminal tuple.
    actual = Counter()
    count = 0
    for x, y, kind, fins in geo.channels():
        if not fins:
            raise ValueError('Missing control fin')
        if geo.at_point(SRAMVT, x, y):
            raise ValueError('Unexpected control threshold')
        threshold = '_lvt' if geo.at_point(LVT, x, y) else '_rvt'
        if kind == 'pmos' and geo.at_point(NWELL, x, y) != geo.at_point(NWELL, HIGH - 54, y):
            raise ValueError(f'Bad control well {x} {y}')
        k = (kind + threshold, geo.net(GATE, x, y), *sorted(geo.net(SDT, x + dx, y) for dx in (-27, 27)))
        actual[k] += fins
        count += 1
    wanted = expected_controls()
    if actual != wanted:
        raise ValueError(
            f'Unexpected {(actual - wanted).most_common(4)} missing {(wanted - actual).most_common(4)}'
        )

    if count != 2462:
        raise ValueError(f'Unexpected number of control channels {count}')
    if routed is not None:
        for route in geo.routes():
            routed(*route)
    return count


if __name__ == '__main__':
    count = check_gds(__doc__, controller, verify_macro)
    print(f'{count} transistor channels. Checked all four banks, data registers, controls and macro pins.')
