#!/usr/bin/env python3
"""Probe the full VRF in DC and a 256-cell column in transient simulation."""
import argparse
import hashlib
from itertools import chain
import math
from pathlib import Path
import re
import subprocess

from vrf_array import (array, array_view, bank_pulse, BANKS, BITS, CAPTURE_GATE, CAPTURE_INVERTER, cells,
                       CLOCK_DRIVER, data_register, phases, ports, predecode, ROWS)

CORNERS = {
    'TT': (0.70, 25, '684708eec0f7d5960be1df6a045de811c8dd2d6b0e1ed7d0f805a3f697f262fc'),
    'SS': (0.63, 100, 'ae06193a1a31e72d759a852dabda5b4c02b631068a34a02731e7285fa7e7b302'),
    'FF': (0.77, 0, 'cdb1f67e81cbfb49cd9f570c276dcdbab860cd1f06deb1878d0e1137911c5b56'),
}
OSDI_SHA = '58a7f8b2e8746f26531b23529e60f7a6ed4181dc5a4e3f92f7fd0f0a5a296d35'
CLK_MIDPOINT_PS = 6
DIAGNOSTIC = re.compile(r'\b(error|warning|aborted|failed|ignored|unrecognized)\b', re.I)
# Read address, write address and data. Exercise opposite polarities, simultaneous
# accesses both within and across subarrays, write-only hold, read-only and idle.
OPS = [(None, 0, 1), (0, 63, 0), (63, 0, 0), (0, 63, 1), (63, 65, 0),
       (65, 158, 1), (158, 255, 0), (255, None, 0), (None, 255, 1),
       (255, None, 0), (None, None, 0), (None, None, 0),
       (0, 255, 0), (255, None, 0)]
INITIAL = [int(address not in (0, 158)) for address in range(BANKS * ROWS)]
TRANSITIONS = [(old, new) for old in range(4) for new in range(4) if old != new]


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


def standby_deck(model_text, corner):
    vdd, temp, _ = CORNERS[corner]
    yield f'VRF hold current {corner}'
    yield model_text
    yield '.options abstol=1e-18 reltol=1e-6 gmin=1e-15 num_threads=1'
    yield f'.temp {temp}'
    # Remove only the read stack to compare with the same 6T storage circuit.
    cell = cells().split('.ends vrf8t')[0] + '.ends vrf8t'
    yield cell
    yield '\n'.join(line.replace('vrf8t', 'vrf6t') for line in cell.splitlines()
                    if not line.startswith('Nrd'))
    vectors = []
    for size in (6, 8):
        for data in (0, 1):
            tag = f'{size}{data}'
            for rail in ('dd', 'wr', 'rd'):
                yield f'V{rail}{tag} {rail}{tag} 0 {vdd}'
            yield (f'X{tag} q{tag} qb{tag} wr{tag} wr{tag} rd{tag} 0 0 '
                   f'dd{tag} 0 vrf{size}t')
            # A DC convergence hint only. No voltage source forces Q or QB.
            yield f'.nodeset v(q{tag})={data * vdd} v(qb{tag})={(1 - data) * vdd}'
            vectors.append(f'v(q{tag}) v(qb{tag}) i(vdd{tag}) i(vwr{tag}) i(vrd{tag})')
    yield '.control'
    yield 'pre_osdi ./bsimcmg.osdi'
    yield 'op'
    for names in vectors:
        yield 'print ' + names
    yield 'quit'
    yield '.endc'
    yield '.end'


def read_dc(log):
    results = {}
    for line in log.splitlines():
        if DIAGNOSTIC.search(line):
            raise ValueError(f'Invalid operating point: {line[:200]}')
        sample = re.fullmatch(r'([iv]\([\w.]+\))\s*=\s*(\S+)', line.strip())
        if sample:
            key, raw = sample.groups()
            value = float(raw)
            if key in results or not math.isfinite(value):
                raise ValueError(f'Bad DC value for {key}')
            results[key] = value
    return results


def standby(log, corner):
    vdd = CORNERS[corner][0]
    results = read_dc(log)

    def read(key):
        if key not in results:
            raise ValueError(f'Missing DC value for {key}')
        return results.pop(key)

    def power(size, data):
        tag = f'{size}{data}'
        for node, state in (('q', data), ('qb', 1 - data)):
            if abs(read(f'v({node}{tag})') / vdd - state) > .2:
                raise ValueError(f'Wrong hold state for {tag}')
        dd, wr, rd = (-read(f'i(v{rail}{tag})') for rail in ('dd', 'wr', 'rd'))
        if dd <= 0 or wr <= 0 or (rd != 0 if size == 6 else rd <= 0):
            raise ValueError(f'Unexpected standby rail current for {tag}')
        return (dd + wr + rd) * vdd * 1e12

    lines = [f'{corner} Q     6T pW     8T pW    8T / (2 x 6T)']
    for data in (0, 1):
        six, eight = power(6, data), power(8, data)
        lines.append(f'   {data} {six:9.3f} {eight:9.3f} {eight / (2 * six):15.2%}')
    if results:
        raise ValueError(f'Unexpected DC result {min(results)}')
    return '\n'.join(lines)


def idle_levels(tag, data, target):
    if target in ('read', 'write'):
        if target == 'read':
            yield f'v(x{tag}.cap)', 0
            yield f'v(x{tag}.capb)', 1
        for bank in range(BANKS):
            yield f'v(x{tag}.{target[0]}{bank}_pulse)', 0
        return
    if target == 'dinb':
        yield f'v(dinb{tag})', 1 - data
        return
    if data is not None:
        for line in ('wbl', 'wblb', 'rbl', 'sense'):
            yield f'v({line}{tag})', int(line != 'sense')
        for row in range(ROWS):
            yield f'v(q{tag}_{row})', data
            yield f'v(qb{tag}_{row})', 1 - data
        return
    # With the port enables low, t1 is high and all pulse outputs are low.
    for i in range(1, 54):
        yield f'v(x{tag}.t{i})', i % 2
    for pulse in ('window', 'fire', 'sample'):
        yield f'v(x{tag}.{pulse})', 0


def idle_columns(vdd):
    # Original column with a two-fin sense inverter and eight-fin precharge.
    yield '.subckt old_column din dinb we evaluate wbl wblb rbl sense vp vn'
    yield 'Xw dinb we wbl vp vn nand2 f=6'
    yield 'Xwb din we wblb vp vn nand2 f=6'
    yield 'Npre rbl evaluate vp vp pmos_rvt l=21n nfin=8'
    yield 'Xsense rbl sense vp vn inv'
    yield '.ends old_column'
    for version in ('reference', 'macro'):
        column = 'old_column' if version == 'reference' else 'column'
        for data in (0, 1):
            tag = f'{version}{data}'
            yield f'V{tag} {tag} 0 {vdd}'
            lines = f'wbl{tag} wblb{tag} rbl{tag}'
            yield f'X{tag} 0 {tag} 0 0 {lines} sense{tag} {tag} 0 {column}'
            # Start the DC solve near the precharged state. The cell and
            # column levels are checked again after releasing these guesses.
            yield '.nodeset ' + ' '.join(f'v({line})={vdd}' for line in lines.split())
            for row in range(ROWS):
                name = f'{tag}_{row}'
                yield f'X{name} q{name} qb{name} {lines} 0 0 {tag} 0 vrf8t'
                yield f'.nodeset v(q{name})={data * vdd} v(qb{name})={(1 - data) * vdd}'


