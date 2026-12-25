"""Optional GDS tests. Run with the gdstk environment described in README.md."""
from io import StringIO
import unittest

from check_tile import check_report, verify_core, verify_tile
from column_io import attach_columns
from layout import (ACTIVE, FIN, M1, M2, M3, M4, SRAMVT, V0, V1, V2, V3,
                    box, build_cell, rect, terminate, tile)
from probe import deck
from route_loads import Route, SECTIONS, column_with_rc, global_loads, ladder, shared_nets
from wordlines import attach_rows


class Bitcell(unittest.TestCase):
    def test_reference_and_abutments(self):
        self.assertEqual(verify_tile(tile(build_cell(), 4, 4)), 128)

    def test_bridged_wordlines(self):
        cell = build_cell()
        cell.add(rect(M3, 48, 37, 91, 55))
        with self.assertRaisesRegex(ValueError, 'Short'):
            verify_tile(tile(cell, 4, 4))

    def test_missing_read_contact(self):
        cell = build_cell()
        via, = [p for p in cell.polygons if p.layer == V2 and box(p)[0] == 69]
        cell.remove(via)
        with self.assertRaisesRegex(ValueError, 'Unconnected terminal'):
            verify_tile(tile(cell, 4, 4))

    def test_lost_read_fin(self):
        cell = build_cell()
        fin, = [p for p in cell.polygons if p.layer == FIN and box(p)[1] == 374.5]
        cell.remove(fin)
        with self.assertRaisesRegex(ValueError, 'Device mismatch'):
            verify_tile(tile(cell, 4, 4))

    def test_broken_read_bitline(self):
        cell = build_cell()
        rail, = [p for p in cell.polygons if p.layer == M2 and box(p)[1] == 387]
        cell.remove(rail)
        cell.add(rect(M2, 1, 387, 107, 405))
        with self.assertRaisesRegex(ValueError, 'M2 horizontal'):
            verify_core(tile(cell, 64, 64))

    def test_supply_contact(self):
        # Flatten to remove just one via. Keep the opposite strap intact.
        cell = build_cell()
        cell.remove(*cell.labels)
        tapped = terminate(tile(cell, 4, 4), 4, 4).flatten()
        self.assertEqual(verify_tile(tapped, tapped=True), 128)
        via, = [p for p in tapped.polygons if p.layer == V2 and box(p)[:2] == (-99, 126)]
        tapped.remove(via)
        with self.assertRaisesRegex(ValueError, 'Expected one conductor'):
            verify_tile(tapped, tapped=True)

    def test_missing_tap(self):
        tapped = terminate(tile(build_cell(), 4, 4), 4, 4)
        edge, = [c for c in tapped.dependencies(True) if c.name == 'gpu_vrf8t_edge']
        tap, = [p for p in edge.polygons if p.layer == ACTIVE and box(p)[:2] == (-116, 13.5)]
        edge.remove(tap)
        with self.assertRaisesRegex(ValueError, 'Bad body tap'):
            verify_tile(tapped, tapped=True)

    def test_mirror_pin_swap(self):
        tapped = terminate(tile(build_cell(), 4, 4), 4, 4)
        a, b = [label for label in tapped.labels if label.text in ('WBL[0]', 'WBL[1]')]
        a.text, b.text = b.text, a.text
        with self.assertRaisesRegex(ValueError, 'Wrong physical pin'):
            verify_tile(tapped, tapped=True)

    def test_missing_wordline_pin(self):
        tapped = terminate(tile(build_cell(), 4, 4), 4, 4)
        tapped.remove(next(label for label in tapped.labels if label.text == 'RWL[3]'))
        with self.assertRaisesRegex(ValueError, 'Missing or duplicated'):
            verify_tile(tapped, tapped=True)

    def test_invalid_report(self):
        rules = ''.join(f'<category><name>{i}</name></category>' for i in range(258))
        report = (f'<report-database><description>ASAP7 DRC runset</description><top-cell>a</top-cell>'
                  f'<cells><cell><name>a</name></cell></cells><categories>{rules}</categories>'
                  '<items><item><category>1</category></item></items></report-database>')
        with self.assertRaisesRegex(ValueError, '1 DRC markers'):
            check_report(StringIO(report), 'a')
        with self.assertRaisesRegex(ValueError, 'incomplete'):
            check_report(StringIO(report.replace(rules, '')), 'a')
        with self.assertRaisesRegex(ValueError, 'incomplete'):
            check_report(StringIO(report), 'b')


