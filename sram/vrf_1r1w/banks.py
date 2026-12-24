"""Abut four identical decoded banks. Export the data, predecode and pulse interfaces."""
import gdstk

from column_io import LEFT, WRITE_WIDTH, attach_columns, via
from layout import (BOUNDARY, END, M3, M4, SIDE, V2, V3, X, Y,
                    build_cell, rect, terminate, tile)
from vrf_array import BANKS
from wordlines import DRIVER_DEPTH, attach_rows


def assemble(size=64):
    """Bank array only. Input registers, pulse generation and output collection are external."""
    bank = attach_rows(attach_columns(terminate(tile(build_cell(), size, size), size, size), size), size)
    top = gdstk.Cell(f'gpu_vrf8t_{size * BANKS}x{size}_banks')
    width, height = size * X, size * Y
    pitch = width + SIDE + WRITE_WIDTH - LEFT
    right = LEFT + pitch * BANKS
    top.add(rect(BOUNDARY, LEFT, -END - DRIVER_DEPTH, right, height + END + DRIVER_DEPTH))
    offsets = range(0, BANKS * pitch, pitch)

    def pin(name, metal, x, y):
        top.add(gdstk.Label(name, (x / 1000, y / 1000), layer=metal, texttype=251))

    def strap(name, y, x0=LEFT, x1=right, high=False):
        top.add(rect(M4, x0, y - 12, x1, y + 12))
        pin(name, M4, x1 - 24 if high else x0 + 24, y)

    def contact(x, y, track):
        via(top, V2, x, y)
        top.add(rect(M3, x - 9, min(y, track) - 18, x + 9, max(y, track) + 18),
                rect(V3, x - 9, track - 12, x + 9, track + 12))

    def power(name, y, dx):
        strap(name, y)
        for offset in offsets:
            for x in (offset - dx, offset + width + dx):
                top.add(rect(V3, x - 9, y - 12, x + 9, y + 12))

    for i, offset in enumerate(offsets):
        top.add(gdstk.Reference(bank, origin=(offset / 1000, 0)))
        for label in bank.labels:
            x, y = (round(v * 1000, 2) for v in label.origin)
            if label.text in ('WE', 'EVAL', 'RPULSE', 'WPULSE'):
                pin(f'{label.text}[{i}]', label.layer, offset + x, y)
            if i == 0 and label.text.startswith(('RPRE[', 'WPRE[')):
                strap(label.text, y)
    for bit in range(size):
        base = bit * Y
        power('vdd!', base + 108, 90)
        power('vss!', base + 396, 126)
        for name, dx, local, level in (('DIN', 594, 396, 348), ('DINB', 486, 45, 60)):
            track = base + (408 - level if bit % 2 else level)
            y = base + (Y - local if bit % 2 else local)
            x = width + SIDE + dx
            strap(f'{name}[{bit}]', track, x - 24, right, True)
            for offset in offsets:
                contact(offset + x, y, track)
        for i, offset in enumerate(offsets):
            x = offset + LEFT + 36
            y = base + (162 if bit % 2 else 270)
            track = base + 156 + 48 * i
            strap(f'SENSE{i}[{bit}]', track, LEFT, x + 24)
            contact(x, y, track)
    for edge, sign in ((-END, -1), (height + END, 1)):
        power('vctrl!', edge + sign * 126, 90)
    return top
