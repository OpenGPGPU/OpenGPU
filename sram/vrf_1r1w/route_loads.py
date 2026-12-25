"""Approximate VRF interconnect using verified GDS tracks and ASAP7 layer RC."""
import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass
import hashlib
import math
from pathlib import Path

import gdstk

from check_tile import verify_core, verify_tile
from layout import M2, M3, M4, M5, X, Y
from vrf_array import BANKS, BITS, ROWS, array, array_view

RC_SHA = 'ce6e29fe23b648839009c53035901066653d5850f9419ba85169c715b2cebd14'
SECTIONS = 4
BITLINES = ('wbl', 'wblb', 'rbl')


def layer_rc(path):
    """The ORFS ASAP7 Liberty units are kOhm and fF. Lengths in the GDS are nm."""
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != RC_SHA:
        raise ValueError('Expected the pinned ASAP7 setRC.tcl')
    layers = {}
    for layer, name in ((M2, 'M2'), (M3, 'M3'), (M4, 'M4'), (M5, 'M5')):
        row, = [s.split() for s in data.decode().splitlines() if s.startswith('set_layer_rc -layer ' + name + ' ')]
        layers[layer] = float(row[4]), float(row[6]) / 1000  # ohms/nm, fF/nm
    return layers


@dataclass(frozen=True)
class Route:
    capacitance: float
    resistance: float
    start: float
    stop: float

    @classmethod
    def from_trunk(cls, net, capacitance, resistance, lo, hi):
        # The assembled macro contacts EVAL at the top and WE at the bottom.
        # Both labels on the standalone bank are at y=0.
        reverse = net in ('rwl', 'eval', 'wbl', 'wblb')
        return cls(capacitance, resistance, hi if reverse else lo, lo if reverse else hi)

    def tap(self, position):
        """Nearest section endpoint, numbered from the driving end."""
        distance = (position - self.start) / (self.stop - self.start)
        if not 0 <= distance <= 1:
            raise ValueError(f'Tap outside route at {position}')
        return round(distance * SECTIONS)


def read_routes(gds, rc, *, macro=False):
    layers = layer_rc(rc)
    wires = defaultdict(list)
    global_ff = Counter()

    def upper(name, layer, bounds):
        if layer not in (M3, M4, M5) or name in ('vcore', 'vss', 'vctrl'):
            return
        axis = 0 if layer == M4 else 1
        global_ff[name] += (bounds[axis + 2] - bounds[axis]) * layers[layer][1]

    def visit(label, layer, bounds):
        if label[0] in (*BITLINES, 'wwl', 'rwl', 'we', 'eval', 'pre', 'pulse'):
            lo, hi = (bounds[1], bounds[3]) if layer == M3 else (bounds[0], bounds[2])
            wires[label].append((layer, lo, hi))

    lib = gdstk.read_gds(gds)
    top, = lib.top_level()
    if macro:
        from check_macro import verify_macro
        verify_macro(top, routed=upper)
        bank, = [c for c in top.dependencies(True) if c.name == 'gpu_vrf8t_64x64_decoded']
    else:
        bank = top
    if lib.unit != 1e-6 or bank.name != 'gpu_vrf8t_64x64_decoded':
        raise ValueError('Expected the decoded 64 x 64 GDS')
    verify_core(bank, tapped=True, columns=True, decoded=True)
    verify_tile(bank, size=64, tapped=True, columns=True, decoded=True, routed=visit)

    routes = {}
    for label, segments in wires.items():
        cap = sum((hi - lo) * layers[layer][1] for layer, lo, hi in segments)
        if macro:
            # The control view already includes M3 and M4 inside all banks.
            # Keep this part on the bank circuits and count it just once.
            shared = sum((hi - lo) * layers[layer][1] for layer, lo, hi in segments if layer != M2)
            for name in shared_nets(label):
                global_ff[name] -= shared
        layer = M2 if label[0] in BITLINES else M4 if label[0] in ('pre', 'pulse') else M3
        trunk = [(hi - lo, lo, hi) for metal, lo, hi in segments if metal == layer]
        length, start, stop = max(trunk)
        routes[label] = Route.from_trunk(label[0], cap, length * layers[layer][0], start, stop)
    if any(value < -1e-6 for value in global_ff.values()):
        raise ValueError('Inconsistent bank and macro metal capacitance')
    return routes, global_ff