def idle_deck(model_text, corner, target):
    vdd, temp, _ = CORNERS[corner]
    yield f'VRF idle {target} {corner}'
    yield model_text
    yield cells()
    yield '.options abstol=1e-18 reltol=1e-6 gmin=1e-15 num_threads=1'
    yield f'.temp {temp}'
    # Solve the two circuits separately. Gmin stepping on the phase
    # generator can otherwise erase the initial state of the SRAM cells.
    if target == 'phases':
        for tag in ('reference', 'macro'):
            yield f'V{tag} {tag} 0 {vdd}'
            yield f'.subckt {tag} re we clk clkb vctrl vss'
            yield from phases(reference=tag == 'reference')
            yield f'.ends {tag}'
            yield f'X{tag} 0 0 0 {tag} {tag} 0 {tag}'
            # Seed the static chain for the DC solve. ngspice releases
            # these guesses before we check all stage and pulse levels.
            yield '.nodeset ' + ' '.join(f'v(x{tag}.t{i})={(i % 2) * vdd:g}' for i in range(1, 54))
    elif target in ('read', 'write'):
        # Clamp all selects and FIRE low. Only the read rail includes capture.
        port = target[0]
        enables = ['fire'] + [f'{port}{i}_sel' for i in range(BANKS)]
        if target == 'read':
            enables = ['req', 'sample'] + enables
        for tag in ('reference', 'macro'):
            yield f'V{tag} {tag} 0 {vdd}'
            yield f'.subckt {tag} ' + ' '.join(enables) + ' vctrl vss'
            if target == 'read':
                if tag == 'reference':
                    yield 'Xcap req sample cap vctrl vss and2 f=32 front=8'
                    yield 'Xcapb cap capb vctrl vss inv f=24'
                else:
                    yield CAPTURE_GATE
                    yield CAPTURE_INVERTER
            for i in range(BANKS):
                if tag == 'reference':
                    yield f'X{port}{i}_pulse {port}{i}_sel fire {port}{i}_pulse vctrl vss and2 f=48 front=10'
                else:
                    yield bank_pulse(i, port)
            yield f'.ends {tag}'
            yield f'X{tag} ' + '0 ' * len(enables) + f'{tag} 0 {tag}'
    elif target == 'dinb':
        # Include current at the input clamp when D is tied to the high rail.
        for version, inverter in (('reference', 'inv f=5'), ('macro', 'dinb_inv')):
            for data in (0, 1):
                tag = f'{version}{data}'
                yield f'V{tag} {tag} 0 {vdd}'
                yield f'X{tag} {tag if data else 0} dinb{tag} {tag} 0 {inverter}'
    else:
        yield from idle_columns(vdd)
    yield '.control'
    yield 'pre_osdi ./bsimcmg.osdi'
    yield 'op'
    for version in ('reference', 'macro'):
        for data in ((None,) if target in ('phases', 'read', 'write') else (0, 1)):
            tag = version if data is None else f'{version}{data}'
            yield f'print i(v{tag})'
            for node, _ in idle_levels(tag, data, target):
                yield 'print ' + node
    yield 'quit'
    yield '.endc'
    yield '.end'


def idle_power(log, corner, target):
    vdd = CORNERS[corner][0]
    results = read_dc(log)

    def power(version, data):
        tag = version if data is None else f'{version}{data}'
        for node, expected in idle_levels(tag, data, target):
            if node not in results or abs(results.pop(node) / vdd - expected) > .2:
                raise ValueError(f'Missing or wrong idle level at {node}')
        current = -results.pop(f'i(v{tag})', 0)
        if current <= 0:
            raise ValueError(f'Missing or invalid idle current for {tag}')
        return current * vdd * 1e9

    lines = [f'{corner} idle power (nW)       reference       macro      change']
    cases = {'phases': [('pulse generator', None)],
             'read': [('read and capture', None)],
             'write': [('write pulses', None)],
             'column': [('column Q=0', 0), ('column Q=1', 1)],
             'dinb': [('DINB driver D=0', 0), ('DINB driver D=1', 1)]}[target]
    for name, data in cases:
        old = power('reference', data)
        new = power('macro', data)
        lines.append(f'{name:<22} {old:12.4f} {new:11.4f} {new-old:+11.4f}')
    if results:
        raise ValueError(f'Unexpected DC result {min(results)}')
    return '\n'.join(lines)


def latch_levels(path, state):
    yield f'v(xdut.{path}.gated)', state
    yield f'v(xdut.{path}.qb)', 1 - state


def ff_levels(path, state, *, incoming=None):
    master = state if incoming is None else incoming
    yield f'v(xdut.{path}.m)', master
    yield from latch_levels(path + '.xm', master)
    yield from latch_levels(path + '.xs', state)


def decoder_guesses(width):
    # A disabled wordline gate can leave three series nodes floating.
    # Seed the internal NAND stacks without driving any settled voltages.
    banks = (f'{port}{bank}_{gate}' for port in 'rw'
             for bank in range(BANKS) for gate in ('sel', 'pulse'))
    for inst in ('sample', 'fire', 'cap', 'rwin', 'wwin', *banks):
        yield f'v(xdut.x{inst}.yb)', 1
        yield f'v(xdut.x{inst}.xand.mid)', 0
    yield 'v(xdut.xwin.mid)', 0
    yield 'v(xdut.xt1.xstart.mid)', 0
    for port in 'rw':
        for pair in range(4):
            for index in range(4):
                yield f'v(xdut.x{port}p{pair}_{index}decode.mid)', 0
        for bank in range(BANKS):
            for row in range(ROWS):
                node = f'xdut.x{port}{bank}_wl{row}'
                yield f'v({node}.y)', 1
                for index in range(3):
                    yield f'v({node}.s{index})', 0
    for bit in range(width):
        for bank in range(BANKS):
            for gate in ('w', 'wb'):
                yield f'v(xdut.xcol{bank}_{bit}.x{gate}.mid)', 0


def idle_guesses(data, *, width=BITS, first_write=False):
    # Before the first rising edge the master latches can already see
    # the initial write request and all-ones data. The slaves still hold.
    write = int(first_write)
    yield from macro_levels(data, storage=False, width=width)
    yield from latch_levels('xt1.xarm', write)
    for port in 'rw':
        for bit in range(8):
            yield f'v(xdut.{port}a{bit}b)', 1
        yield from ff_levels(f'x{port}en', 0, incoming=write if port == 'w' else 0)
        for pair in range(4):
            for index in range(4):
                prefix = f'xdut.{port}p{pair}_{index}'
                yield f'v({prefix}d)', int(index != 0)
                if pair != 3:
                    yield f'v({prefix}a)', int(index == 0)
                    yield f'v({prefix}b)', int(index != 0)
                yield from ff_levels(f'x{port}p{pair}_{index}ff', int(index != 0))
    for bit in range(width):
        yield from ff_levels(f'xdata{bit}', 0, incoming=write)
        for line in ('s0', 's1', 's2', 'yb'):
            yield f'v(xdut.xout{bit}.{line})', 1
        yield f'v(xdut.xout{bit}.y)', 0
        yield from latch_levels(f'xout{bit}.xhold', data)
    for node in ('mid', 'idle', 'request', 'active'):
        yield f'v(xdut.xt1.{node})', 1 - write if node in ('mid', 'idle') else write


