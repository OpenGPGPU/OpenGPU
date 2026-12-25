"""Read the routed 1R1W manager's DOUT networks from OpenRCX SPEF."""

import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass
import math
from pathlib import Path
import re
import statistics

from vrf_array import BITS


# Pin A, capacitance in fF from asap7sc7p5t_SIMPLE_SLVT_{corner}_nldm_211120.
# OpenRCX exports the wires with PIN_CAP NONE.
RECEIVER = 'AND2x2_ASAP7_75t_SL'
PIN_FF = {'SS': 0.482411, 'TT': 0.524236, 'FF': 0.587184}
SLICE = re.compile(r'registerFile/port(?:_([1-3]))?/slice\[([0-7])\]\.mem')


@dataclass(frozen=True)
class Output:
    port: int
    slice: int
    bit: int
    caps: dict[str, float]
    resistors: list[tuple[str, str, float]]

    @property
    def wire_ff(self):
        return math.fsum(self.caps.values())

    def spice(self, corner):
        for i, (a, b, ohms) in enumerate(self.resistors):
            yield f'Rwire{i} {a} {b} {ohms:.10g}'
        for i, (node, ff) in enumerate(sorted(self.caps.items())):
            if ff:
                yield f'Cwire{i} {node} 0 {ff:.10g}f'
        yield f'Creceiver receiver 0 {PIN_FF[corner]}f'

    def describe(self, corner):
        return (f'Port {self.port} slice {self.slice} DOUT[{self.bit}] '
                f'{self.wire_ff:.4f} fF wire + {PIN_FF[corner]:.6f} fF receiver, '
                f'{len(self.resistors)} resistors')


def number(value):
    x = float(value)
    if not math.isfinite(x) or x < 0:
        raise ValueError(f'Invalid SPEF value {value}')
    return x


def output(net, names):
    """Accept the single-driver, single-receiver topology of this mapping."""
    _, key, total_pf = net[0].split()
    cap, res = net.index('*CAP'), net.index('*RES')
    if net[1] != '*CONN' or cap != 4 or res <= cap:
        raise ValueError(f'Unexpected DOUT network {key}')
    driver, sink = sorted((line.split() for line in net[2:4]), key=lambda words: words[2], reverse=True)
    if (driver[0] != '*I' or driver[2:] != ['O', '*D', 'gpu_vrf256x64'] or
            sink[0] != '*I' or sink[2:] != ['I', '*D', RECEIVER] or not sink[1].endswith(':A')):
        raise ValueError(f'Unexpected DOUT terminals {driver}, {sink}')
    source, pin = driver[1].split(':')
    if not {key, source, sink[1].split(':')[0]} <= names.keys():
        raise ValueError(f'Unknown DOUT reference on {key}')
    instance = SLICE.fullmatch(names[source])
    data = re.fullmatch(r'DOUT\[(\d+)\]', pin)
    if not instance or not data or int(data[1]) >= BITS:
        raise ValueError(f'Unexpected DOUT source {driver}')

    # Only local SPEF references become node names. Translate them to
    # private SPICE names independent of SPEF hierarchy and escaping.
    nodes = {driver[1]: 'dout0', sink[1]: 'receiver'}
    graph = defaultdict(set)
    resistors = []
    for line in net[res + 1:]:
        _, a, b, raw = line.split()
        ohms = number(raw)
        if a == b or not ohms or b in graph[a]:
            raise ValueError(f'Invalid DOUT resistance {line}')
        for ref in (a, b):
            if ref not in nodes:
                group, index = ref.split(':')
                if group != key or not index.isdigit():
                    raise ValueError(f'Foreign node on {key}: {ref}')
                nodes[ref] = f'wire{len(nodes)}'
        graph[a].add(b)
        graph[b].add(a)
        resistors.append((nodes[a], nodes[b], ohms))
    reached = set()
    pending = [driver[1]]
    while pending:
        node = pending.pop()
        if node not in reached:
            reached.add(node)
            pending.extend(graph[node])
    if reached != nodes.keys():
        raise ValueError(f'Open DOUT route {key}')

    # The neighbor is quiet. OpenRCX lists the full coupling in each
    # net's total. Use only the copy from this net at its local node.
    caps = Counter()
    for line in net[cap + 1:res]:
        _, *refs, raw = line.split()
        local = [ref for ref in refs if ref in nodes]
        if len(refs) not in (1, 2) or len(local) != 1:
            raise ValueError(f'Ambiguous capacitance on {key}: {line}')
        caps[nodes[local[0]]] += 1000 * number(raw)
    result = Output(int(instance[1] or 0), int(instance[2]), int(data[1]), dict(caps), resistors)
    if not result.wire_ff or not math.isclose(result.wire_ff, 1000 * number(total_pf), rel_tol=2e-5):
        raise ValueError(f'Inconsistent wire capacitance on {key}')
    return result, names[sink[1].split(':')[0]]


