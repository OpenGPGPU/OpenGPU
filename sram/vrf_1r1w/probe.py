#!/usr/bin/env python3
"""Exercise all four subarrays on a single 256-cell column in ngspice."""
import argparse
import hashlib
import math
from pathlib import Path
import re
import subprocess

from vrf_array import array, BANKS, BITS, ports, ROWS

CORNERS = {
    'TT': (0.70, 25, '684708eec0f7d5960be1df6a045de811c8dd2d6b0e1ed7d0f805a3f697f262fc'),
    'SS': (0.63, 100, 'ae06193a1a31e72d759a852dabda5b4c02b631068a34a02731e7285fa7e7b302'),
    'FF': (0.77, 0, 'cdb1f67e81cbfb49cd9f570c276dcdbab860cd1f06deb1878d0e1137911c5b56'),
}
OSDI_SHA = '58a7f8b2e8746f26531b23529e60f7a6ed4181dc5a4e3f92f7fd0f0a5a296d35'
DIAGNOSTIC = re.compile(r'\b(error|warning|aborted|failed|ignored|unrecognized)\b', re.I)
# Read address, write address and data. Exercise opposite polarities, simultaneous
# accesses both within and across subarrays, write-only hold, read-only and idle.
OPS = [(None, 0, 1), (0, 63, 0), (63, 0, 0), (0, 63, 1), (63, 65, 0),
       (65, 158, 1), (158, 255, 0), (255, None, 0), (None, 255, 1),
       (255, None, 0), (None, None, 0)]
INITIAL = [int(address not in (0, 158)) for address in range(BANKS * ROWS)]


def verified(path, expected):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != expected:
        raise ValueError(f'Unexpected file digest for {path}')
    return data


def models(directory, corner):
    # Preserve the original license. This port is only for sensitivity tests.
    text = verified(directory / f'7nm_{corner}_160803.pm', CORNERS[corner][2]).decode()
    text = re.sub(r'(?im)^\.model (\w+) ([np])mos level = 72 *$',
                  lambda m: f'.model {m[1]} bsimcmg_va type={1 if m[2] == "n" else -1}', text)
    return re.sub(r'(?i)\b(version|coremod|capmod|etaqm|nseg)\s*=\s*[.\d]+', '', text)


def stimulus(vdd):
    # Clock rising edges are at 200 ps, 1200 ps etc. All edges slew in 12 ps.
    for name, delay, width in [('clk', 0, 488), ('window', 75, 705),
                               ('fire', 205, 430), ('sample', 565, 95)]:
        yield f'V{name} {name} 0 PULSE(0 {vdd} {200 + delay}p 12p 12p {width}p 1n)'

    def wave(name, bits):
        values = [f'0 {bits[0] * vdd}']
        for cycle, (previous, new) in enumerate(zip(bits, bits[1:]), start=1):
            if previous != new:
                t = 1000 * cycle + 20
                values.append(f'{t}p {previous * vdd} {t + 12}p {new * vdd}')
        return f'V{name} {name} 0 PWL({" ".join(values)})'

    for idx, port in enumerate('rw'):
        yield wave(f'{port}e', [int(op[idx] is not None) for op in OPS])
        for bit in range(8):
            yield wave(f'{port}a{bit}', [((op[idx] or 0) >> bit) & 1 for op in OPS])
    yield wave('din0', [data for _, _, data in OPS])


def loads(bitline_ff):
    # Test-only lumped loads for wires and the 63 other column gates. These
    # are assumptions, not extracted capacitances or physical netlist elements.
    for bank in range(BANKS):
        for row in range(ROWS):
            yield f'Cr{bank}_{row} r{bank}_wl{row} vss 14f'
            yield f'Cw{bank}_{row} w{bank}_wl{row} vss 26f'
        for line in ('rbl', 'wbl', 'wblb'):
            yield f'C{line}{bank} {line}{bank}_0 vss {bitline_ff}f'
        yield f'Crsel{bank} r{bank}_sel vss 26f'
        yield f'Cwsel{bank} w{bank}_sel vss 72f'
    yield 'Ccap cap vss 24f'
    yield 'Ccapb capb vss 24f'
    yield 'Cclkb clkb vss 54f'


def suffix(address):
    return f'{address // ROWS}_0_{address % ROWS}'


