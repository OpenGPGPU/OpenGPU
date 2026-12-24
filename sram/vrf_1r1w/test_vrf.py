"""Dependency-free structural and transient checker tests. No PDK required."""
from collections import Counter
import unittest

from probe import check, deck, inventory, measures, OPS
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
        self.assertEqual(sum(line.startswith('Xbit') for line in source), 256)
        self.assertEqual(sum(' vctrl vss word drive=' in line for line in source), 512)
        self.assertEqual(sum(line.startswith('.ic v(xdut.q') for line in source), 256)
        self.assertEqual(sum(line.startswith('.measure') for line in source), len(list(measures(.63))))
        self.assertNotIn('xdut.xdut', '\n'.join(source))
        self.assertTrue(all(r is None or w is None or r // 32 != w // 32 for r, w, _ in OPS))


class Measurements(unittest.TestCase):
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
            elif name.endswith(('up', 'dn')):
                start = int(name.split('_')[0][1:]) * 1000 + 200
                value = (start + (300 if name.endswith('up') else 720)) * 1e-12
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
                         ('mguard1_qb', .3), ('m1_sense', .4), ('m1_rdn', 1.1e-9)]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                check(output({**values, key: bad}), 'TT')
        with self.assertRaises(ValueError):
            check(log.split('\n', 1)[1], 'TT')


if __name__ == '__main__':
    unittest.main()