@dataclass(frozen=True)
class Manager:
    outputs: list[Output]
    enable_ff: float
    gated_ff: float
    total_ff: float

    def select(self, bit=None, receiver=None):
        """Select one physical output or the largest load in the chosen columns."""
        choices = [o for o in self.outputs if bit is None or o.bit == bit]
        if receiver is not None:
            matches = [o for o in choices if (o.port, o.slice) == tuple(receiver)]
            if len(matches) != 1:
                raise ValueError('Expected a single port, slice and column')
            return matches[0]
        return max(choices, key=lambda o: (o.wire_ff, o.port, o.slice, o.bit))


def read_manager(path):
    """Check all DOUT wires and count the receivers' other nets once each."""
    with path.open() as stream:
        header = set()
        for line in stream:
            if line.strip() == '*NAME_MAP':
                break
            header.add(line.strip())
        expected = {'*DESIGN "VectorRegisterManager"', '*C_UNIT 1 PF', '*R_UNIT 1 OHM',
                    '*DELIMITER :', '*DESIGN_FLOW "NAME_SCOPE LOCAL" "PIN_CAP NONE"'}
        if not expected <= header:
            raise ValueError(f'Unexpected SPEF header, missing {sorted(expected - header)}')
        names = {}
        for line in stream:
            if line.strip() == '*PORTS':
                break
            if line.strip():
                key, name = line.split()
                if key in names:
                    raise ValueError(f'Duplicate SPEF name {key}')
                names[key] = name.replace(r'\[', '[').replace(r'\]', ']').replace(r'\.', '.')
        outputs, receivers, wires = {}, set(), {}
        gates = defaultdict(dict)
        for line in stream:
            if not line.startswith('*D_NET '):
                continue
            net = [line.strip()]
            for item in stream:
                if item.strip() == '*END':
                    break
                net.append(item.strip())
            else:
                raise ValueError(f'Unterminated SPEF network {line}')
            _, ref, raw = net[0].split()
            if ref not in names or names[ref] in wires:
                raise ValueError(f'Unmapped or duplicate SPEF net {ref}')
            wire = names[ref]
            wires[wire] = 1000 * number(raw)
            for item in net:
                if item.startswith('*I ') and item.endswith(' *D ' + RECEIVER):
                    cell, pin = item.split()[1].split(':')
                    if cell not in names or pin in gates[names[cell]]:
                        raise ValueError(f'Invalid gate pin {item}')
                    gates[names[cell]][pin] = wire
            if not any(':DOUT[' in item for item in net if item.startswith('*I ')):
                continue
            load, sink = output(net, names)
            location = load.port, load.slice, load.bit
            if location in outputs or sink in receivers:
                raise ValueError(f'Reused DOUT or receiver {location} {sink}')
            outputs[location] = load
            receivers.add(sink)
    if len(outputs) != 4 * 8 * BITS:
        raise ValueError(f'Expected all 32 slices, found {len(outputs)} outputs')
    if any(gates[name].keys() != {'A', 'B', 'Y'} for name in receivers):
        raise ValueError('Missing receiver connections')
    # Many receivers share the same enable. Moving a gate may shift the
    # wire cost from the SRAM output to either B or Y.
    enables = {gates[name]['B'] for name in receivers}
    gated = {gates[name]['Y'] for name in receivers}
    if len(gated) != len(outputs) or enables & gated:
        raise ValueError('Unexpected shared gated output')
    return Manager(list(outputs.values()), math.fsum(wires[k] for k in enables),
                   math.fsum(wires[k] for k in gated), math.fsum(wires.values()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('spef', type=Path)
    manager = read_manager(parser.parse_args().spef)
    ff = sorted(o.wire_ff for o in manager.outputs)
    print(f'{len(ff)} DOUT wires in fF, min {ff[0]:.4f}, median {statistics.median(ff):.4f}, '
          f'p95 {ff[math.ceil(.95*len(ff))-1]:.4f}, max {ff[-1]:.4f}')
    print(f'Wire sums in fF, DOUT {sum(ff):.2f}, enable {manager.enable_ff:.2f}, '
          f'gated {manager.gated_ff:.2f}, whole manager {manager.total_ff:.2f}')
    for corner, pin in PIN_FF.items():
        count = sum(x + pin > 2 for x in ff)
        print(f'{corner} {count} loads over 2 fF. {manager.select().describe(corner)}')


if __name__ == '__main__':
    main()
