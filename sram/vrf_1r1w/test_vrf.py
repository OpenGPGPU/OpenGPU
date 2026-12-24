"""Dependency-free structural and transient checker tests. No PDK required."""
from collections import Counter
import unittest

from probe import (address_deck, address_measures, check, deck, inventory, measures, OPS,
                   read_measurements, standby, standby_deck, TRANSITIONS)
from vrf_array import array, ports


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
        self.assertEqual(sum(' vctrl vss word drive=' in line for line in source), 512)
        self.assertEqual(sum(line.startswith('.ic v(xdut.q') for line in source), 256)
        self.assertEqual(sum(line.startswith('.measure') for line in source), len(list(measures(.63))))
        self.assertNotIn('xdut.xdut', '\n'.join(source))
        self.assertTrue(all(r is None or w is None or r // 32 != w // 32 for r, w, _ in OPS))


class Measurements(unittest.TestCase):
    def test_address_pairs_and_capture(self):
        pairs = {(a, b) for a in range(4) for b in range(4) if a != b}
        self.assertEqual(set(TRANSITIONS), pairs)
        source = list(address_deck('* test', 'TT'))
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
        self.assertIn('300.0 ps', check(log, 'TT'))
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
