"""Dependency-free structural and transient checker tests. No PDK required."""
from collections import Counter
from pathlib import Path
import tempfile
import unittest

import pin_capture
import pin_loads
from early_manager import specialize
from manager_loads import read_manager
from probe import (address_deck, address_measures, analyze, check, check_wordlines, clock_deck, clock_measures,
                   clock_power, clock_pulse, deck, dinb_limits, idle_deck, idle_levels, idle_power, input_loads,
                   input_sweep, inventory, macro_idle_deck, macro_idle_power, macro_levels,
                   measures, OPS, read_measurements, standby,
                   standby_deck, TRANSITIONS, VoltageError)
from uniform import compare_pair, transient
from vrf_array import array, array_view, phases, ports


class ReadGrant(unittest.TestCase):
    manager = """
  wire _scoreboard_io_reserve_ready;
  wire scoreboard_io_reserve_valid = requestValid & (~readValid | moveRead)
    & ~(io_writeback_valid & io_writeback_bits_warpId == requestBits_warpId);
  wire launchRead = _scoreboard_io_reserve_ready & scoreboard_io_reserve_valid;
  VectorRegisterFile registerFile (
    .io_readEnable (launchRead));
  VectorRegisterScoreboard scoreboard (
    .io_reserve_ready (_scoreboard_io_reserve_ready),
    .io_reserve_valid (scoreboard_io_reserve_valid),
    .io_reserve_bits_warpId (requestBits_warpId),
    .io_release_valid (io_writeback_valid),
    .io_release_bits_warpId (io_writeback_bits_warpId));
"""
    board = '  input [2:0] io_reserve_bits_warpId,\n' + ''.join(
        f'  reg [31:0] busy_{warp};\n' for warp in range(8)
    ) + """  wire [31:0] cancelOH = 32'h1 << io_cancel_bits_vd;
  wire io_reserve_ready_0 = !hazard;
  wire reserveEnabled = io_reserve_ready_0 & io_reserve_valid & io_reserve_bits_writeVd;
  assign io_reserve_ready = io_reserve_ready_0;
"""

    def test_only_the_qualified_grant_drives_reads(self):
        manager, board = specialize(self.manager, self.board)
        self.assertEqual(manager, self.manager.replace('(launchRead)', '(_scoreboard_io_reserve_ready)'))
        self.assertNotIn('!hazard', board)
        self.assertIn('assign io_reserve_ready = io_reserve_ready_0 & io_reserve_valid;', board)
        self.assertEqual(board.count('wire reserveEnabled ='), 1)
        self.assertIn('vrfPending & ~cancelOH', board)

    def test_reject_wrong_manager_or_scoreboard(self):
        for manager in (self.manager.replace('==', '!='),
                        self.manager.replace('io_release_valid (io_writeback_valid)', 'io_release_valid (other)'),
                        self.manager + 'assign observed = _scoreboard_io_reserve_ready;'):
            with self.assertRaises(ValueError):
                specialize(manager, self.board)
        for board in (self.board.replace('[2:0]', '[3:0]'), self.board.replace('busy_7', 'busy_8'),
                      self.board.replace(' & io_reserve_valid', ''), self.board.replace('cancelOH', 'other')):
            with self.assertRaises(ValueError):
                specialize(self.manager, board)


class PinLoads(unittest.TestCase):
    def test_input_stage_and_capture(self):
        self.assertEqual(len(pin_loads.INPUTS), 83)
        self.assertEqual(len(set(pin_loads.INPUTS)), 83)
        pins = set(pin_loads.INPUTS)
        attached = [line for line in array() if line.startswith('X') and set(line.split()) & pins]
        self.assertEqual(Counter(line for line in pin_loads.fixture() if set(line.split()) & pins),
                         Counter(attached))
        self.assertEqual(sum(' posedge' in line for line in attached), 98)
        for pair in (0, 3):
            q = dict(pin_loads.captures(pair))
            self.assertEqual(len(q), 98)
            self.assertEqual((q['req'], q['weq']), (pair & 1, pair & 1))
            self.assertEqual(sum(q[f'd{i}'] for i in range(64)), 64 if pair else 0)
            self.assertEqual([n for n, v in q.items() if n.startswith('rp') and not v],
                             [f'rp{i}_{pair}q' for i in range(4)])
            self.assertEqual(q[f'wp3_{pair ^ 2}q'], 0)
        buses = dict.fromkeys([*pins, 'req', 'weq', 'clkb', 't1'], 1.25)
        s = list(pin_loads.deck('model', 'SS', buses, 1))
        self.assertIn('Cbus_clk clk vss 1.25f', s)
        self.assertIn('Cbus_din63 din63 vss 1.25f', s)
        self.assertNotIn('Cclkb clkb vss 54f', s)
        self.assertEqual(len([line for line in s if line.startswith('.measure tran ')]), 880)
        for ramp in (12, 48):
            signals = list(pin_loads.deck('model', 'SS', buses, 1, ramp=ramp))
            for name, pin in pin_loads.sources():
                line, = [line for line in signals if line.startswith(f'V{name} ')]
                for t, value in pin_loads.edges(pin):
                    self.assertIn(f'{t-ramp//2}p {(1-value)*.63} {t+ramp//2}p {value*.63}', line)
        with self.assertRaisesRegex(ValueError, 'ramp'):
            list(pin_loads.deck('model', 'SS', buses, 1, ramp=60))
        buses.pop('din0')
        with self.assertRaisesRegex(ValueError, 'din0'):
            list(pin_loads.metal(buses))
        buses['din0'] = float('nan')
        with self.assertRaisesRegex(ValueError, 'din0'):
            list(pin_loads.metal(buses))

    def test_sweep_directions_and_neighbors(self):
        for a, b in [('re', 'we'), ('wa6', 'wa7'), ('ra2', 'ra3')]:
            schedule = {n: dict(pin_loads.edges(n)) for n in (a, b, 'clk')}
            current = {a: pin_loads.level(a, 0), b: pin_loads.level(b, 0), 'clk': 0}
            seen = {a: set(), b: set()}
            for t in range(100, 2100, 100):
                n, = [n for n in schedule if t in schedule[n]]
                self.assertNotEqual(current[n], schedule[n][t])
                current[n] = schedule[n][t]
                if n != 'clk':
                    seen[n].add((current[n], current[a if n == b else b], current['clk']))
            for values in seen.values():
                self.assertEqual(len(values), 8)

    def test_current_sign_reference_and_corner(self):
        # A 2 fF load and one edge at 3 fF on DIN[63]. The three reference
        # capacitors are 1 fF. Capture checks use the SS supply.
        vdd = .63
        values = {key: value * vdd for key, _, value in pin_loads.queries() if value is not None}
        for name, pin in pin_loads.sources():
            for t, rising in pin_loads.edges(pin):
                ff = 1 if name != pin else 3 if (pin, t) == ('din63', 200) else 2
                values[f'm_{name}_{t}'] = ff * 1e-15 * vdd * (1 - 2 * rising)

        def read():
            return pin_loads.loads('\n'.join(f'{n} = {v}' for n, v in values.items()), 'SS')

        caps = read()
        self.assertEqual(set(caps), set(pin_loads.INPUTS))
        self.assertAlmostEqual(caps['din63'], 3)
        self.assertAlmostEqual(caps['din0'], 2)
        view = '\n'.join(pin_loads.liberty(caps, 'SS'))
        self.assertIn('library (vrf_loads_SS)', view)
        self.assertIn('capacitive_load_unit (1,ff)', view)
        self.assertIn('bus (DIN)', view)
        self.assertIn('pin (DIN[63]) {\n        direction : input;\n        capacitance : 3;', view)
        self.assertEqual(view.count('capacitance : '), 83)
        self.assertEqual(view.count('pin (DOUT['), 64)
        self.assertNotIn('timing (', view)
        del caps['wa0']
        with self.assertRaises(ValueError):
            list(pin_loads.liberty(caps, 'SS'))
        for key, factor, reason in [('m_ref_clk_1000', 1.02, 'integration'),
                                    ('m_we_200', -1, 'integrated charge'),
                                    ('m_d63_850', 0, 'voltage checks')]:
            previous = values[key]
            values[key] *= factor
            with self.assertRaisesRegex(ValueError, reason):
                read()
            values[key] = previous
        del values['m_ra0_100']
        with self.assertRaisesRegex(ValueError, 'Missing'):
            read()