def storage_nodes(bank, bit):
    for row in range(ROWS):
        pos = f'{bank}_{bit}_{row}'
        yield f'xdut.q{pos}', f'xdut.qb{pos}'


def macro_levels(data, *, storage=True, width=BITS):
    # CLK, DIN, addresses and requests are held low after an idle cycle.
    yield 'v(xdut.clkb)', 1
    yield from idle_levels('dut', None, 'phases')
    yield from idle_levels('dut', None, 'read')
    yield from idle_levels('dut', None, 'write')
    for port in 'rw':
        yield f'v(xdut.{port}eq)', 0
        yield f'v(xdut.{port}win)', 0
        for pair in range(4):
            for index in range(4):
                node = f'xdut.{port}p{pair}_{index}'
                yield f'v({node}q)', int(index != 0)
                yield f'v({node})', int(index == 0)
        for bank in range(BANKS):
            yield f'v(xdut.{port}{bank}_sel)', 0
            for row in range(ROWS):
                yield f'v(xdut.{port}{bank}_wl{row})', 0
    for bit in range(width):
        yield f'v(xdut.d{bit})', 0
        yield f'v(xdut.d{bit}b)', 1
        yield f'v(dout{bit})', data
        for bank in range(BANKS):
            suffix = f'{bank}_{bit}'
            for line in ('wbl', 'wblb', 'rbl', 'sense'):
                yield f'v(xdut.{line}{suffix})', int(line != 'sense')
            if storage:
                for q, qb in storage_nodes(bank, bit):
                    yield f'v({q})', data
                    yield f'v({qb})', 1 - data


def storage_startup(data, width, copies):
    # One temporary DC guess initializes both sides of every latch. After
    # ngspice releases it, only Rinit drives seed. At zero volts the two
    # behavioral currents vanish regardless of storage or supply voltage.
    cells = (pair for bit in range(width) for bank in range(BANKS)
             for pair in storage_nodes(bank, bit))
    conductance = copies * 0.001
    for index, (q, qb) in enumerate(cells, start=1):
        high, low = (q, qb) if data else (qb, q)
        yield f'Binit{index} {high} vcore I=V(seed)*V({high},vcore)*{conductance:g}'
        yield f'BinitL{index} {low} 0 I=V(seed)*V({low})*{conductance:g}'
    yield 'Rinit seed 0 1k'
    yield '.nodeset v(seed)=1'


def macro_idle_deck(model_text, corner, data, *, uniform=False):
    vdd, temp, _ = CORNERS[corner]
    width, copies = (1, BITS) if uniform else (BITS, 1)
    label = 'uniform columns' if uniform else 'full macro'
    yield f'VRF {label} DC hold {corner} Q={data}'
    yield model_text
    yield '.options abstol=1e-18 reltol=1e-6 gmin=1e-15 num_threads=1'
    yield '.options klu'
    yield f'.temp {temp}'
    yield from array_view(width, copies=copies)
    yield f'Vcore vcore 0 {vdd}'
    yield f'Vctrl vctrl 0 {vdd}'
    pins = [pin if pin.startswith('dout') or pin in ('vcore', 'vctrl') else '0'
            for pin in ports(width)]
    yield 'Xdut ' + ' '.join(pins) + ' vrf256x64'
    # Internal latch, decoder and output stack guesses help the initial
    # solve. Test the settled DC voltages again after ngspice releases them.
    levels = list(idle_guesses(data, width=width))
    if uniform or corner != 'TT':
        levels.extend(decoder_guesses(width))
    for i in range(0, len(levels), 6):
        yield '.nodeset ' + ' '.join(f'{name}={vdd * state:g}' for name, state in levels[i:i + 6])
    yield from storage_startup(data, width, copies)
    yield '.control'
    yield 'pre_osdi ./bsimcmg.osdi'
    yield 'set numdgt=9'
    # Request a direct operating point without fallback transient startup.
    yield 'optran 1 0 0 0 0 0'
    yield 'op'
    yield 'print v(seed)'
    yield 'print i(vcore) i(vctrl)'
    levels = list(macro_levels(data, width=width))
    for i in range(0, len(levels), 96):
        yield 'print ' + ' '.join(name for name, _ in levels[i:i + 96])
    yield 'quit'
    yield '.endc'
    yield '.end'


def macro_idle_power(log, corner, data, *, uniform=False):
    values = read_dc(log)
    if values.pop('v(seed)', None) != 0:
        raise ValueError('Missing or unreleased storage initialization')
    vdd = CORNERS[corner][0]
    for name, state in macro_levels(data, width=1 if uniform else BITS):
        if name not in values or abs(values.pop(name) / vdd - state) > .2:
            raise ValueError(f'Wrong or missing idle level for {name}')
    core = -values.pop('i(vcore)', 0) * vdd * 1e6
    ctrl = -values.pop('i(vctrl)', 0) * vdd * 1e6
    if values or min(core, ctrl) <= 0 or not math.isfinite(core + ctrl):
        raise ValueError('Invalid macro DC supply measurements')
    label = 'uniform columns' if uniform else 'full macro'
    return (f'{corner} {label} Q={data} idle power (uW) core {core:.6f}, '
            f'controls {ctrl:.6f}, total {core + ctrl:.6f}')


def clock_pulse(vdd, reference_ps, slew_ps):
    """Keep both half-supply crossings fixed as the full linear ramp changes."""
    # The last precharge test is at +975 ps. Even the next 60 ps ramp
    # starts after it, at +976 ps. Keep data and all sample times fixed.
    if not 0 < slew_ps <= 60:
        raise ValueError('CLK ramp must be positive and at most 60 ps')
    start = reference_ps + CLK_MIDPOINT_PS - slew_ps / 2
    return f'PULSE(0 {vdd} {start:g}p {slew_ps:g}p {slew_ps:g}p {500 - slew_ps:g}p 1n)'


def clock_measures(vdd, slew_ps=12):
    # Measure the second period, after both drivers have switched once.
    # Check the plateau until 10 ps before the next ramp begins.
    end = 1706 - slew_ps / 2 - 10
    for tag in ('reference', 'macro'):
        node = f'clkb_{tag}'
        yield f'm_{tag}_low', f'max v({node}) from=1450p to={end:g}p', 0
        yield f'm_{tag}_high', f'min v({node}) from=1950p to={end + 500:g}p', 1
        for edge, t in (('fall', 1200), ('rise', 1700)):
            yield f'm_{tag}_{edge}', f'when v({node})={vdd / 2} {edge}=1 td={t}p', None
        yield f'm_{tag}_rail', f'integ i(Vdd_{tag}) from=1150p to=2150p', None
        # Charge supplied on the rising edge, excluding recovery on the falling edge.
        yield f'm_{tag}_pin', f'integ i(Vclk_{tag}) from=1150p to=1650p', None