def shared_nets(label):
    if label[0] == 'pre':
        _, port, code = label
        yield from [f'{port}p{code // 4}_{code % 4}'] * BANKS
    elif label[0] == 'pulse':
        for bank in range(BANKS):
            yield f'{label[1]}{bank}_pulse'
    elif label[0] in ('eval', 'we'):
        port = 'r' if label[0] == 'eval' else 'w'
        for bank in range(BANKS):
            yield f'{port}{bank}_sel'


def column_buses(bit):
    buses = {f'DIN[{bit}]': 'd0', f'DINB[{bit}]': 'd0b', f'din{bit}': 'din0'}
    buses.update({f'SENSE{i}[{bit}]': f'sense{i}_0' for i in range(BANKS)})
    return buses


def global_loads(global_ff, bit, drivers):
    """Map one physical bit onto bit 0 in the SPICE transient view."""
    nets = {name for line in array(slice_view=True) if line.startswith('X')
            for name in line.split()[1:] if '=' not in name}
    buses = column_buses(bit)
    for label, ff in sorted(global_ff.items()):
        name = buses.get(label, label)
        if label.startswith(('DIN', 'SENSE', 'din')) and label not in buses:
            continue
        if name in nets and ff > 1e-6:
            yield f'Cbus_{name} {drivers.get(name, name)} vss {ff:.8g}f'


def folded_buses():
    """Map physical bus labels onto nodes of the 64-way parallel-device view."""
    buses = {}
    for line in array_view(1, copies=BITS):
        # Only unreplicated control instances drive shared wires.
        if not line.startswith('X') or ' copies=' in line:
            continue
        name, *pins, cell = [token for token in line.split() if '=' not in token]
        for pin in pins:
            if pin not in ('vss', 'vctrl') and '_wl' not in pin:
                buses[pin] = pin
        # ngspice expands these local nets inside the named gate instance.
        if cell in ('and2', 'read_pulse', 'write_pulse'):
            buses[name[1:] + '_yb'] = name.lower() + '.yb'
        elif cell == 'phase_start':
            for node in ('active', 'idle', 'request'):
                buses['t1_' + node] = 'xt1.' + node
    for bit in range(BITS):
        buses.update(column_buses(bit))
    return buses


def folded_loads(routes, global_ff):
    """Short the metal and sum its capacitance, with no estimated extra gate loads."""
    buses = folded_buses()
    bank_nets = {(line, bit) for line in BITLINES for bit in range(BITS)}
    bank_nets.update({('eval',), ('we',)})
    for port in 'rw':
        bank_nets.add(('pulse', port))
        bank_nets.update(('pre', port, code) for code in range(12))
        bank_nets.update((port + 'wl', row) for row in range(ROWS))
    if buses.keys() != global_ff.keys() or bank_nets != routes.keys():
        raise ValueError('Unexpected uniform macro bus inventory')
    if any(not math.isfinite(c) or c <= 0 for c in global_ff.values()) or any(
            not math.isfinite(r.capacitance) or r.capacitance <= 0 for r in routes.values()):
        raise ValueError('Invalid uniform metal capacitance')
    caps = Counter()
    for name, node in buses.items():
        caps[node] += global_ff[name]
    # All private bitlines coincide on the representative column. The
    # remaining lines drive every column and occur once per physical bank.
    for line in BITLINES:
        for bank in range(BANKS):
            caps[f'{line}{bank}_0'] = math.fsum(routes[line, bit].capacitance for bit in range(BITS))
    for port in 'rw':
        for bank in range(BANKS):
            for row in range(ROWS):
                caps[f'{port}{bank}_wl{row}'] = routes[port + 'wl', row].capacitance
    for label, route in routes.items():
        for node in shared_nets(label):
            caps[node] += route.capacitance
    total = math.fsum(global_ff.values()) + BANKS * math.fsum(r.capacitance for r in routes.values())
    if not math.isclose(math.fsum(caps.values()), total, rel_tol=1e-12):
        raise ValueError('Uniform metal capacitance differs from physical sum')
    return dict(caps)


def ladder(name, route, load=0, probe=0):
    """Split the trunk into equal pi sections. Preserve the probed node name."""
    if probe not in range(SECTIONS + 1):
        raise ValueError('Invalid probe location')
    nodes = [name if i == probe else f'{name}_rc{i}' for i in range(SECTIONS + 1)]
    parts = []
    for i, node in enumerate(nodes):
        ff = (route.capacitance + load) / SECTIONS
        if i in (0, SECTIONS):
            ff /= 2
        parts.append(f'C{name}_{i} {node} vss {ff:.8g}f')
        if i:
            parts.append(f'R{name}_{i} {nodes[i-1]} {node} {route.resistance / SECTIONS:.8g}')
    return nodes, parts