def inventory_deck(model_text):
    yield 'VRF native netlist inventory'
    yield model_text
    yield from array()
    yield 'Xdut ' + ' '.join(ports(BITS)[:-1] + ['0']) + ' vrf256x64'
    yield '.control'
    yield 'pre_osdi ./bsimcmg.osdi'
    yield 'listing e'
    yield 'quit'
    yield '.endc'
    yield '.end'


def inventory(log):
    names = set()
    for line in log.splitlines():
        if DIAGNOSTIC.search(line):
            raise ValueError(f'Invalid expansion: {line[:200]}')
        match = re.match(r'^\s*\d+\s+:\s+(n\.xdut\.\S+)', line)
        if match:
            if match[1] in names:
                raise ValueError('Duplicate expanded device ' + match[1])
            names.add(match[1])
    cells = sum(name.startswith('n.xdut.xbit') for name in names)
    if cells != 8 * ROWS * BANKS * BITS or len(names) != 142294:
        raise ValueError(f'Wrong expansion, {cells} array transistors of {len(names)} total')
    return f'{len(names)} transistors including {cells} in the bitcells'


def measures(vdd):
    """Return ngspice statements and their expected voltage levels in VDD units."""
    memory = INITIAL.copy()
    output = 0
    for t, (ra, wa, data) in enumerate(OPS):
        start = 200 + 1000 * t
        if ra is not None:
            output = memory[ra]
        if wa is not None:
            memory[wa] = data
        yield f'm{t}_out', f'find v(dout0) at={start + 900}p', output
        for port, address in zip('rw', (ra, wa)):
            if address is None:
                continue
            bank, row = divmod(address, ROWS)
            wl = f'xdut.{port}{bank}_wl{row}'
            yield f'm{t}_{port}up', f'when v({wl})={vdd / 2} rise=1 td={start}p', None
            yield f'm{t}_{port}dn', f'when v({wl})={vdd / 2} fall=1 td={start}p', None
            for node, value in [('q', memory[address]), ('qb', 1 - memory[address])]:
                yield (f'm{t}_{port}{node}',
                       f'find v(xdut.{node}{suffix(address)}) at={start + 920}p', value)
        if ra is not None:
            bank = ra // ROWS
            yield f'm{t}_rbl', f'find v(xdut.rbl{bank}_0) at={start + 550}p', 1 - output
            yield f'm{t}_sense', f'find v(xdut.sense{bank}_0) at={start + 550}p', output
            yield f'm{t}_pre', f'find v(xdut.rbl{bank}_0) at={start + 975}p', 1
            yield f'm{t}_cap', f'find v(xdut.cap) at={start + 650}p', 1
        for rail in ['core', 'ctrl']:
            yield f'm{t}_{rail}', f'integ i(V{rail}) from={start - 50}p to={start + 950}p', None
    # Check both storage nodes of every unselected neighbor for disturb.
    written = {addr for _, addr, _ in OPS}
    for addr, initial in enumerate(INITIAL):
        if addr not in written:
            for node, value in [('q', initial), ('qb', 1 - initial)]:
                op = 'min' if value else 'max'
                yield f'mguard{addr}_{node}', f'{op} v(xdut.{node}{suffix(addr)}) from=100p', value


def deck(model_text, corner, bitline_ff, step_ps=2):
    vdd, temp, _ = CORNERS[corner]
    yield f'OpenGPU VRF {corner} column'
    yield model_text
    yield '.options cshunt=2e-17 method=gear maxord=2 reltol=0.003 num_threads=1'
    yield '.options klu'
    yield f'.temp {temp}'
    yield f'Vcore vcore 0 {vdd}'
    yield f'Vctrl vctrl 0 {vdd}'
    yield from stimulus(vdd)
    for line in array(slice_view=True):
        if line == '.ends vrf256x64':
            yield from loads(bitline_ff)
        yield line
    yield 'Xdut ' + ' '.join(ports(1)[:-1] + ['0']) + ' vrf256x64'
    yield 'Cout dout0 0 2f'
    yield '.ic v(dout0)=0 v(xdut.req)=0 v(xdut.weq)=0 v(xdut.d0)=0'
    yield '.ic ' + ' '.join(f'v(xdut.{p}p{i}_{j}q)={int(j != 0) * vdd}'
                         for p in 'rw' for i in range(4) for j in range(4))
    for address, bit in enumerate(INITIAL):
        s = suffix(address)
        yield f'.ic v(xdut.q{s})={bit * vdd} v(xdut.qb{s})={(1 - bit) * vdd}'
    yield f'.tran {step_ps:g}p {1000 * len(OPS) + 180}p'
    for name, query, _ in measures(vdd):
        yield f'.measure tran {name} {query}'
    yield '.control'
    yield 'pre_osdi ./bsimcmg.osdi'
    yield '.endc'
    yield '.end'