def clock_deck(model_text, corner, step_ps, *, slew_ps=12):
    vdd, temp, _ = CORNERS[corner]
    yield f'VRF inverted clock load {corner}'
    yield model_text
    yield cells()
    yield '.options method=gear maxord=2 reltol=0.003 num_threads=1 klu'
    yield f'.temp {temp}'
    for tag, driver in [('reference', 'Xclkb clk clkb vctrl vss inv f=48'), ('macro', CLOCK_DRIVER)]:
        yield f'.subckt {tag} clk clkb vctrl vss'
        yield driver
        yield f'.ends {tag}'
        yield f'Vdd_{tag} vdd_{tag} 0 {vdd}'
        yield f'Vclk_{tag} clk_{tag} 0 {clock_pulse(vdd, 200, slew_ps)}'
        yield f'X{tag} clk_{tag} clkb_{tag} vdd_{tag} 0 {tag}'
        # 58.140 fF of CLKB metal plus 98 omitted flops at 54 fF per 63.
        yield f'Cload_{tag} clkb_{tag} 0 142.14f'
    yield f'.tran {step_ps:g}p 2200p'
    for key, query, _ in clock_measures(vdd, slew_ps):
        yield f'.measure tran {key} {query}'
    yield '.control'
    yield 'pre_osdi ./bsimcmg.osdi'
    yield '.endc'
    yield '.end'


def clock_power(log, corner, *, slew_ps=12):
    vdd = CORNERS[corner][0]
    values = read_measurements(log, vdd, clock_measures(vdd, slew_ps))
    lines = [f'{corner} CLKB      fall ps   rise ps   VDD fJ   CLK fC']
    for tag in ('reference', 'macro'):
        fall = values[f'm_{tag}_fall'] * 1e12 - 1206
        rise = values[f'm_{tag}_rise'] * 1e12 - 1706
        energy = -values[f'm_{tag}_rail'] * vdd * 1e15
        charge = -values[f'm_{tag}_pin'] * 1e15
        if not (0 < fall < 244 and 0 < rise < 244 and energy > 0 and charge > 0):
            raise ValueError(f'Invalid clock measurement for {tag}')
        lines.append(f'{tag:<10} {fall:8.2f} {rise:9.2f} {energy:8.3f} {charge:8.3f}')
    return '\n'.join(lines)


def address_measures(*, inputs=False):
    # Row predecode captures one active-low term. Both bits may change.
    for cycle, (_, new) in enumerate(TRANSITIONS):
        edge = 300 + 1000 * cycle
        if inputs:
            # Also observe the enable flops, one write data bit and its complement.
            levels = {f'rp0_{i}q': int(i != new) for i in range(4)}
            levels.update(req=new & 1, weq=new >> 1, d0=new & 1, d0b=1 - (new & 1))
            for net, level in levels.items():
                extreme = 'min' if level else 'max'
                query = f'{extreme} v(xaddr.{net}) from={edge + 150}p to={edge + 850}p'
                yield f'm{cycle}_{net}', query, level
        else:
            for i in range(4):
                for offset in (150, 850):
                    name = f'm{cycle}_q{i}_{offset}'
                    yield name, f'find v(xaddr.rp0_{i}q) at={edge + offset}p', int(i != new)
        # In this bench the two independent input waves also exercise the
        # enable latch. Reversing the inputs must neither start
        # a late pulse nor truncate an already running pulse.
        extreme = 'max' if new else 'min'
        yield (f'm{cycle}_gate', f'{extreme} v(xaddr.t1) from={edge + 45}p to={edge + 490}p',
               int(new == 0))
        yield f'm{cycle}_restore', f'find v(xaddr.t1) at={edge + 850}p', 1


def input_loads(buses, bit):
    """Attach M3-M5 capacitance to nets present in the input fixture."""
    # RE and DIN follow RA0. WE follows RA1. The primary sources are ideal.
    names = ['clk', 'clkb', 't1', 'req', 'weq', 'ra0', 'ra0b', 'ra1', 'ra1b']
    names.extend(f'rp0_{i}{suffix}' for i in range(4) for suffix in 'dqab')
    mapping = {name: name for name in names}
    mapping.update({'re': 'ra0', 'we': 'ra1', f'din{bit}': 'ra0',
                    f'DIN[{bit}]': 'd0', f'DINB[{bit}]': 'd0b'})
    for label, node in mapping.items():
        ff = buses.get(label, 0)
        if not math.isfinite(ff) or ff <= 0:
            raise ValueError(f'Missing or invalid input routing load for {label}')
        yield f'Cbus_{label} {node} vss {ff:.8g}f'


def dinb_limits(values):
    """Report the worst low and high levels across the checked windows."""
    lows, highs = [], []
    for cycle, (_, data) in enumerate(TRANSITIONS):
        voltage = values[f'm{cycle}_d0b']
        (lows if data & 1 else highs).append(voltage)
    return f'DINB low max {max(lows) * 1000:.2f} mV, high min {min(highs) * 1000:.2f} mV'


def address_deck(model_text, corner, *, window=None, step_ps=2, loads=(), slew_ps=12):
    setup, hold = window if window is not None else (168, 50)
    if not (-250 < -setup - 12 < -setup < hold < hold + 12 < 735):
        raise ValueError('Input transitions overlap or leave the clock cycle')
    vdd, temp, _ = CORNERS[corner]
    yield f'OpenGPU VRF address capture {corner}'
    yield model_text
    yield cells()
    yield '.options cshunt=2e-17 method=gear maxord=2 reltol=0.003 num_threads=1'
    yield '.options klu'
    yield f'.temp {temp}'
    yield f'Vctrl vctrl 0 {vdd}'
    yield f'Vclk clk 0 {clock_pulse(vdd, 300, slew_ps)}'
    for bit in range(2):
        points = ['0 0']
        for cycle, (old, new) in enumerate(TRANSITIONS):
            edge = 300 + 1000 * cycle
            before, after = (((n >> bit) & 1) * vdd for n in (old, new))
            points.extend([f'{edge - 250}p {before}', f'{edge - setup - 12}p {before}',
                           f'{edge - setup}p {after}', f'{edge + hold}p {after}',
                           f'{edge + hold + 12}p {before}', f'{edge + 735}p {before}'])
        yield f'Va{bit} ra{bit} 0 PWL({" ".join(points)})'
    # Exercise one actual two-bit row predecoder and the input loads of
    # its four captured terms. Scale the column bench clock load from
    # 63 omitted data flops to the remaining inputs out of 98 total.
    yield '.subckt address clk ra0 ra1 vctrl vss'
    yield CLOCK_DRIVER
    yield 'Xt1 ra0 ra1 clk clkb t1 vctrl vss phase_start'
    # T1 now drives both the first delay inverter and the capture gate.
    # Tie the other input low to isolate the load from the rest of the chain.
    for line in phases():
        if line.startswith('Xt2 '):
            yield line
        elif line.startswith('Xsample '):
            yield line.replace(' t34 ', ' vss ')
    if window is not None:
        # The same 12 two-bit transitions exercise RE/WE and both DIN polarities.
        # Tie off the second inputs of the fanout gates to isolate their loads.
        for port, bit in (('r', 0), ('w', 1)):
            enable, gate = list(predecode(port))[-2:]
            yield enable.replace(f' {port}e ', f' ra{bit} ')
            yield gate.replace(' window ', ' vss ')
        yield CAPTURE_GATE.replace(' sample ', ' vss ')
        for line in data_register(0):
            yield line.replace(' din0 ', ' ra0 ')
        for bank in range(BANKS):
            for node in ('d0', 'd0b'):
                yield f'Xload{bank}{node} {node} vss load{bank}{node} vctrl vss nand2 f=6'
        yield from loads
    omitted = 91 if window is not None else 94
    yield f'Cclkb clkb vss {54 * omitted / 63:g}f'
    gates = {line.split()[0]: line for line in predecode('r')}
    for bit in range(2):
        yield gates[f'Xrinv{bit}']
    for i in range(4):
        for stage in ('decode', 'ff', 'a', 'b'):
            yield gates[f'Xrp0_{i}{stage}']
    yield '.ends address'
    yield 'Xaddr clk ra0 ra1 vctrl 0 address'
    yield '.ic ' + ' '.join(f'v(xaddr.rp0_{i}q)={int(i != 0) * vdd}' for i in range(4))
    yield f'.tran {step_ps:g}p {1000 * len(TRANSITIONS) + 200}p'
    for name, query, _ in address_measures(inputs=window is not None):
        yield f'.measure tran {name} {query}'
    yield '.control'
    yield 'pre_osdi ./bsimcmg.osdi'
    yield '.endc'
    yield '.end'


