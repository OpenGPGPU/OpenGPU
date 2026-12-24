"""Fault injection at the four-bank boundary. See README.md for gdstk setup."""
import unittest

from banks import assemble
from check_banks import verify_banks
from layout import M4, V2, V3, box, rect


class Banks(unittest.TestCase):
    def setUp(self):
        self.top = assemble(8)

    def verify(self):
        return verify_banks(self.top, 8)

    def test_four_banks(self):
        self.assertEqual(self.verify(), 4 * 944)

    def test_bad_offset(self):
        self.top.references[2].origin = (4.5, 0)
        with self.assertRaisesRegex(ValueError, 'Wrong bank placement'):
            self.verify()

    def test_open_write_drop(self):
        self.top.remove(next(p for p in self.top.polygons if p.layer == V2))
        with self.assertRaisesRegex(ValueError, 'Missing data connection'):
            self.verify()

    def test_missing_supply_contact(self):
        self.top.remove(next(p for p in self.top.polygons if p.layer == V3))
        with self.assertRaisesRegex(ValueError, 'Wrong fanout for vdd'):
            self.verify()

    def test_swapped_sense_banks(self):
        a, b = [label for label in self.top.labels if label.text in ('SENSE0[0]', 'SENSE2[0]')]
        a.text, b.text = b.text, a.text
        with self.assertRaisesRegex(ValueError, 'Wrong fanout for SENSE'):
            self.verify()

    def test_swapped_enables(self):
        a, b = [label for label in self.top.labels if label.text in ('WE[1]', 'WE[3]')]
        a.text, b.text = b.text, a.text
        with self.assertRaisesRegex(ValueError, 'Wrong bank control'):
            self.verify()

    def test_broken_predecode(self):
        label = next(p for p in self.top.labels if p.text == 'RPRE[0]')
        y = round(label.origin[1] * 1000)
        bus, = [p for p in self.top.polygons if p.layer == M4 and box(p)[1] == y - 12]
        x0, y0, x1, y1 = box(bus)
        self.top.remove(bus)
        x = (x0 + x1) / 2
        self.top.add(rect(M4, x0, y0, x - 64, y1), rect(M4, x + 64, y0, x1, y1))
        with self.assertRaisesRegex(ValueError, 'Wrong fanout for RPRE'):
            self.verify()


if __name__ == '__main__':
    unittest.main()
