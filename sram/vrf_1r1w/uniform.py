#!/usr/bin/env python3
"""Estimate VRF rail energy for identical columns with optional lumped metal capacitance."""
import argparse
from itertools import chain
import math
from pathlib import Path

import probe
from vrf_array import BITS, array_view, ports


def transient(source, corner, *, pair=False, expanded=False, metal=None, slew_ps=12, step_ps=2, wordline_cycles=None):
    # A reduced pair is solely a comparison against two explicit columns.
    # Loading and timing are different from the 64-bit macro.
    if expanded and not pair:
        raise ValueError('Expansion is only supported for the two-column comparison')
    if pair and (metal is not None or wordline_cycles is not None):
        raise ValueError('Macro wiring and wordline checks require all 64 columns')
    if not math.isfinite(step_ps) or step_ps <= 0:
        raise ValueError('Transient step must be finite and positive')
    operations = probe.OPS[:3] if pair else probe.OPS
    width = 2 if expanded else 1
    copies = (2 if pair else BITS) // width
    vdd, temp, _ = probe.CORNERS[corner]
    yield f'VRF {corner} uniform data, width {width}, multiplicity {copies}'
    yield source
    yield '.options abstol=1e-18 gmin=1e-15 itl1=35 method=gear maxord=2 reltol=0.001 num_threads=1'
    yield '.options klu'
    yield f'.temp {temp}'
    yield f'Vcore vcore 0 {vdd}'
    yield f'Vctrl vctrl 0 {vdd}'
    yield from probe.stimulus(vdd, slew_ps, operations=operations)
    for line in array_view(width, copies=copies):
        if line == '.ends vrf256x64' and metal is not None:
            for index, (node, ff) in enumerate(sorted(metal.items())):
                yield f'Cmetal{index} {node} vss {ff:.12g}f'
        yield line
    pins = ['din0' if pin.startswith('din') else pin for pin in ports(width)[:-1]]
    yield 'Xdut ' + ' '.join(pins + ['0']) + ' vrf256x64'
    for bit in range(width):
        yield f'Cout{bit} dout{bit} 0 {2 * copies}f'

    # Each column sees identical data and initial state. Every shared
    # clock, wordline and bitline control drives the actual device gates.
    initial = list(probe.initial_state(vdd, width))
    yield from initial
    assigned = {term.split('=')[0] for line in initial for term in line.split()[1:]}
    for address in range(len(probe.INITIAL)):
        yield f'.nodeset v(xdut.xbit{probe.suffix(address)}.mid)=0'
    guesses = probe.idle_guesses(0, width=width, first_write=True)
    for node, level in chain(guesses, probe.decoder_guesses(width)):
        if node not in assigned:
            yield f'.nodeset {node}={level * vdd:g}'
    if wordline_cycles is None:
        stop = 1000 * len(operations) + 180
        queries = probe.measures(vdd, operations=operations)
    else:
        stop = 1000 * wordline_cycles + 100
        queries = probe.wordline_measures(vdd, wordline_cycles)
    yield f'.tran {step_ps:g}p {stop}p'
    for name, query, _ in queries:
        yield f'.measure tran {name} {query}'
    yield '.control'
    yield 'pre_osdi ./bsimcmg.osdi'
    yield 'optran 1 0 0 0 0 0'
    yield '.endc'
    yield '.end'


def compare_pair(folded, expanded, corner):
    """Compare the reported currents, crossings and voltages at print precision."""
    vdd = probe.CORNERS[corner][0]
    ops = probe.OPS[:3]
    queries = list(probe.measures(vdd, operations=ops))
    left = probe.read_measurements(folded, vdd, queries)
    right = probe.read_measurements(expanded, vdd, queries)
    for name in left:
        if left[name] != right[name]:
            raise ValueError(f'Different {name} in two-column comparison: {left[name]} vs {right[name]}')
    results = [f'{corner} two-column comparison matched {len(left)} measurements']
    for cycle, op in enumerate(ops):
        for port, address in zip('rw', op):
            if address is None:
                continue
            name = f'm{cycle}_{port}'
            up, down = (left[name + edge] * 1e12 - (200 + 1000 * cycle) for edge in ('up', 'dn'))
            if not probe.valid_wordline(up, down):
                results.append(f'{name} outside the macro window at {up:.2f} to {down:.2f} ps')
    return '\n'.join(results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    probe.simulation_options(parser)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--compare-pair', action='store_true', help='check device multiplicity with two columns')
    mode.add_argument('--standby', type=int, choices=(0, 1), help='estimate DC power for uniform stored data')
    mode.add_argument('--macro-gds', type=Path, help='include the lumped metal capacitance of the complete macro')
    parser.add_argument('--layer-rc', type=Path, help='pinned ASAP7 setRC.tcl for --macro-gds')
    parser.add_argument('--wordline-cycles', type=int, choices=range(1, len(probe.OPS) + 1),
                        help='check only active wordline edges in the first N cycles')
    parser.add_argument('--step-ps', type=float, help='maximum transient step in ps, default 2')
    parser.add_argument('--clock-slew-ps', type=int, help='full CLK ramp in ps, default 12')
    args = parser.parse_args()
    if bool(args.macro_gds) != bool(args.layer_rc):
        parser.error('--macro-gds and --layer-rc must be supplied together')
    if (args.standby is not None or args.compare_pair) and any(
            v is not None for v in (args.wordline_cycles, args.step_ps, args.clock_slew_ps)):
        parser.error('Timing options require a 64-column transient')
    if args.step_ps is not None and not (math.isfinite(args.step_ps) and args.step_ps > 0):
        parser.error('Transient step must be finite and positive')
    if args.clock_slew_ps is not None and not 1 <= args.clock_slew_ps <= 60:
        parser.error('CLK ramp must be between 1 and 60 ps')
    if args.timeout < 1:
        parser.error('Timeout must be positive')
    probe.verified(args.osdi / 'bsimcmg.osdi', probe.OSDI_SHA)
    source = probe.models(args.models, args.corner)
    if args.standby is not None:
        lines = probe.macro_idle_deck(source, args.corner, args.standby, uniform=True)
        print(probe.macro_idle_power(probe.simulate(args, lines), args.corner, args.standby, uniform=True))
    elif args.compare_pair:
        folded = probe.simulate(args, transient(source, args.corner, pair=True))
        expanded = probe.simulate(args, transient(source, args.corner, pair=True, expanded=True))
        print(compare_pair(folded, expanded, args.corner))
    else:
        metal = None
        if args.macro_gds:
            from route_loads import folded_loads, read_routes
            metal = folded_loads(*read_routes(args.macro_gds, args.layer_rc, macro=True))
            print(f'{len(metal)} folded metal loads, {sum(metal.values()):.3f} fF', flush=True)
        lines = transient(source, args.corner, metal=metal, slew_ps=args.clock_slew_ps or 12,
                          step_ps=args.step_ps or 2, wordline_cycles=args.wordline_cycles)
        log = probe.simulate(args, lines)
        if args.wordline_cycles is None:
            print(probe.check(log, args.corner, uniform=True))
        else:
            print(probe.check_wordlines(log, args.corner, args.wordline_cycles, include_passing=True))


if __name__ == '__main__':
    main()