def stimulus(vdd, slew_ps=12, *, operations=OPS):
    # The data ramps stay at 12 ps. CLK crosses half supply at 206 ps, 1206 ps etc.
    yield f'Vclk clk 0 {clock_pulse(vdd, 200, slew_ps)}'

    def wave(name, bits):
        values = [f'0 {bits[0] * vdd}']
        for cycle, (previous, new) in enumerate(zip(bits, bits[1:]), start=1):
            if previous != new:
                t = 1000 * cycle + 20
                values.append(f'{t}p {previous * vdd} {t + 12}p {new * vdd}')
        return f'V{name} {name} 0 PWL({" ".join(values)})'

    for idx, port in enumerate('rw'):
        yield wave(f'{port}e', [int(op[idx] is not None) for op in operations])
        for bit in range(8):
            yield wave(f'{port}a{bit}', [((op[idx] or 0) >> bit) & 1 for op in operations])
    yield wave('din0', [data for _, _, data in operations])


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


def suffix(address, bit=0):
    return f'{address // ROWS}_{bit}_{address % ROWS}'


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
    if cells != 8 * ROWS * BANKS * BITS or len(names) != 142432:
        raise ValueError(f'Wrong expansion, {cells} array transistors of {len(names)} total')
    return f'{len(names)} transistors including {cells} in the bitcells'


def measures(vdd, *, operations=OPS, receiver=False):
    """Return ngspice statements and their expected voltage levels in VDD units."""
    memory = INITIAL.copy()
    output = 0
    for t, (ra, wa, data) in enumerate(operations):
        start = 200 + 1000 * t
        held = output
        if ra is not None:
            output = memory[ra]
        if wa is not None:
            memory[wa] = data
        yield f'm{t}_out', f'find v(dout0) at={start + 900}p', output
        if receiver:
            yield f'm{t}_load', f'find v(receiver) at={start + 900}p', output
        # A quiet column still has input clock activity. Check the internal
        # pulse generator itself, including the first access after idle.
        busy = ra is not None or wa is not None
        for signal in ('window', 'fire', 'sample'):
            yield (f'm{t}_{signal}',
                   f'max v(xdut.{signal}) from={start}p to={start + 975}p', int(busy))
        if not busy:
            yield f'm{t}_stop', f'min v(xdut.t1) from={start}p to={start + 975}p', 1
        if output != held:
            threshold, edge = (.8, 'rise') if output else (.2, 'fall')
            yield f'm{t}_valid', f'when v(dout0)={threshold * vdd} {edge}=1 td={start}p', None
            if receiver:
                yield f'm{t}_arrival', f'when v(receiver)={threshold * vdd} {edge}=1 td={start}p', None
                # The receiving gate's SLVT Liberty measures slew at 10% and 90%.
                begin, end = (.1, .9) if output else (.9, .1)
                yield f'm{t}_begin', f'when v(receiver)={begin * vdd} {edge}=1 td={start}p', None
                yield f'm{t}_mid', f'when v(receiver)={.5 * vdd} {edge}=1 td={start}p', None
                yield f'm{t}_end', f'when v(receiver)={end * vdd} {edge}=1 td={start}p', None
        for port, address in zip('rw', (ra, wa)):
            for other in range(BANKS):
                if address is None or other != address // ROWS:
                    yield (f'm{t}_{port}off{other}',
                           f'max v(xdut.{port}{other}_sel) from={start}p to={start + 975}p', 0)
            if address is None:
                continue
            bank, row = divmod(address, ROWS)
            wl = f'xdut.{port}{bank}_wl{row}'
            sel = f'xdut.{port}{bank}_sel'
            yield f'm{t}_{port}selup', f'when v({sel})={vdd / 2} rise=1 td={start}p', None
            yield f'm{t}_{port}seldn', f'when v({sel})={vdd / 2} fall=1 td={start}p', None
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
            yield f'm{t}_cap', f'find v(xdut.cap) at={start + 600}p', 1
            yield f'm{t}_capup', f'when v(xdut.cap)={vdd / 2} rise=1 td={start}p', None
            yield f'm{t}_capdn', f'when v(xdut.cap)={vdd / 2} fall=1 td={start}p', None
        for rail in ['core', 'ctrl']:
            yield f'm{t}_{rail}', f'integ i(V{rail}) from={start - 50}p to={start + 950}p', None
    # Check both storage nodes of every unselected neighbor for disturb.
    written = {addr for _, addr, _ in operations}
    for addr, initial in enumerate(INITIAL):
        if addr not in written:
            for node, value in [('q', initial), ('qb', 1 - initial)]:
                op = 'min' if value else 'max'
                yield f'mguard{addr}_{node}', f'{op} v(xdut.{node}{suffix(addr)}) from=100p', value


def wordline_measures(vdd, cycles):
    if not 1 <= cycles <= len(OPS):
        raise ValueError('Wordline cycle count outside stimulus')
    names = {f'm{i}_{port}{edge}' for i, op in enumerate(OPS[:cycles])
             for port, address in zip('rw', op) if address is not None for edge in ('up', 'dn')}
    queries = [q for q in measures(vdd) if q[0] in names]
    if {q[0] for q in queries} != names:
        raise ValueError('Missing wordline query')
    return queries


def initial_state(vdd, width=1):
    for bit in range(1, width):
        yield f'.ic v(dout{bit})=0 v(xdut.d{bit})=0'
    yield '.ic v(dout0)=0 v(xdut.req)=0 v(xdut.weq)=0 v(xdut.d0)=0'
    yield '.ic ' + ' '.join(f'v(xdut.{p}p{i}_{j}q)={int(j != 0) * vdd}'
                           for p in 'rw' for i in range(4) for j in range(4))
    for address, state in enumerate(INITIAL):
        for bit in range(width):
            s = suffix(address, bit)
            yield f'.ic v(xdut.q{s})={state * vdd} v(xdut.qb{s})={(1 - state) * vdd}'


