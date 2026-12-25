"""Whole-macro geometry and fault injection on the VRF control paths."""

import unittest

from check_banks import point
from check_macro import verify_macro
from control_layout import controller
from extract_layout import overlap
from layout import BOUNDARY, FIN, LVT, M2, M4, M5, SLVT, V2, V4, box, rect
from macro_lef import abstract, edges
from route_loads import Route, folded_buses, folded_loads


class UniformMetalTests(unittest.TestCase):
    def setUp(self):
        self.buses = dict.fromkeys(folded_buses(), 1.0)
        self.routes = {(line, bit): Route(bit + 1, 0, 0, 1)
                       for line in ('rbl', 'wbl', 'wblb', 'rwl', 'wwl') for bit in range(64)}
        for port, select in (('r', 'eval'), ('w', 'we')):
            self.routes[select,] = Route(2, 0, 0, 1)
            self.routes['pulse', port] = Route(3, 0, 0, 1)
            for code in range(12):
                self.routes['pre', port, code] = Route(code + 1, 0, 0, 1)

    def test_one_load_per_net_with_private_wires_summed_across_bits(self):
        self.assertEqual(len(self.buses), 730)
        self.buses.update({'DIN[63]': 2, 'SENSE1[17]': 7, 'fire_yb': 3, 't1_active': 9})
        caps = folded_loads(self.routes, self.buses)
        self.assertEqual(len(caps), 813)
        self.assertEqual(sum(caps.values()), sum(self.buses.values()) +
                         4 * sum(r.capacitance for r in self.routes.values()))
        for name, value in {'clk': 1, 'd0': 65, 'd0b': 64, 'din0': 64, 'sense1_0': 70, 'sense0_0': 64,
                            'xfire.yb': 3, 'xt1.active': 9, 'xr0_pulse.yb': 1, 'xw2_sel.yb': 1,
                            'rbl2_0': 2080, 'wblb3_0': 2080, 'r0_wl63': 64, 'w2_wl0': 1,
                            'r1_sel': 3, 'w2_pulse': 4, 'rp2_3': 49}.items():
            self.assertEqual(caps[name], value, name)

    def test_unmapped_missing_and_nonphysical_loads(self):
        for bad in (self.buses | {'other': 1}, self.buses | {'DIN[3]': -0.1},
                    self.buses | {'clk': float('nan')}, {k: v for k, v in self.buses.items() if k != 'clkb'}):
            with self.assertRaises(ValueError):
                folded_loads(self.routes, bad)
        self.routes['rbl', 1] = Route(0, 0, 0, 1)
        with self.assertRaises(ValueError):
            folded_loads(self.routes, self.buses)
        self.routes.pop(('rbl', 1))
        with self.assertRaises(ValueError):
            folded_loads(self.routes, self.buses)
        self.routes['pre', 'r', 12] = Route(1, 0, 0, 1)
        with self.assertRaisesRegex(ValueError, 'inventory'):
            folded_loads(self.routes, self.buses)


