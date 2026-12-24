"""Optional GDS tests. Run with the gdstk environment described in README.md."""
from io import StringIO
import unittest

from check_tile import check_report, verify_core, verify_tile
from layout import build_cell, terminate, tile, rect, box, M2, M3, V2, FIN, ACTIVE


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


if __name__ == '__main__':
    unittest.main()
