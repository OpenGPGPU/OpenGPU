"""Optional GDS tests. Run with the gdstk environment described in README.md."""
from io import StringIO
import unittest

from check_tile import check_report, verify_core, verify_tile
from column_io import attach_columns
from layout import (ACTIVE, FIN, M1, M2, M3, M4, SRAMVT, V0, V1, V2, V3,
                    box, build_cell, rect, terminate, tile)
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
        via, = [p for p in self.read.polygons if p.layer == V0 and box(p)[:2] == (207, 36)]
        self.read.remove(via)
        with self.assertRaisesRegex(ValueError, 'Unconnected terminal'):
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


if __name__ == '__main__':
    unittest.main()