class PinCapture(unittest.TestCase):
    def test_clock_and_input_midpoints(self):
        slews = (280, 203, 277, 133, 343)
        signals = list(pin_capture.stimuli(.63, slews, 62, 34))
        self.assertEqual(len(signals), 83)
        self.assertEqual(signals[0], 'Vclk clk 0 PULSE(0 0.63 476p 48p 48p 452p 1n)')
        for pin, slew in zip(('din63', 'ra1', 'wa7', 're', 'we'), slews):
            line, = [s for s in signals if s.startswith(f'V{pin} ')]
            waveform = line.split('PWL(')[1].removesuffix(')').split()
            times = [float(t.removesuffix('p')) for t in waveform[::2]]
            self.assertTrue(all(a < b for a, b in zip(times, times[1:])))
            self.assertLess(times[-1], 14000)
            for i in range(1, len(times), 2):
                # ngspice's ramp runs from rail to rail. The measured slew
                # covers the central 80%, and the midpoint sets setup or hold.
                self.assertAlmostEqual((times[i+1] - times[i]) * .8, slew)
                midpoint = (times[i+1] + times[i]) / 2
                self.assertEqual(midpoint % 1000, 438 if midpoint < 7000 else 534)
        we = next(s for s in signals if s.startswith('Vwe '))
        self.assertIn('223.62500000p 0.0 652.37500000p 0.63', we)
        self.assertIn('7319.62500000p 0.0 7748.37500000p 0.63', we)

    def test_read_enable_offsets_only_move_incoming_transitions(self):
        def signals(offsets):
            return dict(line.split(' ', 1) for line in pin_capture.stimuli(.63, [16]*5, 62, 34, offsets))

        nominal = signals(None)
        self.assertEqual(nominal, signals((-62, -62)))
        shifted = signals((145, -32))
        self.assertEqual([name for name in shifted if shifted[name] != nominal[name]], ['Vre'])
        waveform = shifted['Vre'].split('PWL(')[1].removesuffix(')').split()
        times = [float(t.removesuffix('p')) for t in waveform[2::2]]
        self.assertEqual([b-a for a, b in zip(times[::2], times[1::2])], [20]*8)
        self.assertEqual([(a+b)/2 for a, b in zip(times[::2], times[1::2])],
                         [2645, 4468, 5645, 6468, 9534, 11534, 12534, 13534])
        for invalid in [(), (10,), (1, 2, 3), (490, 0), (0, -490), (float('nan'), 0), (0, float('inf'))]:
            with self.assertRaisesRegex(ValueError, 'RE ramps'):
                signals(invalid)

    def test_reject_incomplete_and_overlapping_waves(self):
        for slews, setup, hold in [([12] * 4, 62, 34), ([0] * 5, 62, 34), ([float('nan')] * 5, 62, 34),
                                   ([12] * 5, 0, 34), ([12] * 5, 62, -1), ([800] * 5, 62, 34)]:
            with self.assertRaises(ValueError):
                list(pin_capture.stimuli(.63, slews, setup, hold))

    def test_captures_incoming_then_outgoing_values(self):
        events = list(pin_capture.events(62, 34))
        self.assertEqual([e[3] for e in events], [2, 0, 3, 1, 2, 1, 0, 0, 2, 0, 3, 1, 2, 1])
        checks = list(pin_capture.measures(62, 34))
        self.assertEqual(len(checks), 14 * (98 + 64 + 2))
        self.assertEqual(len({name for name, _, _ in checks}), len(checks))
        by_name = {name: (query, target) for name, query, target in checks}
        self.assertEqual(by_name['m0_weq'], ('min v(xpins.weq) from=644p to=1344p', 1))
        self.assertEqual(by_name['m7_weq'], ('max v(xpins.weq) from=7644p to=8344p', 0))
        self.assertEqual(by_name['m0_gate'], ('max v(xpins.t1) from=539p to=984p', 0))
        self.assertEqual(by_name['m7_gate'][1], 1)
        self.assertEqual(by_name['m0_d63b'][1], 0)
        self.assertEqual(by_name['m7_d63b'][1], 1)
        log = '\n'.join(f'{name} = {target*.63}' for name, _, target in checks)
        read_measurements(log, .63, checks)
        for key in ('m0_weq', 'm7_gate', 'm10_wp3_1q', 'm8_d63b'):
            old = by_name[key][1]
            bad = log.replace(f'{key} = {old*.63}', f'{key} = {(1-old)*.63}')
            with self.assertRaisesRegex(VoltageError, key):
                read_measurements(bad, .63, checks)