def first_write_state(vdd, width):
    """Keep the original .ic values and seed the remaining nodes for the DC solve."""
    initial = list(initial_state(vdd, width))
    yield from initial
    assigned = {term.split('=')[0] for line in initial for term in line.split()[1:]}
    for address in range(len(INITIAL)):
        yield f'.nodeset v(xdut.xbit{suffix(address)}.mid)=0'
    guesses = idle_guesses(0, width=width, first_write=True)
    for node, level in chain(guesses, decoder_guesses(width)):
        if node not in assigned:
            yield f'.nodeset {node}={level * vdd:g}'


def deck(model_text, corner, bitline_ff, step_ps=2, *, routed=None, guess_read_stack=False, guess_clkb=False,
         guess_first_write=False, slew_ps=12, wordline_cycles=None, output_load=None):
    if guess_first_write and (guess_read_stack or guess_clkb):
        raise ValueError('The first-write guesses already include the read stacks and CLKB')
    vdd, temp, _ = CORNERS[corner]
    yield f'OpenGPU VRF {corner} column'
    yield model_text
    yield '.options cshunt=2e-17 method=gear maxord=2 reltol=0.003 num_threads=1'
    yield '.options klu'
    yield f'.temp {temp}'
    yield f'Vcore vcore 0 {vdd}'
    yield f'Vctrl vctrl 0 {vdd}'
    yield from stimulus(vdd, slew_ps)
    for line in array(slice_view=True) if routed is None else routed:
        if line == '.ends vrf256x64':
            if routed is None:
                yield from loads(bitline_ff)
            yield 'Ccap cap vss 24f'
            yield 'Ccapb capb vss 24f'
            yield 'Cclkb clkb vss 54f'
        yield line
    yield 'Xdut ' + ' '.join(ports(1)[:-1] + ['0']) + ' vrf256x64'
    if output_load is None:
        yield 'Cout dout0 0 2f'
    else:
        yield from output_load.spice(corner)
    yield from first_write_state(vdd, 1) if guess_first_write else initial_state(vdd)
    if guess_clkb:
        # CLK starts at zero. Release the DC hint before the transient.
        yield f'.nodeset v(xdut.clkb)={vdd}'
    if guess_read_stack:
        # Help the initial DC solve on the distributed netlist. A nodeset
        # is released before convergence and does not drive the transient.
        for address in range(len(INITIAL)):
            yield f'.nodeset v(xdut.xbit{suffix(address)}.mid)=0'
    # Short sensitivity tests retain all preceding accesses, the complete
    # circuit and the original stimulus. Stop 900 ps after the last edge.
    if wordline_cycles is None:
        stop = 1000 * len(OPS) + 180
        queries = measures(vdd, receiver=output_load is not None)
    else:
        queries = wordline_measures(vdd, wordline_cycles)
        stop = 1000 * wordline_cycles + 100
    yield f'.tran {step_ps:g}p {stop}p'
    for name, query, _ in queries:
        yield f'.measure tran {name} {query}'
    yield '.control'
    yield 'pre_osdi ./bsimcmg.osdi'
    yield '.endc'
    yield '.end'


class VoltageError(ValueError):
    """Complete transient with one or more incorrect logic levels."""


def read_measurements(log, vdd, queries):
    values = {}
    expected = {name: target for name, _, target in queries}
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
    if errors:
        raise VoltageError(f'{len(errors)} voltage checks failed: ' + ', '.join(errors[:8]))
    return values


def valid_wordline(up, down):
    return 190 <= up < 530 and 650 <= down < 815


def check_wordlines(log, corner, cycles, *, include_passing=False):
    vdd = CORNERS[corner][0]
    values = read_measurements(log, vdd, wordline_measures(vdd, cycles))
    results = []
    failures = []
    passing = []
    for cycle, op in enumerate(OPS[:cycles]):
        for port, address in zip('rw', op):
            if address is None:
                continue
            name = f'm{cycle}_{port}'
            up, down = (values[name + edge] * 1e12 - (200 + 1000 * cycle) for edge in ('up', 'dn'))
            result = f'{name} {up:.2f}..{down:.2f} ps'
            if not valid_wordline(up, down):
                failures.append(f'{name} wordline active {up:.2f} to {down:.2f} ps')
            elif include_passing:
                passing.append(result)
            results.append(result)
    if failures:
        extra = ' (passed ' + ', '.join(passing) + ')' if passing else ''
        raise ValueError(f'{corner} failed {len(failures)} of {len(results)} wordline windows: '
                         + ', '.join(failures) + extra)
    return f'{corner} wordline edges only, ' + ', '.join(results)


def check(log, corner, *, uniform=False, receiver=False):
    return analyze(log, corner, uniform=uniform, receiver=receiver)[0]


