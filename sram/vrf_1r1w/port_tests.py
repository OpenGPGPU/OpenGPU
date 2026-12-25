"""Fault injection for the read and write registers on the abutted VRF array."""
import unittest

from check_ports import verify_datapath
from datapath import datapath
from layout import CUT, FIN, M3, M4, V0, V2, V3, Y, box, rect


class PortTests(unittest.TestCase):
    def setUp(self):
        self.block = datapath(8)
        self.cells = {c.name: c for c in self.block.dependencies(True)}

    def verify(self):
        return verify_datapath(self.block, 8)

    def test_registered_array(self):
        self.assertEqual(self.verify(), 4064)

    def test_weakened_write_driver(self):
        for cell, bottom in (('gpu_vrf8t_bus_latch', 77.5), ('gpu_vrf8t_dinb', 104.5),
                             ('gpu_vrf8t_dinb', 401.5)):
            with self.subTest(cell=cell, bottom=bottom):
                driver = self.cells[cell]
                fin, = [p for p in driver.polygons if p.layer == FIN and box(p)[1] == bottom]
                driver.remove(fin)
                try:
                    with self.assertRaisesRegex(ValueError, 'Unexpected .*missing'):
                        self.verify()
                finally:
                    driver.add(fin)

    def test_merged_transmission_gates(self):
        latch = self.cells['gpu_vrf8t_latch']
        cut, = [p for p in latch.polygons if p.layer == CUT and box(p)[:2] == (54, 207)]
        latch.remove(cut)
        with self.assertRaisesRegex(ValueError, 'Short'):
            self.verify()

    def test_open_feedback(self):
        latch = self.cells['gpu_vrf8t_latch']
        via, = [p for p in latch.polygons if p.layer == V0 and box(p)[:2] == (558, 387)]
        latch.remove(via)
        with self.assertRaisesRegex(ValueError, 'Unconnected terminal'):
            self.verify()

    def test_reversed_master_phase(self):
        strip = self.cells['gpu_vrf8t_input_8']
        # Exchange only the master enable contacts, keeping both clock pins.
        y = 8 * Y
        strip.add(rect(M3, 261, y + 36, 279, y + 126),
                  rect(M4, 246, y + 96, 630, y + 120))
        a, b = sorted((p for p in strip.polygons if p.layer == V3 and box(p)[0] in (261, 585)), key=box)
        a.translate(0, .072)
        b.translate(0, -.072)
        with self.assertRaisesRegex(ValueError, 'Unexpected .*missing'):
            self.verify()

    def test_complement_open(self):
        inverter = self.cells['gpu_vrf8t_dinb']
        via, = [p for p in inverter.polygons if p.layer == V2 and box(p)[:2] == (153, 306)]
        inverter.remove(via)
        with self.assertRaisesRegex(ValueError, 'Unconnected terminal'):
            self.verify()

    def test_missing_sense_gate(self):
        cell = self.cells['gpu_vrf8t_collect']
        via, = [p for p in cell.polygons if p.layer == V2 and box(p)[:2] == (45, 27)]
        cell.remove(via)
        with self.assertRaisesRegex(ValueError, 'Unconnected terminal'):
            self.verify()

    def test_output_bit_swap(self):
        a, b = [label for label in self.block.labels if label.text in ('DOUT[0]', 'DOUT[1]')]
        a.text, b.text = b.text, a.text
        with self.assertRaisesRegex(ValueError, 'misplaced datapath pin'):
            self.verify()

    def test_missing_control_supply_bridge(self):
        via = next(p for p in self.block.polygons if p.layer == V3)
        self.block.remove(via)
        with self.assertRaisesRegex(ValueError, 'top-level routing'):
            self.verify()


if __name__ == '__main__':
    unittest.main()