class ManagerLoads(unittest.TestCase):
    @staticmethod
    def spef():
        yield '*DESIGN "VectorRegisterManager"'
        yield '*DESIGN_FLOW "NAME_SCOPE LOCAL" "PIN_CAP NONE"'
        yield '*C_UNIT 1 PF\n*R_UNIT 1 OHM\n*DELIMITER :\n*NAME_MAP'
        for i in range(32):
            suffix = f'_{i // 8}' if i >= 8 else ''
            yield rf'*{i+1} registerFile/port{suffix}/slice\[{i % 8}\]\.mem'
        yield '*33 neighbor\n*34 enable'
        for i in range(2048):
            yield f'*{3000+i} output{i}\n*{6000+i} gate{i}\n*{9000+i} gated{i}'
        yield '*PORTS\n*D_NET *34 0.02\n*CONN'
        for i in range(2048):
            yield f'*I *{6000+i}:B I *D AND2x2_ASAP7_75t_SL'
        yield '*END'
        for i in range(2048):
            key = f'*{3000+i}'
            source, sink = f'*{i//64+1}:DOUT[{i%64}]', f'*{6000+i}:A'
            ff = 2 if i == 2047 else 1
            yield f'*D_NET {key} {(ff+.75)/1000}\n*CONN'
            yield f'*I {sink} I *D AND2x2_ASAP7_75t_SL\n*I {source} O *D gpu_vrf256x64'
            yield f'*CAP\n1 {source} 0.0005\n2 {key}:12 {ff/1000}\n3 *33:D {sink} 0.00025'
            yield f'*RES\n1 {source} {key}:12 5.5\n2 {key}:12 {sink} 3\n*END'
            yield f'*D_NET *{9000+i} 0.001\n*CONN\n*I *{6000+i}:Y O *D AND2x2_ASAP7_75t_SL\n*END'

    def test_routed_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / 'manager.spef'
            file.write_text('\n'.join(self.spef()))
            manager = read_manager(file)
        self.assertEqual(len(manager.outputs), 2048)
        self.assertEqual((manager.enable_ff, manager.gated_ff), (20, 2048))
        self.assertAlmostEqual(manager.total_ff, 20 + 2048 + 1.75*2048 + 1)
        load = manager.select()
        self.assertEqual((load.port, load.slice, load.bit, load.wire_ff), (3, 7, 63, 2.75))
        self.assertEqual(manager.select(0).wire_ff, 1.75)
        self.assertEqual(manager.select(63, [3, 6]).wire_ff, 1.75)
        self.assertEqual(manager.select(63, [3, 7]), load)
        for column, receiver in [(None, (2, 6)), (0, (1, 8)), (7, (4, 3))]:
            with self.assertRaises(ValueError):
                manager.select(column, receiver)
        self.assertEqual(load.caps, {'dout0': .5, 'wire2': 2, 'receiver': .25})
        circuit = list(deck('', 'SS', 4, output_load=load))
        self.assertIn('Rwire0 dout0 wire2 5.5', circuit)
        self.assertIn('Rwire1 wire2 receiver 3', circuit)
        self.assertIn('Creceiver receiver 0 0.482411f', circuit)
        self.assertFalse(any(line.startswith('Cout ') for line in circuit))
        self.assertIn('.measure tran m1_load find v(receiver) at=2100p', circuit)
        self.assertEqual(sum('_arrival when v(receiver)' in line for line in circuit), 8)
        self.assertEqual(sum('_mid when v(receiver)' in line for line in circuit), 8)
        self.assertIn('.measure tran m1_mid when v(receiver)=0.315 rise=1 td=1200p', circuit)
        self.assertIn('.measure tran m2_mid when v(receiver)=0.315 fall=1 td=2200p', circuit)
        self.assertEqual(sum('_begin when v(receiver)' in line and 'rise=1' in line for line in circuit), 4)
        self.assertEqual(sum('_end when v(receiver)' in line and 'fall=1' in line for line in circuit), 4)

    def test_reject_incomplete_or_ambiguous_extraction(self):
        data = '\n'.join(self.spef())
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / 'manager.spef'
            for old, new in [('1 PF', '1 FF'), ('PIN_CAP NONE', 'PIN_CAP INCLUDED'),
                             ('*6000:A I', '*6000:B I'), ('*6001:A I', '*6000:A I'),
                             ('*3001 output1', '*3001 output0'), ('*6001 gate1', '*6001 gate0'),
                             ('*6000:Y O', '*6000:Z O'),
                             ('DOUT[1] O', 'DOUT[0] O'), ('0.0005', '-0.0005'),
                             ('0.0005', 'nan'), ('0.0005', '0.0006'),
                             ('*3000:12 *6000:A 3', '*3000:12 *3000:14 3'),
                             ('5.5', '0'), ('*33:D', '*3000:12'), ('*END', '')]:
                with self.subTest(old=old, new=new), self.assertRaises(ValueError):
                    self.assertIn(old, data)
                    file.write_text(data.replace(old, new, 1))
                    read_manager(file)
            with self.assertRaisesRegex(ValueError, '32 slices'):
                file.write_text(data.rsplit('*D_NET', 2)[0])
                read_manager(file)


