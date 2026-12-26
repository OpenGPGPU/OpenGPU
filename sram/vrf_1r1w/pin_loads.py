"""Estimate the 83 VRF pin loads from input-stage transients with lumped metal."""

import argparse
import math
from pathlib import Path

from probe import CORNERS, OSDI_SHA, models, read_measurements, simulate, simulation_options, verified
from vrf_array import BANKS, BITS, CAPTURE_GATE, CLOCK_DRIVER, cells, data_register, phases, ports, predecode

INPUTS = ports(BITS)[:-(BITS + 3)]
# Each half-period changes one member of each address/enable pair at a time.
# Exercise both edge directions with the partner high and low, with CLK high
# and low. The two rising edges capture active ports, then idle ports.
PATTERNS = ((1, 3, 2, 3), (2, 0, 1, 3), (1, 0, 2, 0), (2, 3, 1, 0))


def level(pin, pair):
    index = {'re': 0, 'we': 1}.get(pin)
    if index is None:
        index = int(pin[-1]) % 2
    # The two ports access different warps when both are enabled.
    return ((pair >> index) & 1) ^ (pin == 'wa7')


def edges(pin):
    if pin == 'clk':
        for i in range(4):
            yield (i + 1) * 500, 1 - i % 2
        return
    last = level(pin, 0)
    for half, sequence in enumerate(PATTERNS):
        for step, pair in enumerate(sequence, 1):
            value = level(pin, pair)
            if value != last:
                yield 500 * half + 100 * step, value
                last = value


def captures(pair):
    for port in 'rw':
        yield port + 'eq', level(port + 'e', pair)
        for group in range(4):
            selected = sum(level(f'{port}a{2 * group + i}', pair) << i for i in range(2))
            for code in range(4):
                yield f'{port}p{group}_{code}q', int(code != selected)
    for bit in range(BITS):
        yield f'd{bit}', level(f'din{bit}', pair)


def sources():
    for pin in INPUTS:
        yield pin, pin
    # A 1 fF reference capacitor for each distinct edge schedule checks
    # numerical integration at the breakpoints of the ideal voltage ramps.
    for pin in ('clk', 're', 'we'):
        yield 'ref_' + pin, pin


def queries():
    for name, pin in sources():
        for t, _ in edges(pin):
            yield f'm_{name}_{t}', f'integ i(V{name}) from={t-24}p to={t+72}p', None
    for t, pair in ((850, 3), (1850, 0)):
        for name, value in captures(pair):
            yield f'm_{name}_{t}', f'find v(xpins.{name}) at={t}p', value
        yield f'm_clkb_{t}', f'find v(xpins.clkb) at={t}p', 0
        yield f'm_clkb_{t+300}', f'find v(xpins.clkb) at={t+300}p', 1


def fixture():
    yield CLOCK_DRIVER
    for line in phases():
        if line.startswith(('Xt1 ', 'Xt2 ', 'Xsample ')):
            yield line.replace(' t34 ', ' vss ')
    yield CAPTURE_GATE
    for port in 'rw':
        for line in predecode(port):
            yield line.replace(' window ', ' vss ')
    for bit in range(BITS):
        yield from data_register(bit)
        # Keep both write NAND loads per bank. The downstream array is absent.
        for bank in range(BANKS):
            for node in (f'd{bit}', f'd{bit}b'):
                yield f'Xload{bank}{node} {node} vss load{bank}{node} vctrl vss nand2 f=6'


def metal(buses):
    mapping = {name: name for line in fixture() for name in line.split()[1:-1]}
    for name in ('active', 'idle', 'request'):
        mapping['t1_' + name] = 'xt1.' + name
    for bit in range(BITS):
        mapping[f'DIN[{bit}]'] = f'd{bit}'
        mapping[f'DINB[{bit}]'] = f'd{bit}b'
    for pin in [*INPUTS, 'clkb', 't1', 'req', 'weq']:
        if pin not in buses or pin not in mapping:
            raise ValueError(f'Missing input-stage metal on {pin}')
    for name, node in mapping.items():
        if name not in buses or node in ('vctrl', 'vss'):
            continue
        ff = buses[name]
        if not math.isfinite(ff) or ff <= 0:
            raise ValueError(f'Invalid metal on {name}')
        yield f'Cbus_{name} {node} vss {ff:.10g}f'


def input_deck(model, corner, buses, step, stimuli, measures, stop_ps):
    vdd, temp, _ = CORNERS[corner]
    yield f'VRF input loads {corner}'
    yield model
    yield cells()
    yield '.options method=gear maxord=2 reltol=0.001 num_threads=1 klu'
    yield f'.temp {temp}'
    yield f'Vctrl vctrl 0 {vdd}'
    yield from stimuli
    pins = ' '.join(INPUTS)
    yield f'.subckt inputs {pins} vctrl vss'
    yield from fixture()
    yield from metal(buses)
    yield '.ends inputs'
    yield f'Xpins {pins} vctrl 0 inputs'
    for name, value in captures(0):
        yield f'.ic v(xpins.{name})={value * vdd}'
    yield f'.tran {step:g}p {stop_ps}p'
    for name, measure, _ in measures:
        yield f'.measure tran {name} {measure}'
    yield '.control'
    yield 'pre_osdi ./bsimcmg.osdi'
    yield '.endc'
    yield '.end'