class Columns(unittest.TestCase):
    def setUp(self):
        self.block = attach_columns(terminate(tile(build_cell(), 4, 4), 4, 4), 4)
        cells = {c.name: c for c in self.block.dependencies(True)}
        self.read = cells['gpu_vrf8t_read']
        self.write = cells['gpu_vrf8t_write']

    def verify(self):
        return verify_tile(self.block, tapped=True, columns=True)

    def test_mirrored_columns(self):
        self.assertEqual(self.verify(), 216)

    def test_read_bitline_open(self):
        via, = [p for p in self.read.polygons if p.layer == V2 and box(p)[:2] == (153, 387)]
        self.read.remove(via)
        with self.assertRaisesRegex(ValueError, 'Unconnected terminal'):
            self.verify()

    def test_precharge_gate_open(self):
        via, = [p for p in self.read.polygons if p.layer == V0 and box(p)[:2] == (261, 36)]
        self.read.remove(via)
        with self.assertRaisesRegex(ValueError, 'Unconnected terminal'):
            self.verify()

    def test_sense_finger_open(self):
        via, = [p for p in self.read.polygons if p.layer == V0 and box(p)[:2] == (153, 99)]
        self.read.remove(via)
        with self.assertRaisesRegex(ValueError, 'Unconnected terminal'):
            self.verify()

    def test_undersized_read_pmos(self):
        # Removing the fourth fin restores the old 6/9-fin precharge and sense devices.
        fin, = [p for p in self.read.polygons if p.layer == FIN and box(p)[1] == 185.5]
        self.read.remove(fin)
        with self.assertRaisesRegex(ValueError, 'Device mismatch'):
            self.verify()

    def test_shorted_enable(self):
        self.write.add(rect(M3, 286, 270, 325, 292))
        with self.assertRaisesRegex(ValueError, 'Short'):
            self.verify()

    def test_broken_series_node(self):
        via, = [p for p in self.write.polygons if p.layer == V1 and box(p)[:2] == (207, 306)]
        self.write.remove(via)
        with self.assertRaisesRegex(ValueError, 'Unconnected terminal'):
            self.verify()

    def test_swapped_write_labels(self):
        a, b = [label for label in self.block.labels if label.text in ('DIN[0]', 'DINB[0]')]
        a.text, b.text = b.text, a.text
        with self.assertRaisesRegex(ValueError, 'Wrong physical pin'):
            self.verify()

    def test_swapped_write_drains(self):
        # Keep every pin intact and move the six drain contacts onto the
        # opposite write bitlines. The result has no opens or shorts.
        self.write.add(rect(M2, 0, 74.5, 610, 92.5))
        for via in self.write.polygons:
            x, y, _, _ = box(via)
            if via.layer == V1 and y in (74.5, 177.5):
                via.translate(0, 0.103 if y == 74.5 else -0.103)
                self.write.add(rect(M1, x, 74.5, x + 18, 195.5))
        with self.assertRaisesRegex(ValueError, 'Device mismatch'):
            self.verify()

    def test_wrong_threshold(self):
        self.read.add(rect(SRAMVT, 54, 54, 108, 216))
        with self.assertRaisesRegex(ValueError, 'Wrong threshold'):
            self.verify()


