"""Optional GDS tests. Run with the gdstk environment described in README.md."""
import unittest

from check_tile import verify_core, verify_tile
from layout import build_cell, tile, rect, box, M2, M3, V2, FIN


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
        via, = [p for p in cell.polygons if p.layer == V2 and box(p)[0] == 81]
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


if __name__ == '__main__':
    unittest.main()
