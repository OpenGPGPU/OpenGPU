"""Stress registered VRF inputs with grouped 10-90% slew samples."""

import argparse
import math
from pathlib import Path

from pin_loads import INPUTS, captures, input_deck, level
from probe import CORNERS, OSDI_SHA, clock_pulse, models, read_measurements, simulate, simulation_options, verified
from vrf_array import BITS

GROUPS = ('din', 'ra', 'wa', 're', 'we')
# Start and finish idle. Include a solitary write, a joint read/write,
# a read, and both directions of a read/write handoff.
SEQUENCE = (2, 0, 3, 1, 2, 1, 0)


def events(setup, hold):
    """Target the incoming pattern for setup and the outgoing one for hold."""
    old = 0
    edge = 500
    for offset in (-setup, hold):
        for new in SEQUENCE:
            yield edge, edge + offset, new, new if offset < 0 else old
            edge += 1000
            old = new


def stimuli(vdd, slews, setup, hold, re_offsets=None):
    if len(slews) != len(GROUPS) or not all(math.isfinite(s) and s > 0 for s in (*slews, setup, hold)):
        raise ValueError('Expected five positive slews and positive setup and hold intervals')
    # Full linear ramp duration is 1.25 times the 10%-90% transition.
    half = dict(zip(GROUPS, (s / 1.6 for s in slews)))
    if max(half.values()) + max(setup, hold) >= 500:
        raise ValueError('Input ramp leaves its clock cycle')
    if re_offsets is not None and (len(re_offsets) != 2 or
                                   not all(abs(offset) + half['re'] < 500 for offset in re_offsets)):
        raise ValueError('Expected rising and falling RE ramps inside their clock cycles')
    yield f'Vclk clk 0 {clock_pulse(vdd, 494, 48)}'
    for pin in INPUTS:
        if pin == 'clk':
            continue
        width = half[pin.rstrip('0123456789')]
        last = level(pin, 0)
        points = [f'0 {last * vdd}']
        for edge, center, new, _ in events(setup, hold):
            value = level(pin, new)
            if value != last:
                # Shift only the incoming-value pass. A late transition
                # must still capture the new value on the intended edge.
                if pin == 're' and re_offsets is not None and center < edge:
                    center = edge + re_offsets[0 if value else 1]
                points.extend([f'{center-width:.8f}p {last*vdd}', f'{center+width:.8f}p {value*vdd}'])
                last = value
        yield f'V{pin} {pin} 0 PWL({" ".join(points)})'


def measures(setup, hold):
    # Use the input-window fixture's voltage and pulse windows, which
    # reference 6 ps before the 50% rising clock crossing.
    for i, (edge, _, _, expected) in enumerate(events(setup, hold)):
        levels = dict(captures(expected))
        for bit in range(BITS):
            levels[f'd{bit}b'] = 1 - levels[f'd{bit}']
        for node, target in levels.items():
            op = 'min' if target else 'max'
            yield (f'm{i}_{node}', f'{op} v(xpins.{node}) from={edge+144}p to={edge+844}p', target)
        op = 'max' if expected else 'min'
        yield f'm{i}_gate', f'{op} v(xpins.t1) from={edge+39}p to={edge+484}p', int(not expected)
        yield f'm{i}_restore', f'find v(xpins.t1) at={edge+844}p', 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    simulation_options(parser)
    parser.add_argument('--macro-gds', type=Path, required=True)
    parser.add_argument('--layer-rc', type=Path, required=True)
    parser.add_argument('--slew-ps', type=float, nargs=5, required=True, metavar=tuple(g.upper() for g in GROUPS))
    parser.add_argument('--setup-ps', type=float, default=62, help='input midpoint before clock midpoint')
    parser.add_argument('--hold-ps', type=float, default=34, help='input midpoint after clock midpoint')
    parser.add_argument('--re-offset-ps', type=float, nargs=2, metavar=('RISE', 'FALL'),
                        help='override first-pass RE midpoints relative to capture (positive is late)')
    parser.add_argument('--step-ps', type=float, default=2)
    args = parser.parse_args()
    if not 0 < args.step_ps <= 2:
        parser.error('Expected a maximum time step in (0, 2] ps')
    from route_loads import read_routes

    verified(args.osdi / 'bsimcmg.osdi', OSDI_SHA)
    model = models(args.models, args.corner)
    vdd = CORNERS[args.corner][0]
    window = args.setup_ps, args.hold_ps
    inputs = list(stimuli(vdd, args.slew_ps, *window, re_offsets=args.re_offset_ps))
    checks = list(measures(*window))
    _, buses = read_routes(args.macro_gds, args.layer_rc, macro=True)
    lines = input_deck(model, args.corner, buses, args.step_ps, inputs, checks, 2000 * len(SEQUENCE) + 400)
    values = read_measurements(simulate(args, lines), vdd, checks)
    worst = max(abs(values[k] / vdd - target) for k, _, target in checks)
    print(f'{args.corner} {len(checks)} voltage checks passed, worst deviation {worst:.2%} of VDD')


if __name__ == '__main__':
    main()