def analyze(log, corner, *, uniform=False, receiver=False):
    """Check the complete transient before returning any receiver samples."""
    vdd = CORNERS[corner][0]
    queries = list(measures(vdd, receiver=receiver))
    values = read_measurements(log, vdd, queries)
    errors = []
    rises, falls, disables = [], [], []
    latest_data = 0
    arrivals = []
    slews = []
    samples = []
    release = math.inf
    capture = math.inf
    for cycle, (ra, wa, _) in enumerate(OPS):
        def crossing(key):
            return values[f'm{cycle}_{key}'] * 1e12 - (200 + 1000 * cycle)

        if f'm{cycle}_valid' in values:
            valid = crossing('valid')
            if not crossing('capup') < valid < 900:
                errors.append(f'{cycle} data crossing at {valid:.2f} ps')
            latest_data = max(latest_data, valid)
            if receiver:
                arrival = crossing('arrival')
                if not valid <= arrival < 900:
                    errors.append(f'{cycle} receiver crossing at {arrival:.2f} ps after pin at {valid:.2f} ps')
                arrivals.append((arrival, arrival - valid))
                begin, mid, end = crossing('begin'), crossing('mid'), crossing('end')
                if not (crossing('capup') < begin < mid < arrival < end < 1000 and end - begin <= 320):
                    errors.append(f'{cycle} receiver slew {end - begin:.2f} ps over {begin:.2f}..{end:.2f} ps, '
                                  f'midpoint {mid:.2f} ps')
                slews.append(end - begin)
                # OpenSTA uses the 50% crossing of both A and CLK. Keep the
                # arrival and slew from the same transition in both directions.
                edge = 'rise' if values[f'm{cycle}_load'] > vdd / 2 else 'fall'
                samples.append((cycle, edge, mid - CLK_MIDPOINT_PS, end - begin))

        for port, addr in zip('rw', (ra, wa)):
            if addr is not None:
                up, down = (crossing(port + edge) for edge in ('up', 'dn'))
                enable, disable = (crossing(port + edge) for edge in ('selup', 'seldn'))
                if not valid_wordline(up, down):
                    errors.append(f'{cycle} {port} wordline active {up:.2f} to {down:.2f} ps')
                if not (0 < enable <= up - 50 and down + 25 <= disable < 950):
                    errors.append(f'{cycle} {port} bitline enable {enable:.2f} to {disable:.2f} ps')
                rises.append(up)
                falls.append(down)
                disables.append(disable)
                release = min(release, disable - down)
                if port == 'r':
                    opened, closed = crossing('capup'), crossing('capdn')
                    if not (up < opened < 600 < closed and closed + 25 <= disable):
                        errors.append(f'{cycle} capture active {opened:.2f} to {closed:.2f} ps')
                    capture = min(capture, disable - closed)
    if errors:
        raise ValueError(f'{len(errors)} checks failed: ' + ', '.join(errors[:8]))

    def energy(cycle, rail):
        return -values[f'm{cycle}_{rail}'] * vdd * 1e15

    def millivolts(node, target=1):
        return [values[key] * 1000 for key, _, level in queries
                if level == target and key.endswith('_' + node)]

    lines = [f'{corner} passed {len(values)} measurements',
             f'Latest selected wordline at {max(rises):.1f} ps from 6 ps before the rising CLK midpoint',
             f'Latest output transition to the 20% or 80% threshold at {latest_data:.1f} ps',
             f'Minimum margins to bitline release from wordline {release:.1f} ps and capture {capture:.1f} ps',
             f'Earliest wordline {min(rises):.1f} ps, wordline falls {min(falls):.1f}..{max(falls):.1f} ps, '
             f'latest bitline release {max(disables):.1f} ps',
             f"Discharged RBL max {max(millivolts('rbl', 0)):.1f} mV, "
             f"high sense min {min(millivolts('sense')):.1f} mV, "
             f"capture min {min(millivolts('cap')):.1f} mV, precharged RBL min {min(millivolts('pre')):.1f} mV",
             'read write data     ' + ('64 bits fJ' if uniform else 'column fJ') + '  controls fJ']
    if receiver:
        lines.insert(3, f'Latest receiver threshold at {max(t for t, _ in arrivals):.1f} ps, '
                     f'maximum pin-to-receiver delay {max(d for _, d in arrivals):.1f} ps, '
                     f'maximum receiver slew {max(slews):.1f} ps')
    for i, (ra, wa, data) in enumerate(OPS):
        lines.append(f'{str(ra):>4} {str(wa):>5} {data:4d} {energy(i, "core"):13.3f} {energy(i, "ctrl"):12.3f}')
    if uniform:
        # Sum rails within each cycle. Their individual peaks need not coincide.
        totals = [energy(i, 'core') + energy(i, 'ctrl') for i in range(len(OPS))]
        if not all(math.isfinite(total) and total > 0 for total in totals):
            raise ValueError('Invalid combined rail energy')
        peak = max(totals[i] for i, (r, w, _) in enumerate(OPS) if r is not None and w is not None)
        lines.append(f'Uniform data, combined rails in fJ, concurrent peak {peak:.3f}, '
                     f'mean {sum(totals) / len(OPS):.3f}, second idle {totals[11]:.3f}')
    return '\n'.join(lines), samples


def simulate(args, lines):
    netlist = '\n'.join(lines) + '\n'
    run = subprocess.run([args.ngspice, '-n', '-b'], cwd=args.osdi, text=True, input=netlist,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=args.timeout)
    if run.returncode:
        message = next((line for line in run.stdout.splitlines()
                        if re.search('error|trouble|abort|failed', line, re.I)), run.stdout[-200:])
        raise RuntimeError(f'ngspice exited {run.returncode}: {message[:200]}')
    return run.stdout