def check(log, corner):
    vdd = CORNERS[corner][0]
    values = {}
    expected = {name: target for name, _, target in measures(vdd)}
    for line in log.splitlines():
        if DIAGNOSTIC.search(line):
            raise ValueError(f'Unusable transient: {line[:200]}')
        match = re.match(r'^(m\w+)\s+=\s+(\S+)', line.strip())
        if match:
            key, raw = match.groups()
            value = float(raw)
            if key not in expected or key in values or not math.isfinite(value):
                raise ValueError(f'Invalid measurement {key}')
            values[key] = value
    missing = expected.keys() - values.keys()
    if missing:
        raise ValueError(f'Missing {len(missing)} measurements including {min(missing)}')
    errors = []
    for key, target in expected.items():
        if target is not None and abs(values[key] / vdd - target) > 0.20:
            errors.append(f'{key} = {values[key]:.4g} V expected {target * vdd:.3g} V')
    latest = 0
    for cycle, (ra, wa, _) in enumerate(OPS):
        for port, addr in zip('rw', (ra, wa)):
            if addr is not None:
                start = 200 + 1000 * cycle
                up, down = (values[f'm{cycle}_{port}{edge}'] * 1e12 - start for edge in ('up', 'dn'))
                if not (190 <= up < 530 and 650 <= down < 815):
                    errors.append(f'{cycle} {port} wordline active {up:.2f} to {down:.2f} ps')
                latest = max(latest, up)
    if errors:
        raise ValueError(f'{len(errors)} checks failed: ' + ', '.join(errors[:8]))

    def energy(cycle, rail):
        return -values[f'm{cycle}_{rail}'] * vdd * 1e15

    lines = [f'{corner} latest selected wordline at {latest:.1f} ps from start of rising clock edge',
             'read write data     column fJ  controls fJ']
    for i, (ra, wa, data) in enumerate(OPS):
        lines.append(f'{str(ra):>4} {str(wa):>5} {data:4d} {energy(i, "core"):13.3f} {energy(i, "ctrl"):12.3f}')
    return '\n'.join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--models', type=Path, required=True, help='directory of 7nm_*_160803.pm files')
    parser.add_argument('--osdi', type=Path, required=True, help='directory containing bsimcmg.osdi')
    parser.add_argument('--ngspice', default='ngspice', help='ngspice binary on PATH or absolute path')
    parser.add_argument('--corner', choices=CORNERS, required=True)
    parser.add_argument('--inventory', action='store_true', help='expand and count all 64 columns without simulation')
    parser.add_argument('--step-ps', default=2, type=float, help='maximum transient step in ps')
    parser.add_argument('--bitline-ff', default=4.0, type=float, help='extra lumped capacitance per bitline')
    args = parser.parse_args()
    if not all(math.isfinite(x) and x > 0 for x in (args.bitline_ff, args.step_ps)):
        parser.error('Bitline capacitance and step must be finite and positive')
    verified(args.osdi / 'bsimcmg.osdi', OSDI_SHA)
    source = models(args.models, args.corner)
    lines = inventory_deck(source) if args.inventory else deck(source, args.corner, args.bitline_ff, args.step_ps)
    netlist = '\n'.join(lines) + '\n'
    run = subprocess.run([args.ngspice, '-n', '-b'], cwd=args.osdi, text=True, input=netlist,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=3600)
    if run.returncode:
        message = next((line for line in run.stdout.splitlines()
                        if re.search('error|trouble|abort|failed', line, re.I)), run.stdout[-200:])
        raise RuntimeError(f'ngspice exited {run.returncode}: {message[:200]}')
    print(inventory(run.stdout) if args.inventory else check(run.stdout, args.corner))


if __name__ == '__main__':
    main()