def column_with_rc(routes, bit, global_ff=None):
    """Attach a one-bit slice at its physical position and all 64 cell taps per bank."""
    if not 0 <= bit < BITS:
        raise ValueError('Invalid column index')
    drivers, taps, parts = {}, {}, []
    for bank in range(BANKS):
        for line in BITLINES:
            name = f'{line}{bank}_0'
            route = routes[line, bit]
            nodes, network = ladder(name, route)
            parts.extend(network)
            for row in range(ROWS):
                taps[name, row] = nodes[route.tap((row + .5) * X)]
        # Keep the omitted-column load budgets. Add the drawn wiring to these
        # budgets, and replace the fixed extra bitline capacitor with its metal.
        for port, select, control, word in (('r', 'eval', 26, 14), ('w', 'we', 72, 26)):
            name = f'{port}{bank}'
            for row in range(ROWS):
                route = routes[port + 'wl', row]
                wl = f'{name}_wl{row}'
                nodes, network = ladder(wl, route, word, route.tap((bit + .5) * Y))
                drivers[wl] = nodes[0]
                parts.extend(network)
            route = routes[select,]
            sel = name + '_sel'
            nodes, network = ladder(sel, route, control, route.tap((bit + .5) * Y))
            drivers[sel] = nodes[0]
            parts.extend(network)
            # The predecode and pulse networks branch across M4 and M3.
            # Lump the metal capacitance at the input of each physical bank.
            cap = routes['pulse', port].capacitance
            parts.append(f'C{name}_pulse {name}_pulse vss {cap:.8g}f')
            for code in range(12):
                cap = routes['pre', port, code].capacitance
                parts.append(f'C{name}_p{code} {port}p{code // 4}_{code % 4} vss {cap:.8g}f')
    for line in array(slice_view=True):
        if line.startswith('Xbit'):
            instance, *nodes = line.split()
            row = int(instance.rsplit('_', 1)[1])
            line = ' '.join([instance, *(taps.get((n, row), n) for n in nodes)])
        elif line.startswith('X') and not line.startswith('Xcol'):
            # Place the pulse gate on the driver side of the select line.
            # The bitcell and column pins keep the original measurement names.
            line = ' '.join(drivers.get(node, node) for node in line.split())
        elif line == '.ends vrf256x64':
            yield from parts
            if global_ff:
                yield from global_loads(global_ff, bit, drivers)
        yield line


def describe(routes):
    for signal in ('rbl', 'wbl', 'wblb', 'rwl', 'wwl', 'we', 'eval', 'pre', 'pulse'):
        group = [route for label, route in routes.items() if label[0] == signal]
        caps = [r.capacitance for r in group]
        ohms = [r.resistance for r in group]
        line = f'{signal} ({len(group)} nets) {min(caps):.3f}..{max(caps):.3f} fF'
        if signal not in ('pre', 'pulse'):
            line += f', {min(ohms):.1f}..{max(ohms):.1f} ohm'
        yield line


def check_views(bank_gds, macro_gds, rc):
    """Check every tap position without invoking the circuit simulator."""
    bank, _ = read_routes(bank_gds, rc)
    full, extra = read_routes(macro_gds, rc, macro=True)
    if bank != full or len(full) != 348:
        raise ValueError('Bank and macro route inventories differ')
    caps = folded_loads(full, extra)
    print(f'{len(caps)} folded metal loads, {sum(caps.values()):.3f} fF')
    for bit in range(BITS):
        plain = list(column_with_rc(bank, bit))
        loaded = list(column_with_rc(full, bit, extra))
        names = [line.split()[1] for line in loaded if line.startswith('Cbus_')]
        if len(names) != 265 or len(set(names)) != len(names):
            raise ValueError(f'Unexpected or duplicate bus loads for column {bit}')
        if plain != [line for line in loaded if not line.startswith('Cbus_')]:
            raise ValueError(f'Bank circuit changed for column {bit}')
    print(*describe(full), sep='\n')
    print(f'{BITS} columns checked, {len(full)} bank routes and {len(names)} additional loads each.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bank-gds', type=Path, required=True)
    parser.add_argument('--macro-gds', type=Path, required=True)
    parser.add_argument('--layer-rc', type=Path, required=True)
    args = parser.parse_args()
    check_views(args.bank_gds, args.macro_gds, args.layer_rc)