def input_sweep(sample):
    """Find adjacent failing/passing samples on a 2 ps grid, one axis at a time."""
    reference = (168, 50)
    sample(*reference)
    bounds = {}
    for index, axis in enumerate(('setup', 'hold')):
        def passes(value):
            window = list(reference)
            window[index] = value
            try:
                sample(*window)
            except VoltageError:
                return False
            return True

        good = reference[index]
        for bad in (64, 32, 16, 0, -16, -32):
            if bad < good:
                if not passes(bad):
                    break
                good = bad
        else:
            raise ValueError(f'No failing {axis} sample through -32 ps')
        while good - bad > 2:
            mid = bad + 2 * ((good - bad) // 4)
            if passes(mid):
                good = mid
            else:
                bad = mid
        bounds[axis] = (bad, good)
    return bounds


def simulation_options(parser):
    parser.add_argument('--models', type=Path, required=True, help='directory of 7nm_*_160803.pm files')
    parser.add_argument('--osdi', type=Path, required=True, help='directory containing bsimcmg.osdi')
    parser.add_argument('--ngspice', default='ngspice', help='ngspice binary on PATH or absolute path')
    parser.add_argument('--timeout', type=int, default=3600, help='seconds per ngspice invocation (default 3600)')
    parser.add_argument('--corner', choices=CORNERS, required=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    simulation_options(parser)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--inventory', action='store_true', help='expand and count all 64 columns without simulation')
    mode.add_argument('--standby', action='store_true', help='compare the 8T and 6T cell hold currents in DC')
    mode.add_argument('--macro-standby', type=int, choices=(0, 1), metavar='BIT',
                      help='measure both supplies of the full idle macro holding all zeros or all ones')
    mode.add_argument('--idle-power', choices=('phases', 'column', 'dinb', 'read', 'write'), help='compare idle DC power')
    mode.add_argument('--clock-power', action='store_true', help='compare loaded inverted clock drivers')
    mode.add_argument('--address', action='store_true', help='exercise all row address pair transitions')
    inputs = parser.add_mutually_exclusive_group()
    inputs.add_argument('--input-window', nargs=2, type=int, metavar=('SETUP_PS', 'HOLD_PS'),
                        help='test inputs relative to 6 ps before the rising CLK midpoint')
    inputs.add_argument('--input-sweep', action='store_true',
                        help='bracket setup with 50 ps hold, then hold with 168 ps setup')
    inputs.add_argument('--wordline-cycles', metavar='N', type=int, choices=range(1, len(OPS) + 1),
                        help='only check both wordline edges on each active port in the first N cycles')
    parser.add_argument('--step-ps', default=2, type=float, help='maximum transient step in ps')
    parser.add_argument('--clock-slew-ps', type=int,
                        help='full CLK rise and fall time in ps (1..60, default 12), keeping midpoints fixed')
    mode.add_argument('--bank-gds', type=Path, help='measure the decoded GDS using the approximate layer RC model')
    mode.add_argument('--macro-gds', type=Path, help='also load the M3-M5 buses of the complete macro')
    parser.add_argument('--layer-rc', type=Path, help='ASAP7 setRC.tcl for the GDS test')
    parser.add_argument('--column', type=int, choices=range(BITS), help='physical bit position for the GDS test')
    parser.add_argument('--manager-spef', type=Path,
                        help='test the largest DOUT wire capacitance, optionally restricted to --column')
    parser.add_argument('--receiver-samples', type=Path,
                        help='write checked A-pin transitions for manager_budget.tcl to a new file')
    parser.add_argument('--receiver', type=int, nargs=2, metavar=('PORT', 'SLICE'),
                        help='track a specific --column on this receiver across different layouts')
    parser.add_argument('--guess-read-stack', action='store_true',
                        help='start the GDS DC solve with a zero guess on each read-stack midpoint')
    parser.add_argument('--guess-clkb', action='store_true',
                        help='start the GDS DC solve with CLKB high while CLK is low')
    parser.add_argument('--guess-first-write', action='store_true',
                        help='seed the GDS DC solve with the uniform test guesses for the first write')
    parser.add_argument('--bitline-ff', type=float, help='extra lumped capacitance per bitline (default 4 fF)')
    args = parser.parse_args()
    if args.timeout < 1:
        parser.error('Timeout must be positive')
    gds = args.bank_gds or args.macro_gds
    if args.guess_first_write and (args.guess_clkb or args.guess_read_stack):
        parser.error('--guess-first-write includes the read stacks and CLKB')
    guesses = args.guess_first_write or args.guess_read_stack or args.guess_clkb
    test_inputs = args.input_sweep or args.input_window is not None
    static = args.inventory or args.standby or args.idle_power or args.macro_standby is not None
    if args.wordline_cycles and (static or args.clock_power or args.address):
        parser.error('Wordline edge checks require a column transient')
    slew = args.clock_slew_ps
    if slew is None:
        slew = 12
    elif static or not 1 <= slew <= 60:
        parser.error('CLK slew requires a transient test and a ramp of 1..60 ps')
    if args.bitline_ff is not None and (args.clock_power or args.macro_standby is not None):
        parser.error('Clock driver and full macro DC tests do not use extra bitline loads')
    if test_inputs and (static or args.clock_power or
                        args.address or args.bank_gds or args.bitline_ff is not None or guesses):
        parser.error('Input timing can only be combined with the complete --macro-gds load model')
    output_load = None
    if args.receiver_samples and (not args.manager_spef or args.receiver_samples.exists()):
        parser.error('--receiver-samples requires --manager-spef and a new file')
    if args.receiver and (not args.manager_spef or args.column is None or
                          args.receiver[0] not in range(4) or args.receiver[1] not in range(8)):
        parser.error('--receiver needs port 0..3, slice 0..7, --manager-spef and --column')
    if args.manager_spef:
        if not args.macro_gds or test_inputs or args.wordline_cycles:
            parser.error('--manager-spef requires a complete --macro-gds column transient')
        from manager_loads import read_manager
        if args.receiver_samples:
            route = hashlib.sha256(args.manager_spef.read_bytes()).hexdigest()
        output_load = read_manager(args.manager_spef).select(args.column, args.receiver)
        args.column = output_load.bit
    if gds:
        if not args.layer_rc or args.column is None or args.bitline_ff is not None:
            parser.error('GDS tests need --layer-rc and --column and replace --bitline-ff')
    elif args.layer_rc or args.column is not None or guesses:
        parser.error('The physical column, layer coefficients and DC guesses require a GDS input')
    if not all(math.isfinite(x) and x > 0 for x in (args.bitline_ff, args.step_ps) if x is not None):
        parser.error('Bitline capacitance and step must be finite and positive')
    verified(args.osdi / 'bsimcmg.osdi', OSDI_SHA)
    source = models(args.models, args.corner)
    if args.clock_slew_ps is not None:
        print(f'CLK rise and fall {slew} ps, fixed 50% crossings', flush=True)
    if args.inventory:
        lines = inventory_deck(source)
    elif args.standby:
        lines = standby_deck(source, args.corner)
    elif args.macro_standby is not None:
        lines = macro_idle_deck(source, args.corner, args.macro_standby)
    elif args.idle_power:
        lines = idle_deck(source, args.corner, args.idle_power)
    elif args.clock_power:
        lines = clock_deck(source, args.corner, args.step_ps, slew_ps=slew)
    elif test_inputs:
        loads = []
        if args.macro_gds:
            from route_loads import read_routes
            _, buses = read_routes(gds, args.layer_rc, macro=True)
            loads = list(input_loads(buses, args.column))
            print(f'Column {args.column}: {len(loads)} M3-M5 input loads', flush=True)

        def sample(setup, hold):
            lines = address_deck(source, args.corner, window=(setup, hold), step_ps=args.step_ps,
                                 loads=loads, slew_ps=slew)
            log = simulate(args, lines)
            label = f'{args.corner} setup {setup} ps hold {hold} ps'
            try:
                values = read_measurements(log, CORNERS[args.corner][0], address_measures(inputs=True))
            except VoltageError as error:
                print(f'{label}: {error}', flush=True)
                raise
            print(f'{label}: passed {len(values)} input checks, {dinb_limits(values)}', flush=True)

        if args.input_sweep:
            for axis, (bad, good) in input_sweep(sample).items():
                print(f'{args.corner} {axis}: failed at {bad} ps, passed at {good} ps')
        else:
            sample(*args.input_window)
        return
    elif args.address:
        lines = address_deck(source, args.corner, step_ps=args.step_ps, slew_ps=slew)
    elif gds:
        from route_loads import column_with_rc, describe, read_routes
        routes, buses = read_routes(gds, args.layer_rc, macro=bool(args.macro_gds))
        print(*describe(routes), sep='\n', flush=True)
        if buses:
            print('Additional M3-M5 load in fF, ' + ', '.join(
                f'{name} {buses[name]:.3f}' for name in ('clk', 'clkb', 'fire', 'cap', 'capb')), flush=True)
        circuit = column_with_rc(routes, args.column, buses if args.macro_gds else None)
        if output_load:
            print(output_load.describe(args.corner), flush=True)
        lines = deck(source, args.corner, None, args.step_ps, routed=circuit,
                     guess_read_stack=args.guess_read_stack, guess_clkb=args.guess_clkb, slew_ps=slew,
                     guess_first_write=args.guess_first_write, wordline_cycles=args.wordline_cycles,
                     output_load=output_load)
    else:
        lines = deck(source, args.corner, args.bitline_ff or 4.0, args.step_ps, slew_ps=slew,
                     wordline_cycles=args.wordline_cycles)
    log = simulate(args, lines)
    if args.inventory:
        print(inventory(log))
    elif args.standby:
        print(standby(log, args.corner))
    elif args.macro_standby is not None:
        print(macro_idle_power(log, args.corner, args.macro_standby))
    elif args.idle_power:
        print(idle_power(log, args.corner, args.idle_power))
    elif args.clock_power:
        print(clock_power(log, args.corner, slew_ps=slew))
    elif args.address:
        values = read_measurements(log, CORNERS[args.corner][0], address_measures())
        print(f'{args.corner} passed {len(values)} voltage checks on {len(TRANSITIONS)} address transitions')
    elif args.wordline_cycles:
        print(check_wordlines(log, args.corner, args.wordline_cycles))
    else:
        report, samples = analyze(log, args.corner, receiver=output_load is not None)
        if args.receiver_samples:
            verified(args.manager_spef, route)
            with args.receiver_samples.open('x') as stream:
                print(args.corner, f'{output_load.port}/{output_load.slice}/{output_load.bit}', route, file=stream)
                for cycle, edge, midpoint, transition in samples:
                    print(cycle, edge, f'{midpoint:.6f}', f'{transition:.6f}', file=stream)
        print(report)


if __name__ == '__main__':
    main()