def load_stimuli(vdd, ramp):
    # Half the widest ramp fits before the current integration midpoint.
    if ramp not in (12, 48):
        raise ValueError('Expected a 12 or 48 ps full ramp')
    half = ramp // 2
    for name, pin in sources():
        old = 0 if pin == 'clk' else level(pin, 0)
        points = [f'0 {old * vdd}']
        for t, new in edges(pin):
            points.extend([f'{t-half}p {old * vdd}', f'{t+half}p {new * vdd}'])
            old = new
        yield f'V{name} {name} 0 PWL({" ".join(points)})'
        if name != pin:
            yield f'C{name} {name} 0 1f'


def deck(model, corner, buses, step, *, ramp=12):
    yield from input_deck(model, corner, buses, step, load_stimuli(CORNERS[corner][0], ramp), queries(), 2200)


def loads(log, corner):
    vdd = CORNERS[corner][0]
    values = read_measurements(log, vdd, queries())
    result = {}
    for name, pin in sources():
        # ngspice measures current into the positive terminal of each source.
        caps = [(1 - 2 * new) * values[f'm_{name}_{t}'] * 1e15 / vdd for t, new in edges(pin)]
        if not all(math.isfinite(c) and c > 0 for c in caps):
            raise ValueError(f'Invalid integrated charge on {pin}')
        if name != pin:
            if max(abs(c - 1) for c in caps) > .01:
                raise ValueError(f'Pin integration error above 1% on {name}: {caps}')
        else:
            result[pin] = max(caps)
    return result


def liberty(caps, corner):
    """Emit only input capacitances. There are no timing or power arcs."""
    if caps.keys() != set(INPUTS) or not all(math.isfinite(c) and c > 0 for c in caps.values()):
        raise ValueError('Expected a finite positive capacitance for every macro input')
    voltage, temp, _ = CORNERS[corner]
    yield f'library (vrf_loads_{corner}) {{'
    yield '  delay_model : table_lookup;'
    yield '  time_unit : "1ps";'
    yield '  voltage_unit : "1V";'
    yield '  current_unit : "1mA";'
    yield '  pulling_resistance_unit : "1kohm";'
    yield '  capacitive_load_unit (1,ff);'
    yield f'  nom_voltage : {voltage};'
    yield f'  nom_temperature : {temp};'
    yield '  nom_process : 1;'
    for edge in ('rise', 'fall'):
        yield f'  input_threshold_pct_{edge} : 50;'
        yield f'  output_threshold_pct_{edge} : 50;'
        yield f'  slew_lower_threshold_pct_{edge} : 10;'
        yield f'  slew_upper_threshold_pct_{edge} : 90;'
    yield '  bus_naming_style : "%s[%d]";'
    for width in (8, BITS):
        yield f'  type (bits{width}) {{'
        yield '    base_type : array;'
        yield '    data_type : bit;'
        yield f'    bit_width : {width};'
        yield f'    bit_from : {width-1};'
        yield '    bit_to : 0;'
        yield '    downto : true;'
        yield '  }'
    yield '  cell (gpu_vrf256x64) {'
    for pin in ('clk', 're', 'we'):
        yield f'    pin ({pin.upper()}) {{'
        yield '      direction : input;'
        yield f'      capacitance : {caps[pin]:.9g};'
        if pin == 'clk':
            yield '      clock : true;'
        yield '    }'
    for bus, width in (('RA', 8), ('WA', 8), ('DIN', BITS), ('DOUT', BITS)):
        direction = 'input' if bus != 'DOUT' else 'output'
        yield f'    bus ({bus}) {{'
        yield f'      bus_type : bits{width};'
        yield f'      direction : {direction};'
        for i in reversed(range(width)):
            yield f'      pin ({bus}[{i}]) {{'
            yield f'        direction : {direction};'
            if direction == 'input':
                yield f'        capacitance : {caps[bus.lower() + str(i)]:.9g};'
            yield '      }'
        yield '    }'
    yield '  }'
    yield '}'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    simulation_options(parser)
    parser.add_argument('--macro-gds', type=Path, required=True)
    parser.add_argument('--layer-rc', type=Path, required=True)
    parser.add_argument('--step-ps', type=float, default=1)
    parser.add_argument('--ramp-ps', type=int, choices=(12, 48), default=12,
                        help='full linear ramp on clock and data (default 12 ps)')
    parser.add_argument('--output', type=Path, required=True, help='temporary load-only Liberty file')
    args = parser.parse_args()
    if not 0 < args.step_ps <= 1:
        parser.error('Expected a maximum time step in (0, 1] ps')
    from route_loads import read_routes

    verified(args.osdi / 'bsimcmg.osdi', OSDI_SHA)
    model = models(args.models, args.corner)
    _, buses = read_routes(args.macro_gds, args.layer_rc, macro=True)
    log = simulate(args, deck(model, args.corner, buses, args.step_ps, ramp=args.ramp_ps))
    caps = loads(log, args.corner)
    view = '\n'.join(liberty(caps, args.corner)) + '\n'
    with args.output.open('x') as f:
        f.write(view)
    for group in ('clk', 're', 'we', 'ra', 'wa', 'din'):
        values = [ff for pin, ff in caps.items() if pin.startswith(group)]
        print(f'{args.corner} {args.ramp_ps} ps {group.upper()} ({len(values)}): {min(values):.4f} to {max(values):.4f} fF')


if __name__ == '__main__':
    main()