class Netlist(unittest.TestCase):
    def test_array(self):
        signatures = {}
        inst = {}
        body = '\n'.join(array())
        for line in body.splitlines():
            words = [v.lower() for v in line.split() if '=' not in v and v != 'params:']
            if not words or words[0].startswith('*'):
                continue
            if words[0] == '.subckt':
                name = words[1]
                self.assertNotIn(name, signatures)
                signatures[name] = words[2:]
                self.assertEqual(len(set(words[2:])), len(words[2:]))
                inst = {}
            elif words[0] == '.ends':
                self.assertEqual(words[1], name)
                uses = Counter(pin for pins in inst.values() for pin in pins[:-1])
                self.assertFalse(set(signatures[name]) - set(uses))
                # Q and QB are unique observations of internal cross-coupled nodes.
                observations = {k for pins in inst.values() if pins[-1] == 'vrf8t' for k in pins[:2]}
                self.assertEqual({k for k, v in uses.items() if v < 2 and k not in signatures[name]},
                                 observations)
            else:
                self.assertNotIn(words[0], inst)
                inst[words[0]] = words[1:]
                if words[0].startswith('x'):
                    self.assertEqual(len(words) - 2, len(signatures[words[-1]]))
                else:
                    self.assertTrue(words[0].startswith('n'))
                    self.assertEqual(len(words), 6)
        self.assertEqual(name, 'vrf256x64')
        self.assertEqual(signatures[name], ports(64))
        self.assertEqual(signatures[name][:3], ['clk', 're', 'we'])
        self.assertTrue({'window', 'fire', 'sample'}.isdisjoint(signatures[name]))
        self.assertEqual(inst['xt1'], ['re', 'we', 'clk', 'clkb', 't1', 'vctrl', 'vss', 'phase_start'])
        for stage in range(2, 54):
            self.assertEqual(inst[f'xt{stage}'][:2], [f't{stage - 1}', f't{stage}'])
        self.assertEqual(sum(v[-1] == 'vrf8t' for v in inst.values()), 16384)
        self.assertEqual(sum(v[-1] == 'word' for v in inst.values()), 512)
        self.assertEqual(sum(v[-1] == 'column' for v in inst.values()), 256)
        for addr in range(256):
            bank, row = divmod(addr, 64)
            for port in 'rw':
                # Derive the required decoder terms directly from each address.
                for pair in range(4):
                    index = addr // 4**pair % 4
                    base = f'{port}p{pair}_{index}'
                    signals = [f'{port}a{bit}' + ('' if addr & (1 << bit) else 'b')
                               for bit in (pair * 2, pair * 2 + 1)]
                    self.assertEqual(inst[f'x{base}decode'][:3], [*signals, base + 'd'])
                    self.assertEqual(inst[f'x{base}ff'][:4], [base + 'd', 'clk', 'clkb', base + 'q'])
                group = f'{port}{bank}_'
                self.assertEqual(inst['x' + group + 'sel'][:2], [port + 'win', f'{port}p3_{bank}'])
                wl = group + 'wl' + str(row)
                terms = [f'{port}p{p}_{addr // 4**p % 4}' for p in range(3)]
                self.assertEqual(inst['x' + wl][:5], [*terms, group + 'pulse', wl])
            for bit in range(64):
                tag = f'{bank}_{bit}'
                self.assertEqual(inst[f'xbit{tag}_{row}'],
                                 [f'q{tag}_{row}', f'qb{tag}_{row}', f'wbl{tag}', f'wblb{tag}',
                                  f'rbl{tag}', f'w{bank}_wl{row}', f'r{bank}_wl{row}',
                                  'vcore', 'vss', 'vrf8t'])
        for bit in range(64):
            self.assertEqual(inst[f'xout{bit}'][:7],
                             [*(f'sense{bank}_{bit}' for bank in range(4)), 'cap', 'capb', f'dout{bit}'])

    def test_column_preserves_full_depth_and_decoders(self):
        source = list(deck('* test', 'SS', 4))
        self.assertEqual([line.split()[0] for line in source if 'PULSE(' in line], ['Vclk'])
        self.assertEqual(sum(line.startswith('Xbit') for line in source), 256)
        for bank in range(4):
            self.assertIn(f'Xr{bank}_pulse r{bank}_sel fire r{bank}_pulse vctrl vss read_pulse', source)
            self.assertIn(f'Xw{bank}_pulse w{bank}_sel fire w{bank}_pulse vctrl vss write_pulse', source)
        self.assertEqual(sum(' vctrl vss word drive=' in line for line in source), 512)
        self.assertEqual(sum(line.startswith('.ic v(xdut.q') for line in source), 256)
        self.assertEqual(sum(line.startswith('.measure') for line in source), len(list(measures(.63))))
        self.assertNotIn('xdut.xdut', '\n'.join(source))
        self.assertTrue(all(r is None or w is None or r // 32 != w // 32 for r, w, _ in OPS))

    def test_initial_write_guesses_do_not_change_forced_values_or_measurements(self):
        for corner, vdd in [('SS', '0.63'), ('FF', '0.77')]:
            plain = list(deck('* test', corner, 4, wordline_cycles=2))
            seeded = list(deck('* test', corner, 4, wordline_cycles=2, guess_first_write=True))
            self.assertEqual([row for row in seeded if not row.startswith('.nodeset ')], plain)
            guesses = [row for row in seeded if row.startswith('.nodeset ')]
            folded = transient('* test', corner, wordline_cycles=2)
            self.assertEqual(guesses, [row for row in folded if row.startswith('.nodeset ')])
            self.assertIn(f'.nodeset v(xdut.clkb)={vdd}', guesses)
            self.assertIn(f'.nodeset v(xdut.xr1_wl49.y)={vdd}', guesses)
            self.assertIn('.nodeset v(xdut.xr1_wl49.s2)=0', guesses)
            self.assertEqual(sum('.mid)=0' in row and '.xbit' in row for row in guesses), 256)
        for opts in [dict(guess_clkb=True), dict(guess_read_stack=True)]:
            with self.assertRaisesRegex(ValueError, 'first-write'):
                list(deck('* test', 'TT', 4, guess_first_write=True, **opts))

    def test_read_column_devices(self):
        block = next(array()).split('.subckt column ')[1].split('.ends column')[0]
        self.assertEqual([line for line in block.splitlines() if line.startswith('N')], [
            'Npre rbl evaluate vp vp pmos_rvt l=21n nfin=8',
            'Nsp sense rbl vp vp pmos_rvt l=21n nfin=12',
            'Nsn sense rbl vn vn nmos_rvt l=21n nfin=2',
        ])

    def test_pulse_output_devices(self):
        library = next(array())
        for port, threshold, pull_up, pull_down in [('read', 'rvt', 25, 20), ('write', 'lvt', 24, 24)]:
            block = library.split(f'.subckt {port}_pulse ')[1].split(f'.ends {port}_pulse')[0]
            self.assertEqual(block.splitlines()[1:], [
                'Xand a b yb vp vn nand2 f=10',
                f'Np y yb vp vp pmos_{threshold} l=21n nfin={pull_up}',
                f'Nn y yb vn vn nmos_{threshold} l=21n nfin={pull_down}',
            ])

    def test_delay_line_and_reference(self):
        generated = list(phases())
        old = list(phases(reference=True))
        self.assertEqual(len(generated), len(old))
        for i in range(2, 54):
            strength = {13: 5, 28: 4, 29: 4, 34: 4, 46: 4, 53: 4}.get(i, 3)
            gate = f'Xt{i} t{i-1} t{i} vctrl vss'
            self.assertEqual(generated[i-1], f'{gate} delay_inv f={strength}')
            self.assertEqual(old[i-1], f'{gate} inv f=3')
        self.assertEqual(generated[-3], old[-3])
        self.assertEqual(generated[-2].split()[1:3], ['t28', 't46'])
        self.assertEqual(generated[-1].split()[1:3], ['t1', 't34'])
        self.assertEqual(old[-2].split()[1:3], ['t32', 't46'])
        self.assertEqual(old[-1].split()[1:3], ['t5', 't36'])
        netlist = list(deck('* test', 'TT', 4))
        self.assertIn('Xcap sample req cap vctrl vss and2 f=32 front=8', netlist)
        self.assertIn('Xcapb cap capb vctrl vss inv f=18', netlist)
        self.assertEqual(netlist[netlist.index(generated[0]):][:len(generated)], generated)


class UniformColumns(unittest.TestCase):
    def test_only_private_instances_and_their_devices_are_replicated(self):
        view = list(array_view(1, copies=64))
        plain = list(array(slice_view=True))
        for original, line in zip(plain[0].splitlines(), view[0].splitlines(), strict=True):
            if line.startswith('N'):
                self.assertEqual(line, original + ' m={copies}')
            elif line.startswith('X'):
                self.assertEqual(line, original + ' copies={copies}')
            elif line.startswith('.subckt '):
                self.assertEqual(line.count('params:'), 1)
                self.assertTrue(line.endswith(' copies=1'))
            else:
                self.assertEqual(line, original)
        private = {'Xdata0', 'Xdinb0', 'Xout0'}
        for bank in range(4):
            private.add(f'Xcol{bank}_0')
            private.update(f'Xbit{bank}_0_{row}' for row in range(64))
        for original, line in zip(plain[1:], view[1:], strict=True):
            name = line.split()[0]
            if name in private:
                self.assertEqual(line, original + ' copies=64')
                private.remove(name)
            else:
                self.assertEqual(line, original)
        self.assertFalse(private)
        for width, copies in [(2, 64), (0, 1), (1, 0)]:
            with self.assertRaises(ValueError):
                list(array_view(width, copies=copies))

    def test_shared_loads_and_first_write(self):
        for pair, expanded, width, copies in [(False, False, 1, 64), (True, False, 1, 2), (True, True, 2, 1)]:
            lines = list(transient('* test', 'TT', pair=pair, expanded=expanded))
            pins, = [line.split()[1:-1] for line in lines if line.startswith('Xdut ')]
            self.assertEqual(pins.count('din0'), width)
            self.assertEqual(sum(line.startswith('Xbit') for line in lines), width * 256)
            self.assertEqual([line for line in lines if line.startswith('C')],
                             [f'Cout{bit} dout{bit} 0 {2 * copies}f' for bit in range(width)])
            self.assertNotIn('cshunt', ' '.join(lines))
            tags = [term.split('=')[0] for line in lines if line.startswith(('.ic ', '.nodeset '))
                    for term in line.split()[1:]]
            self.assertEqual(len(tags), len(set(tags)))
            self.assertIn('.nodeset v(xdut.xwen.m)=0.7', lines)
            self.assertIn('.nodeset v(xdut.xren.m)=0', lines)
            self.assertIn('.nodeset v(xdut.xt1.active)=0.7', lines)
            self.assertIn('.tran 2p 3180p' if pair else '.tran 2p 14180p', lines)
            self.assertEqual(sum(line.startswith('.measure ') for line in lines), 589 if pair else 863)

    def test_uniform_metal_changes_only_capacitors_inside_the_macro(self):
        loads = {'xfire.yb': 0.143, 'r0_wl0': 4.5, 'd0': 96}
        lines = list(transient('* test', 'TT', metal=loads))
        end = lines.index('.ends vrf256x64')
        self.assertEqual(lines[end - 3:end], [
            'Cmetal0 d0 vss 96f', 'Cmetal1 r0_wl0 vss 4.5f', 'Cmetal2 xfire.yb vss 0.143f'])
        self.assertEqual(lines[:end - 3] + lines[end:], list(transient('* test', 'TT')))
        with self.assertRaisesRegex(ValueError, '64 columns'):
            list(transient('* test', 'TT', pair=True, metal=loads))

    def test_short_uniform_check_keeps_the_original_loads_and_accesses(self):
        opts = dict(metal={'clk': 58, 'd0': 307}, step_ps=.5, slew_ps=6)
        lines = list(transient('* test', 'FF', wordline_cycles=2, **opts))
        full = list(transient('* test', 'FF', **opts))
        self.assertIn('Vclk clk 0 PULSE(0 0.77 203p 6p 6p 494p 1n)', lines)
        self.assertEqual(lines[:lines.index('.tran 0.5p 2100p')], full[:full.index('.tran 0.5p 14180p')])
        keys = {line.split()[2] for line in lines if line.startswith('.measure ')}
        self.assertEqual(keys, {f'm{i}{edge}' for i in ('0_w', '1_w', '1_r') for edge in ('up', 'dn')})
        for invalid in [dict(step_ps=0), dict(step_ps=float('inf')), dict(slew_ps=61), dict(wordline_cycles=15)]:
            with self.assertRaises(ValueError):
                list(transient('* test', 'FF', **invalid))

    def test_two_column_comparison_keeps_timing_violations_visible(self):
        values = {name: 0.7 * state if state is not None else 1e-9
                  for name, _, state in measures(.7, operations=OPS[:3])}
        values.update(m0_wup=0.387e-9, m0_wdn=0.87e-9, m0_core=-2e-15)

        def report(samples):
            return '\n'.join(f'{name} = {value}' for name, value in samples.items())

        log = report(values)
        self.assertIn('m0_w outside the macro window at 187.00 to 670.00 ps', compare_pair(log, log, 'TT'))
        for key in ('m0_core', 'm1_valid', 'm2_rbl'):
            with self.assertRaisesRegex(ValueError, 'Different ' + key):
                compare_pair(log, report(values | {key: values[key] + 1e-16}), 'TT')
        for wrong in ('', log + '\nWarning: bad model', log + '\nm0_core = 1', log + '\nm3_out = 0'):
            with self.assertRaises(ValueError):
                compare_pair(wrong, log, 'TT')

    def test_uniform_standby_cannot_substitute_for_explicit_measurements(self):
        lines = list(macro_idle_deck('* test', 'TT', 1, uniform=True))
        self.assertEqual(sum(line.startswith('Binit') for line in lines), 512)
        self.assertTrue(all(line.endswith('*0.064') for line in lines if line.startswith('Binit')))
        values = {name: state * .7 for name, state in macro_levels(1, width=1)}
        values.update({'v(seed)': 0, 'i(vcore)': -1e-6, 'i(vctrl)': -2e-6})
        log = '\n'.join(f'{name} = {value}' for name, value in values.items())
        self.assertIn('uniform columns', macro_idle_power(log, 'TT', 1, uniform=True))
        with self.assertRaisesRegex(ValueError, 'missing idle level'):
            macro_idle_power(log, 'TT', 1)


class InputTiming(unittest.TestCase):
    def test_wordline_prefix(self):
        def source(cycles):
            return list(deck('* test', 'FF', 4, .25, wordline_cycles=cycles))

        full, short = source(None), source(2)
        names = [name + edge for name in ('m0_w', 'm1_r', 'm1_w') for edge in ('up', 'dn')]
        self.assertEqual(short, [line.replace('.tran 0.25p 14180p', '.tran 0.25p 2100p')
                                 for line in full if not line.startswith('.measure ') or line.split()[2] in names])
        self.assertIn('.measure tran m1_rdn when v(xdut.r0_wl0)=0.385 fall=1 td=1200p', short)
        for bad in (0, -1, len(OPS) + 1):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                source(bad)
        lines = source(6)
        self.assertIn('.tran 0.25p 6100p', lines)
        self.assertEqual(sum(s.startswith('.measure ') for s in lines), 22)

    def test_wordline_measurements(self):
        log = ('m0_wup = 0.410e-9\nm0_wdn = 0.870e-9\n'
               'm1_rup = 1.395e-9\nm1_rdn = 1.8542e-9\n'
               'm1_wup = 1.420e-9\nm1_wdn = 1.884e-9\n')
        self.assertIn('m1_r 195.00..654.20 ps', check_wordlines(log, 'FF', 2))
        early = log.replace('0.870', '0.84952').replace('1.395', '1.38892')
        with self.assertRaisesRegex(ValueError, r'FF failed 2 of 3 wordline windows') as bad_window:
            check_wordlines(early, 'FF', 2)
        self.assertIn('m0_w wordline active 210.00 to 649.52 ps', str(bad_window.exception))
        self.assertIn('m1_r wordline active 188.92 to 654.20 ps', str(bad_window.exception))
        self.assertNotIn('m1_w', str(bad_window.exception))
        with self.assertRaisesRegex(ValueError, r'passed m1_w 220\.00\.\.684\.00 ps'):
            check_wordlines(early, 'FF', 2, include_passing=True)
        for bad in ['', log.replace('1.395', '1.38892'), log.replace('1.8542', '1.84839'),
                    log.replace('1.884', '2.016'), log.replace('0.410', '0.731'),
                    log.replace('0.870e-9', 'NaN'), log.rsplit('m1_wdn', 1)[0],
                    log + log, log + 'Warning: bad model', log + 'm1_out = 0']:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                check_wordlines(bad, 'FF', 2)
        with self.assertRaisesRegex(ValueError, 'Missing'):
            check(log, 'FF')

    def test_slew_keeps_both_clock_midpoints_and_the_input_window(self):
        self.assertEqual(clock_pulse(.7, 200, 12), 'PULSE(0 0.7 200p 12p 12p 488p 1n)')
        for slew in (1, 6, 12, 23, 48, 60):
            pulse = clock_pulse(.7, 200, slew)
            start, rise, fall, width = (float(w[:-1]) for w in pulse.split()[2:6])
            self.assertEqual((rise, fall), (slew, slew))
            self.assertEqual(start + rise / 2, 206)
            self.assertEqual(start + rise + width + fall / 2, 706)
            self.assertGreater(start + 1000, 200 + 975)
        for slew in (0, -1, 61, float('nan'), float('inf')):
            with self.subTest(slew=slew), self.assertRaises(ValueError):
                clock_pulse(.7, 200, slew)
        for generator, args in [(address_deck, dict(window=(32, 16))), (deck, dict(bitline_ff=4))]:
            nominal = list(generator('* test', 'TT', **args))
            slower = list(generator('* test', 'TT', slew_ps=48, **args))
            start = 282 if generator is address_deck else 182
            changed = [b for a, b in zip(nominal, slower, strict=True) if a != b]
            self.assertEqual(changed, [f'Vclk clk 0 PULSE(0 0.7 {start}p 48p 48p 452p 1n)'])

    def test_both_driver_plateaus_end_before_the_next_ramp(self):
        source = list(clock_deck('* model', 'TT', .25, slew_ps=48))
        for tag in ('reference', 'macro'):
            self.assertIn(f'Vclk_{tag} clk_{tag} 0 PULSE(0 0.7 182p 48p 48p 452p 1n)', source)
            self.assertIn(f'.measure tran m_{tag}_low max v(clkb_{tag}) from=1450p to=1672p', source)
            self.assertIn(f'.measure tran m_{tag}_high min v(clkb_{tag}) from=1950p to=2172p', source)
            self.assertIn(f'.measure tran m_{tag}_pin integ i(Vclk_{tag}) from=1150p to=1650p', source)

    def test_complement_limits_include_every_transition(self):
        values = {key: level * .63 for key, _, level in address_measures(inputs=True)}
        values['m7_d0b'] = .092
        values['m11_d0b'] = .543
        self.assertEqual(dinb_limits(values), 'DINB low max 92.00 mV, high min 543.00 mV')

    def test_clock_driver(self):
        source = list(clock_deck('* model', 'TT', .25))
        self.assertIn('Xclkb clk clkb vctrl vss inv f=48', source)
        self.assertIn('Xclkb clk clkb vctrl vss inv f=128', source)
        self.assertIn('.tran 0.25p 2200p', source)
        self.assertEqual(sum(s.endswith(' 142.14f') for s in source), 2)
        samples = {}
        for tag in ('reference', 'macro'):
            for name, value in [('low', 0), ('high', .7), ('fall', 1231e-12), ('rise', 1732e-12),
                                ('rail', -1e-13), ('pin', -1e-14)]:
                samples[f'm_{tag}_{name}'] = value
        self.assertEqual(set(samples), {key for key, _, _ in clock_measures(.7)})

        def report(values):
            return clock_power('\n'.join(f'{k} = {v}' for k, v in values.items()), 'TT')

        self.assertEqual(report(samples).splitlines()[-1].split(), ['macro', '25.00', '26.00', '70.000', '10.000'])
        for name, bad in [('reference_low', .2), ('macro_high', .4), ('macro_fall', 1e-9),
                          ('reference_rise', 2e-9), ('macro_rail', 0), ('reference_pin', 1e-14)]:
            with self.subTest(name=name), self.assertRaises(ValueError):
                report({**samples, 'm_' + name: bad})

    def test_fixture(self):
        source = list(address_deck('* model', 'TT', window=(64, 32), step_ps=1))
        self.assertIn('.tran 1p 12200p', source)
        wave, = [line for line in source if line.startswith('Va0 ')]
        self.assertIn('50p 0.0 224p 0.0 236p 0.7 332p 0.7 344p 0.0 1035p 0.0', wave)
        for window in [(238, 50), (0, 0), (16, -17), (32, 723)]:
            with self.subTest(window=window), self.assertRaisesRegex(ValueError, 'overlap'):
                list(address_deck('* model', 'TT', window=window))
        self.assertEqual(sum(' vctrl vss posedge' in s for s in source), 7)
        self.assertIn('Xclkb clk clkb vctrl vss inv f=128', source)
        self.assertIn('Cclkb clkb vss 78f', source)
        self.assertIn('Xren ra0 clk clkb req vctrl vss posedge', source)
        self.assertIn('Xcap vss req cap vctrl vss and2 f=32 front=8', source)
        self.assertIn('Xwen ra1 clk clkb weq vctrl vss posedge', source)
        self.assertIn('Xdata0 ra0 clk clkb d0 vctrl vss posedge f=5', source)
        self.assertIn('Xdinb0 d0 d0b vctrl vss dinb_inv', source)
        self.assertIn('.subckt dinb_inv i o vp vn\nNp o i vp vp pmos_rvt l=21n nfin=4\n'
                      'Nn o i vn vn nmos_rvt l=21n nfin=6\n.ends dinb_inv', '\n'.join(source))
        self.assertEqual(Counter(s.split()[1] for s in source if s.startswith('Xload')),
                         {'d0': 4, 'd0b': 4})
        queries = list(address_measures(inputs=True))
        levels = {key: target for key, _, target in queries}
        self.assertEqual(len(levels), 120)
        self.assertIn(('m0_d0', 'min v(xaddr.d0) from=450p to=1150p', 1), queries)
        self.assertIn(('m0_d0b', 'max v(xaddr.d0b) from=450p to=1150p', 0), queries)
        for cycle, (_, value) in enumerate(TRANSITIONS):
            self.assertEqual(levels[f'm{cycle}_rp0_{value}q'], 0)
            self.assertEqual(levels[f'm{cycle}_req'], value & 1)
            self.assertEqual(levels[f'm{cycle}_weq'], value >> 1)
            self.assertEqual(levels[f'm{cycle}_d0'], value & 1)
            self.assertEqual(levels[f'm{cycle}_d0b'], 1 - (value & 1))
            self.assertEqual(levels[f'm{cycle}_gate'], int(value == 0))

    def test_macro_loads(self):
        nets = 'clk clkb t1 req weq ra0 ra0b ra1 ra1b re we din63 DIN[63] DINB[63]'.split()
        nets.extend(f'rp0_{i}{suffix}' for i in range(4) for suffix in 'dqab')
        buses = {name: i + 1 for i, name in enumerate(nets)}
        loads = list(input_loads(buses, 63))
        self.assertEqual(len({line.split()[0].lower() for line in loads}), 30)
        self.assertIn('Cbus_clkb clkb vss 2f', loads)
        self.assertIn('Cbus_DIN[63] d0 vss 13f', loads)
        self.assertIn('Cbus_DINB[63] d0b vss 14f', loads)
        source = list(address_deck('* model', 'SS', window=(168, 50), loads=loads))
        self.assertEqual([s for s in source if s.startswith('Cbus_')], loads)
        for key, value in [('clkb', 0), ('rp0_3q', float('nan')), ('DINB[63]', -1)]:
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, 'routing load'):
                list(input_loads({**buses, key: value}, 63))
        with self.assertRaisesRegex(ValueError, 'routing load'):
            list(input_loads(buses, 0))

    def test_sweep(self):
        calls = []

        def sample(setup, hold):
            calls.append((setup, hold))
            if setup < 27 or hold < -5:
                raise VoltageError('incorrect output')

        self.assertEqual(input_sweep(sample), {'setup': (26, 28), 'hold': (-6, -4)})
        self.assertEqual(calls[0], (168, 50))
        self.assertEqual(len(calls), len(set(calls)))
        self.assertTrue(all(s == 168 or h == 50 for s, h in calls))
        for pair in ((26, 50), (28, 50), (168, -6), (168, -4)):
            self.assertIn(pair, calls)

    def test_sweep_errors(self):
        with self.assertRaisesRegex(ValueError, 'No failing setup'):
            input_sweep(lambda s, h: None)
        queries = [('m0_data', 'unused', 1)]
        with self.assertRaises(VoltageError):
            input_sweep(lambda s, h: read_measurements('m0_data = 0', .7, queries))
        for log in ('', 'm0_data = nan', 'warning: failed', 'm0_data = 0\nm0_data = 0'):
            def sample(setup, hold):
                if setup != 168:
                    read_measurements(log, .7, queries)

            with self.subTest(log=log), self.assertRaises(ValueError) as result:
                input_sweep(sample)
            self.assertNotIsInstance(result.exception, VoltageError)


class Measurements(unittest.TestCase):
    def test_idle_power(self):
        for target, states in [('phases', [None]), ('column', [0, 1]), ('dinb', [0, 1]),
                               ('read', [None]), ('write', [None])]:
            with self.subTest(target=target):
                self.verify_idle(target, states)

    def verify_idle(self, target, states):
        source = list(idle_deck('* test', 'TT', target))
        self.assertFalse(any(line.startswith('.ic') for line in source))
        columns = 4 if target == 'column' else 0
        guesses = [line for line in source if line.startswith('.nodeset')]
        self.assertEqual(len(guesses), 2 if target == 'phases' else columns * 65)
        if target == 'phases':
            for tag, line in zip(('reference', 'macro'), guesses, strict=True):
                expected = [f'v(x{tag}.t{i})={"0.7" if i % 2 else "0"}' for i in range(1, 54)]
                self.assertEqual(line.split()[1:], expected)
        self.assertEqual(sum(line.endswith(' vrf8t') for line in source), columns * 64)
        self.assertEqual(sum(' delay_inv f=' in line for line in source), 52 if target == 'phases' else 0)
        samples = {}
        for version, current in [('reference', -1e-9), ('macro', -2e-9)]:
            for data in states:
                if target == 'read':
                    tag = version
                    self.assertIn(f'X{tag} 0 0 0 0 0 0 0 {tag} 0 {tag}', source)
                    begin = next(i for i, line in enumerate(source) if line.startswith(f'.subckt {tag} '))
                    lines = source[begin + 1:source.index(f'.ends {tag}')]
                    if tag == 'macro':
                        self.assertEqual(lines, [line for line in array()
                                                 if line.startswith('Xcap') or line.endswith(' read_pulse')])
                    else:
                        self.assertIn('Xcapb cap capb vctrl vss inv f=24', lines)
                        self.assertEqual(sum(line.endswith(' and2 f=48 front=10') for line in lines), 4)
                elif target == 'write':
                    tag = version
                    self.assertIn(f'X{tag} 0 0 0 0 0 {tag} 0 {tag}', source)
                    begin = next(i for i, line in enumerate(source) if line.startswith(f'.subckt {tag} '))
                    lines = source[begin + 1:source.index(f'.ends {tag}')]
                    self.assertEqual(len(lines), 4)
                    if tag == 'macro':
                        self.assertEqual(lines, [line for line in array() if line.startswith('Xw')
                                                 and line.split()[0].endswith('_pulse')])
                    else:
                        self.assertTrue(all(line.endswith(' and2 f=48 front=10') for line in lines))
                elif data is None:
                    tag = version
                    self.assertIn(f'X{tag} 0 0 0 {tag} {tag} 0 {tag}', source)
                elif target == 'dinb':
                    tag = f'{version}{data}'
                    kind = 'inv f=5' if version == 'reference' else 'dinb_inv'
                    self.assertIn(f'X{tag} {tag if data else 0} dinb{tag} {tag} 0 {kind}', source)
                else:
                    tag = f'{version}{data}'
                    kind = 'old_column' if version == 'reference' else 'column'
                    self.assertIn(f'X{tag} 0 {tag} 0 0 wbl{tag} wblb{tag} rbl{tag} sense{tag} {tag} 0 {kind}', source)
                samples[f'i(v{tag})'] = current
                samples.update({node: value * .7 for node, value in idle_levels(tag, data, target)})
        self.assertEqual(len(samples), {'column': 4 * (1 + 4 + 2 * 64), 'phases': 114,
                                        'dinb': 8, 'read': 14, 'write': 10}[target])
        self.assertEqual([s.split()[1] for s in source if s.startswith('print ')], list(samples))

        def result(values):
            return idle_power('\n'.join(f'{k} = {v}' for k, v in values.items()), 'TT', target)

        self.assertEqual(result(samples).count('+0.7000'), len(states))
        if columns:
            faults = [('v(qbmacro1_63)', .7), ('v(qreference0_0)', .7),
                      ('v(rblmacro0)', 0), ('v(sensemacro1)', .7), ('i(vmacro1)', 1e-9)]
        elif target == 'dinb':
            faults = [('v(dinbmacro0)', 0), ('v(dinbreference1)', .7), ('i(vreference0)', 0)]
        elif target == 'read':
            faults = [('v(xmacro.capb)', 0), ('v(xreference.cap)', .7),
                      ('v(xmacro.r3_pulse)', .7), ('i(vmacro)', 'NaN')]
        elif target == 'write':
            faults = [('v(xmacro.w3_pulse)', .7), ('v(xreference.w0_pulse)', .7),
                      ('i(vmacro)', 'NaN'), ('i(vreference)', 0)]
        else:
            faults = [('v(xmacro.t53)', 0), ('v(xreference.fire)', .7),
                      ('i(vmacro)', 0), ('v(xmacro.t2)', 'NaN')]
        for name, bad in faults:
            with self.subTest(name=name), self.assertRaises(ValueError):
                result({**samples, name: bad})
        del samples['i(vreference)' if states[0] is None else 'i(vreference0)']
        with self.assertRaisesRegex(ValueError, 'idle current'):
            result(samples)

    def test_address_pairs_and_capture(self):
        pairs = {(a, b) for a in range(4) for b in range(4) if a != b}
        self.assertEqual(set(TRANSITIONS), pairs)
        source = list(address_deck('* test', 'TT'))
        self.assertIn('Xt2 t1 t2 vctrl vss delay_inv f=3', source)
        self.assertIn('Xsample t1 vss sample vctrl vss and2 f=8 front=3', source)
        self.assertEqual(sum(line.endswith(' vctrl vss posedge') for line in source), 4)
        queries = list(address_measures())
        self.assertEqual(len(queries), len(pairs) * (4 * 2 + 2))
        samples = {key: .7 * target for key, _, target in queries}

        def read():
            text = ''.join(f'{k} = {v}\n' for k, v in samples.items())
            return read_measurements(text, .7, queries)

        self.assertEqual(read(), samples)
        for cycle, (_, new) in enumerate(TRANSITIONS):
            self.assertEqual(samples[f'm{cycle}_q{new}_850'], 0)
            self.assertEqual(samples[f'm{cycle}_gate'], 0 if new else .7)
            self.assertEqual(samples[f'm{cycle}_restore'], .7)
        samples['m0_q1_850'] = .7
        with self.assertRaisesRegex(ValueError, 'voltage checks'):
            read()

    def test_full_idle_macro_checks_every_cell_with_no_forced_state(self):
        for bit in (0, 1):
            lines = list(macro_idle_deck('* test', 'TT', bit))
            self.assertIn('op', lines)
            self.assertFalse(any(line.startswith(('.ic ', 'tran ')) for line in lines))
            self.assertEqual(sum(line.startswith('Xbit') for line in lines), 16384)
            sources = [line for line in lines if line.startswith('V') and not line.startswith('VRF')]
            self.assertEqual(sources, ['Vcore vcore 0 0.7', 'Vctrl vctrl 0 0.7'])
            instance, = [line.split() for line in lines if line.startswith('Xdut ')]
            pins = dict(zip(ports(64), instance[1:-1], strict=True))
            for name, net in pins.items():
                expected = name if name.startswith('dout') or name in ('vctrl', 'vcore') else '0'
                self.assertEqual(net, expected)
            samples = dict(macro_levels(bit))
            self.assertEqual(len(samples), 34639)
            seeds = [item for line in lines if line.startswith('.nodeset ')
                     for item in line.split()[1:]]
            self.assertIn('v(xdut.xt1.idle)=0.7', seeds)
            self.assertIn('v(xdut.xt1.request)=0', seeds)
            self.assertIn('Rinit seed 0 1k', lines)
            self.assertIn('v(seed)=1', seeds)
            self.assertFalse(any(item.startswith('v(xdut.q') for item in seeds))
            init = [line.split() for line in lines if line.startswith('Binit')]
            self.assertEqual(len(init), 32768)
            self.assertEqual(len({name for name, *_ in init}), len(init))
            self.assertCountEqual([f'v({node})' for _, node, *_ in init],
                                  [node for node in samples if node.startswith('v(xdut.q')])
            for _, node, rail, expr in init:
                high = samples[f'v({node})']
                self.assertEqual(rail, 'vcore' if high else '0')
                voltage = f'V({node},vcore)' if high else f'V({node})'
                self.assertEqual(expr, f'I=V(seed)*{voltage}*0.001')
            observed = [item for line in lines if line.startswith('print ') for item in line.split()[1:]]
            self.assertCountEqual(observed, [*samples, 'v(seed)', 'i(vcore)', 'i(vctrl)'])
            for bank in range(4):
                for column in range(64):
                    self.assertEqual(samples[f'v(dout{column})'], bit)
                    for row in range(64):
                        suffix = f'{bank}_{column}_{row})'
                        self.assertEqual(samples['v(xdut.q' + suffix], bit)
                        self.assertEqual(samples['v(xdut.qb' + suffix], 1 - bit)

    def test_slow_and_fast_idle_guess_internal_decode_stacks_but_never_force_them(self):
        for corner, vdd in (('SS', '0.63'), ('FF', '0.77')):
            lines = list(macro_idle_deck('* test', corner, 0))
            guesses = [term.split('=') for line in lines if line.startswith('.nodeset ')
                       for term in line.split()[1:]]
            self.assertFalse(any(line.startswith('.ic ') for line in lines))
            levels = dict(guesses)
            self.assertEqual(len(levels), len(guesses))
            self.assertEqual(levels['v(xdut.xsample.yb)'], vdd)
            self.assertEqual(levels['v(xdut.xcol3_63.xwb.mid)'], '0')
            for bank in range(4):
                for row in range(64):
                    for port in 'rw':
                        name = f'xdut.x{port}{bank}_wl{row}'
                        self.assertEqual(levels[f'v({name}.y)'], vdd)
                        for index in range(3):
                            self.assertEqual(levels[f'v({name}.s{index})'], '0')

    def test_full_idle_supplies_and_state_reject_incomplete_or_unsettled_solutions(self):
        values = {node: state * .7 for node, state in macro_levels(1)}
        values.update({'v(seed)': 0, 'i(vcore)': -1e-6, 'i(vctrl)': -2e-6})

        def measure(samples):
            return macro_idle_power('\n'.join(f'{k} = {v}' for k, v in samples.items()), 'TT', 1)

        self.assertIn('core 0.700000, controls 1.400000, total 2.100000', measure(values))
        for node, bad in [('v(seed)', 1e-12), ('i(vcore)', 0), ('i(vctrl)', 1e-8), ('v(xdut.q3_63_63)', .3),
                          ('v(xdut.qb0_0_0)', .7), ('v(xdut.r2_wl56)', .7), ('v(dout63)', 0)]:
            with self.subTest(node=node), self.assertRaises(ValueError):
                measure({**values, node: bad})
        for node in ('v(seed)', 'i(vctrl)', 'v(xdut.wblb3_63)'):
            with self.subTest(missing=node), self.assertRaises(ValueError):
                measure({k: v for k, v in values.items() if k != node})

    def test_standby_uses_unforced_cells_and_both_bitline_supplies(self):
        source = list(standby_deck('* test', 'TT'))
        self.assertEqual(sum(line.startswith('.nodeset') for line in source), 4)
        self.assertFalse(any(line.startswith('.ic') for line in source))
        for count in (6, 8):
            cell, = [line for line in source if f'.subckt vrf{count}t ' in line]
            self.assertEqual(sum(s.startswith('N') for s in cell.splitlines()), count)
            self.assertEqual('Nrd' in cell, count == 8)
        values = {}
        for tag in ('60', '61', '80', '81'):
            values[f'v(q{tag})'] = .7 * int(tag[1])
            values[f'v(qb{tag})'] = .7 * (1 - int(tag[1]))
            values[f'i(vdd{tag})'] = -1e-12
            values[f'i(vwr{tag})'] = -3e-12
            values[f'i(vrd{tag})'] = -2e-12 if tag[0] == '8' else 0

        def run(samples):
            return standby('\n'.join(f'{k} = {v}' for k, v in samples.items()), 'TT')

        self.assertEqual(run(values).count('75.00%'), 2)
        for key, bad in [('v(qb80)', .1), ('i(vrd60)', -1e-12), ('i(vwr61)', 0), ('i(vdd80)', 'NaN')]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                run({**values, key: bad})
        del values['v(q81)']
        with self.assertRaisesRegex(ValueError, 'Missing'):
            run(values)

    def test_partial_and_duplicated_expansion(self):
        line = '    42 : n.xdut.xbit0_0_0.npu0 q qb vp vp pmos_sram'
        with self.assertRaisesRegex(ValueError, 'Wrong expansion'):
            inventory(line)
        with self.assertRaisesRegex(ValueError, 'Duplicate'):
            inventory(line + '\n' + line)

    def test_reject_bad_results(self):
        values = {}
        for name, _, target in measures(.7):
            if target is not None:
                value = .7 * target
            elif name.endswith(('up', 'dn', 'valid')):
                start = int(name.split('_')[0][1:]) * 1000 + 200
                edges = {'selup': 100, 'seldn': 810, 'capup': 545, 'capdn': 665,
                         'up': 300, 'dn': 720, 'valid': 600}
                value = (start + next(t for edge, t in edges.items() if name.endswith(edge))) * 1e-12
            else:
                value = -1.e-15
            self.assertNotIn(name, values)
            values[name] = value

        def output(samples):
            return ''.join(f'{key} = {value}\n' for key, value in samples.items())

        log = output(values)
        summary = check(log, 'TT')
        loaded = values.copy()
        for key, _, state in measures(.7, receiver=True):
            if key.endswith('_load'):
                loaded[key] = .7 * state
            elif key.endswith('_arrival'):
                loaded[key] = values[key.replace('_arrival', '_valid')] + 40e-12
            elif key.endswith('_begin'):
                loaded[key] = values[key.replace('_begin', '_valid')] - 20e-12
            elif key.endswith('_mid'):
                loaded[key] = values[key.replace('_mid', '_valid')] + 10e-12
            elif key.endswith('_end'):
                loaded[key] = values[key.replace('_end', '_valid')] + 60e-12
        # Change only one falling edge. Its slew and midpoint must stay
        # paired, independent of the worst value on any other cycle.
        loaded['m2_mid'] += 9e-12
        loaded['m2_end'] -= 10e-12
        routed, samples = analyze(output(loaded), 'TT', receiver=True)
        self.assertIn('Latest receiver threshold at 640.0 ps', routed)
        self.assertIn('maximum receiver slew 80.0 ps', routed)
        self.assertEqual([(n, edge, round(mid, 4), round(slew, 4)) for n, edge, mid, slew in samples],
                         [(1, 'rise', 604, 80), (2, 'fall', 613, 70), (4, 'rise', 604, 80),
                          (5, 'fall', 604, 80), (6, 'rise', 604, 80), (7, 'fall', 604, 80),
                          (9, 'rise', 604, 80), (12, 'fall', 604, 80)])
        with self.assertRaisesRegex(ValueError, 'Missing'):
            check(output({k: v for k, v in loaded.items() if k != 'm1_mid'}), 'TT', receiver=True)
        for key, bad in [('m1_load', 0), ('m1_arrival', 1.75e-9), ('m1_arrival', 2.11e-9),
                         ('m1_mid', loaded['m1_begin']), ('m2_mid', loaded['m2_arrival']),
                         ('m1_begin', 1.85e-9), ('m1_end', 1.83e-9), ('m1_end', 2.11e-9)]:
            with self.subTest(key=key, bad=bad), self.assertRaises(ValueError):
                check(output(loaded | {key: bad}), 'TT', receiver=True)
        self.assertNotIn('combined rails', summary)
        varied = output(values | {'m0_ctrl': -5e-15, 'm1_core': -2e-15, 'm2_ctrl': -3e-15})
        self.assertIn('concurrent peak 2.800, mean 1.750, second idle 1.400',
                      check(varied, 'TT', uniform=True))
        with self.assertRaisesRegex(ValueError, 'Invalid combined rail energy'):
            check(output(values | {'m0_core': 1e-15}), 'TT', uniform=True)
        self.assertIn('Earliest wordline 300.0 ps, wordline falls 720.0..720.0 ps', summary)
        self.assertIn('Discharged RBL max 0.0 mV, high sense min 700.0 mV, '
                      'capture min 700.0 mV, precharged RBL min 700.0 mV', summary)
        for extra in ['Warning: bad model', 'run simulation(s) aborted', 'm1_out = 0.7',
                      'munknown = 0', 'unrecognized parameter', 'Error: failed measurement']:
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                check(log + extra, 'TT')
        for key, bad in [('m1_out', 0), ('m1_core', 'NaN'), ('m1_rup', 0), ('m1_pre', .3),
                         ('mguard1_qb', .3), ('m1_sense', .4), ('m1_rdn', 1.1e-9),
                         ('m1_wseldn', 1.93e-9), ('m1_rselup', 1.49e-9), ('m1_capdn', 2e-9),
                         ('m1_valid', 2.12e-9), ('m1_roff1', .2), ('m10_woff0', .7),
                         ('m10_stop', .5), ('m11_fire', .4), ('m12_sample', .2), ('m13_out', .7)]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                check(output({**values, key: bad}), 'TT')
        with self.assertRaises(ValueError):
            check(log.split('\n', 1)[1], 'TT')


if __name__ == '__main__':
    unittest.main()