class MacroTests(unittest.TestCase):
    def setUp(self):
        self.block = controller()
        self.cells = {c.name: c for c in self.block.dependencies(False)}
        self.pins = {label.text: label for label in self.block.labels}

    def test_complete_macro(self):
        self.assertEqual(verify_macro(self.block), 149662)

    def test_weakened_clock_driver(self):
        driver = self.cells['gpu_vrf_inv128']
        (fin,) = [p for p in driver.polygons if p.layer == FIN and box(p)[1] == 293.5]
        driver.remove(fin)
        with self.assertRaisesRegex(ValueError, 'Unexpected .*missing'):
            verify_macro(self.block)

    def test_read_pulse_pull_down(self):
        driver = self.cells['gpu_vrf_read_pulse_inv']
        (fin,) = [p for p in driver.polygons if p.layer == FIN and box(p)[1] == 320.5]
        driver.remove(fin)
        with self.assertRaisesRegex(ValueError, 'Unexpected .*missing'):
            verify_macro(self.block)

    def test_write_pulse_pull_down(self):
        driver = self.cells['gpu_vrf_write_pulse_inv']
        (fin,) = [p for p in driver.polygons if p.layer == FIN and box(p)[1] == 347.5]
        driver.remove(fin)
        with self.assertRaisesRegex(ValueError, 'Unexpected .*missing'):
            verify_macro(self.block)

    def test_missing_write_pulse_threshold(self):
        driver = self.cells['gpu_vrf_write_pulse_inv']
        (marker,) = [p for p in driver.polygons if p.layer == LVT]
        driver.remove(marker)
        with self.assertRaisesRegex(ValueError, 'threshold coverage'):
            verify_macro(self.block)

    def test_incomplete_delay_threshold(self):
        gate = self.cells['gpu_vrf_delay_inv4']
        (marker,) = [p for p in gate.polygons if p.layer == LVT]
        x, y, right, top = box(marker)
        gate.remove(marker)
        gate.add(rect(LVT, x, y, right, top - 81))
        with self.assertRaisesRegex(ValueError, 'threshold coverage'):
            verify_macro(self.block)

    def test_wrong_delay_threshold(self):
        gate = self.cells['gpu_vrf_delay_inv3']
        (marker,) = [p for p in gate.polygons if p.layer == LVT]
        marker.layer = SLVT
        with self.assertRaisesRegex(ValueError, 'low threshold'):
            verify_macro(self.block)

    def test_low_threshold_data_path(self):
        data = self.cells['gpu_vrf8t_256x64_ports']
        data.add(rect(LVT, 0, 0, 108, 432))
        with self.assertRaisesRegex(ValueError, 'low threshold'):
            verify_macro(self.block)

    def test_routing_abstract(self):
        pins, obs = edges(self.block)
        self.assertEqual(len(pins), 150)
        for name, rails in [('vdd!', 64), ('vctrl!', 2), ('vss!', 64)]:
            self.assertEqual(sum(layer == M4 for layer, _ in pins[name]), rails)
            self.assertEqual(sum(layer == M5 for layer, _ in pins[name]), 8)
        for name, group in pins.items():
            for layer, pad in group:
                self.assertFalse(any(overlap(pad, obstruction) for obstruction in obs[layer]), name)
        for pin, layer, pad in [
            ('DIN[63]', M4, (36234, 33342, 36450, 33366)),
            ('DOUT[0]', M2, (0, 6192, 216, 6210)),
        ]:
            self.assertEqual(pins[pin], [(layer, pad)])
        lef = '\n'.join(abstract(self.block))
        self.assertIn('SIZE 36.450 BY 39.420 ;', lef)
        self.assertIn('PIN CLK\n    DIRECTION INPUT ;\n    USE CLOCK ;', lef)
        self.assertEqual(lef.count('DIRECTION OUTPUT ;'), 64)
        self.assertEqual(lef.count('DIRECTION INPUT ;'), 83)
        self.assertEqual(lef.count('USE POWER ;'), 2)
        self.assertEqual(lef.count('USE GROUND ;'), 1)

    def test_incomplete_edge_metal(self):
        x, y = point(self.pins['CLK'])[:2]
        (trunk,) = [
            p for p in self.block.polygons if p.layer == M5 and box(p)[0] == x - 12 and box(p)[3] == y + 24
        ]
        # Leave the label on metal but disconnect the last 12 nm from the edge.
        a, b, c, d = box(trunk)
        self.block.remove(trunk)
        self.block.add(rect(M5, a, b, c, d - 12))
        with self.assertRaisesRegex(ValueError, 'Insufficient pin metal'):
            edges(self.block)
        with self.assertRaisesRegex(ValueError, 'Expected one conductor'):
            verify_macro(self.block)

    def test_missing_redundant_supply_via(self):
        x = point(next(p for p in self.block.labels if p.text == 'vdd!' and p.layer == M5))[0]
        contacts = [p for p in self.block.polygons if p.layer == V4 and box(p)[0] == x - 12]
        self.assertEqual(len(contacts), 64)
        self.block.remove(contacts[15])
        with self.assertRaisesRegex(ValueError, 'Expected one conductor'):
            verify_macro(self.block)

    def test_moved_boundary(self):
        (boundary,) = [p for p in self.block.polygons if p.layer == BOUNDARY]
        boundary.translate(0, 0.054)
        with self.assertRaisesRegex(ValueError, 'boundary'):
            verify_macro(self.block)

    def test_missing_clock_label(self):
        self.block.remove(self.pins['CLK'])
        with self.assertRaisesRegex(ValueError, 'macro pin'):
            verify_macro(self.block)

    def test_swapped_address_pins(self):
        a, b = (self.pins[f'RA[{i}]'] for i in (0, 1))
        a.text, b.text = b.text, a.text
        with self.assertRaisesRegex(ValueError, 'Short|Open net'):
            verify_macro(self.block)

    def test_control_bridge(self):
        x, y = point(self.pins['RA[0]'])[:2]
        other = point(self.pins['RA[1]'])[0]
        self.block.add(rect(M5, x, y - 12, other, y + 12))
        with self.assertRaisesRegex(ValueError, 'Short'):
            verify_macro(self.block)

    def test_missing_write_enable_contact(self):
        x = point(self.pins['WE'])[0]
        via = next(p for p in self.block.polygons if p.layer == V4 and box(p)[0] == x - 12)
        self.block.remove(via)
        with self.assertRaisesRegex(ValueError, 'Open net'):
            verify_macro(self.block)

    def test_missing_substrate_contact(self):
        taps = self.cells['gpu_vrf_ctrl_tap']
        taps.remove(next(p for p in taps.polygons if p.layer == V2 and box(p)[1] > 300))
        with self.assertRaisesRegex(ValueError, 'Expected one conductor|Open net'):
            verify_macro(self.block)

    def test_odd_strength_gate(self):
        # Reduce each two-fin pull-down in the f=5 NAND to a single fin.
        nand = self.cells['gpu_vrf_nand5']
        (fin,) = [p for p in nand.polygons if p.layer == FIN and box(p)[1] == 293.5]
        nand.remove(fin)
        with self.assertRaisesRegex(ValueError, 'Unexpected .*missing'):
            verify_macro(self.block)


if __name__ == '__main__':
    unittest.main()