class Wordlines(unittest.TestCase):
    def setUp(self):
        base = terminate(tile(build_cell(), 8, 8), 8, 8)
        self.block = attach_rows(attach_columns(base, 8), 8)
        cells = {c.name: c for c in self.block.dependencies(True)}
        self.read = cells['gpu_vrf8t_8_rdecode']
        self.write = cells['gpu_vrf8t_8_wdecode']

    def verify(self):
        return verify_tile(self.block, size=8, tapped=True, columns=True, decoded=True)

    def test_all_eight_positions(self):
        self.assertEqual(self.verify(), 944)

    def test_wrong_row(self):
        # Swap the first two predecode connections without changing any pin.
        a, b = sorted((p for p in self.read.polygons if p.layer == V3 and box(p)[0] in (29, 171)), key=box)
        self.read.add(rect(M4, 0, box(a)[1], 204, box(a)[3]))
        delta = (box(b)[1] - box(a)[1]) / 1000
        a.translate(0, delta)
        b.translate(0, -delta)
        with self.assertRaisesRegex(ValueError, 'Device mismatch'):
            self.verify()

    def test_missing_pulse_contact(self):
        via, = [p for p in self.write.polygons if p.layer == V3 and box(p)[0] == -9]
        self.write.remove(via)
        with self.assertRaisesRegex(ValueError, 'Unconnected terminal'):
            self.verify()

    def test_write_driver_open(self):
        via, = [p for p in self.write.polygons if p.layer == V2 and box(p)[:2] == (33, 306)]
        self.write.remove(via)
        with self.assertRaisesRegex(ValueError, 'Unconnected terminal'):
            self.verify()

    def test_wrong_port(self):
        pulse, = [p for p in self.block.labels if p.text == 'WPULSE']
        pulse.text = 'RPULSE'
        with self.assertRaisesRegex(ValueError, 'Unexpected driver pin'):
            self.verify()

    def test_core_control_short(self):
        self.write.add(rect(M3, -99, -20, -81, 70))
        with self.assertRaisesRegex(ValueError, 'Short'):
            self.verify()

    def test_missing_driver_tap(self):
        tap, = [p for p in self.read.polygons if p.layer == ACTIVE and box(p)[:2] == (-116, 94.5)]
        self.read.remove(tap)
        with self.assertRaisesRegex(ValueError, 'Bad driver tap'):
            self.verify()


class RouteLoads(unittest.TestCase):
    def test_shared_wire_owners(self):
        self.assertEqual(list(shared_nets(('pre', 'w', 6))), ['wp1_2'] * 4)
        self.assertEqual(list(shared_nets(('pulse', 'r'))), [f'r{i}_pulse' for i in range(4)])
        self.assertEqual(list(shared_nets(('we',))), [f'w{i}_sel' for i in range(4)])
        self.assertEqual(list(shared_nets(('eval',))), [f'r{i}_sel' for i in range(4)])
        self.assertEqual(list(shared_nets(('rwl', 0))), [])

    def test_bus_loads_select_only_the_probed_column(self):
        buses = {'DIN[63]': 2, 'DINB[63]': 3, 'din63': 4, 'SENSE3[63]': 5, 'SENSE3[0]': 6,
                 'din0': 7, 'DIN[0]': 8, 'fire': 9, 'r1_sel': 10, 't1_idle': 11}
        parts = list(global_loads(buses, 63, {'r1_sel': 'r1_sel_rc0'}))
        self.assertCountEqual(parts, [
            'Cbus_d0 d0 vss 2f', 'Cbus_d0b d0b vss 3f', 'Cbus_din0 din0 vss 4f',
            'Cbus_sense3_0 sense3_0 vss 5f', 'Cbus_fire fire vss 9f',
            'Cbus_r1_sel r1_sel_rc0 vss 10f'])

    def test_ladder(self):
        route = Route(5, 900, 28000, 0)
        self.assertEqual([route.tap(y) for y in (0, 14000, 28000)], [SECTIONS, SECTIONS // 2, 0])
        with self.assertRaisesRegex(ValueError, 'outside'):
            route.tap(-1)
        nodes, parts = ladder('wl', route, load=14, probe=SECTIONS)
        self.assertEqual(nodes[-1], 'wl')
        resistors = [line.split() for line in parts if line.startswith('R')]
        caps = [line.split() for line in parts if line.startswith('C')]
        self.assertEqual([tuple(p[1:3]) for p in resistors], list(zip(nodes, nodes[1:])))
        self.assertEqual(sum(float(p[-1]) for p in resistors), 900)
        self.assertEqual([p[1] for p in caps if p[2] == 'vss'], nodes)
        self.assertEqual(sum(float(p[-1].removesuffix('f')) for p in caps), 19)
        self.assertEqual(caps[0][-1], caps[-1][-1])

    def test_endpoints(self):
        routes = {}
        for i in range(64):
            for line in ('rwl', 'wwl'):
                routes[line, i] = Route.from_trunk(line, 5, 900, 0, 28000)
            for line in ('rbl', 'wbl', 'wblb'):
                routes[line, i] = Route.from_trunk(line, 1, 220, 0, 7000)
        for name in ('eval', 'we'):
            routes[name,] = Route.from_trunk(name, 6, 870, 0, 28000)
        for port in 'rw':
            routes['pulse', port] = Route(7, 120, 0, 7000)
            for code in range(12):
                routes['pre', port, code] = Route(3, 120, 0, 7000)
        for bit in (0, 63):
            lines = list(deck('* test', 'TT', None, routed=column_with_rc(routes, bit)))
            self.assertIn('Xt2 t1 t2 vctrl vss delay_inv f=3', lines)
            seeded = list(deck('* test', 'TT', None, routed=column_with_rc(routes, bit),
                               guess_read_stack=True))
            # Numerical guesses must not alter devices, stimuli, thresholds or initial storage.
            self.assertEqual([s for s in seeded if not s.startswith('.nodeset')], lines)
            self.assertEqual([s for s in seeded if s.startswith('.nodeset')],
                             [f'.nodeset v(xdut.xbit{bank}_0_{row}.mid)=0'
                              for bank in range(4) for row in range(64)])
            clock_seeded = list(deck('* test', 'TT', None, routed=column_with_rc(routes, bit),
                                     guess_read_stack=True, guess_clkb=True))
            self.assertEqual(clock_seeded.count('.nodeset v(xdut.clkb)=0.7'), 1)
            clock_seeded.remove('.nodeset v(xdut.clkb)=0.7')
            self.assertEqual(clock_seeded, seeded)
            netlist = [line.split() for line in lines if line.startswith(('X', 'C', 'R'))]
            inst = {line[0]: line[1:] for line in netlist}
            self.assertEqual(len(inst), len(netlist))
            self.assertNotIn('Cr0_0', inst)
            self.assertNotIn('Crbl0', inst)
            self.assertEqual(inst['Xcol0_0'][2:4], ['w0_sel', 'r0_sel'])
            self.assertEqual(inst['Xr0_pulse'][0], inst['Xr0_sel'][2])
            self.assertEqual(inst['Xr0_sel'][2] == 'r0_sel', bit == 63)
            self.assertEqual(inst['Xw0_sel'][2] == 'w0_sel', bit == 0)
            self.assertEqual(inst['Xr0_wl0'][4] == 'r0_wl0', bit == 63)
            self.assertEqual(inst['Xw0_wl0'][4] == 'w0_wl0', bit == 0)
            self.assertEqual(inst['Xbit0_0_0'][4], 'rbl0_0')
            self.assertEqual(inst['Xbit0_0_63'][4], f'rbl0_0_rc{SECTIONS}')
            self.assertEqual(inst['Xbit0_0_63'][2:4], ['wbl0_0', 'wblb0_0'])
            self.assertEqual(inst['Xbit0_0_0'][5:7], ['w0_wl0', 'r0_wl0'])
            self.assertEqual(sum(key.startswith('R') for key in inst), 4 * (128 + 2 + 3) * SECTIONS)
            self.assertEqual(sum(line.startswith('.measure ') for line in lines), 863)


if __name__ == '__main__':
    unittest.main()
