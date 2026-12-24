#!/usr/bin/env python3
"""Construct and check an experimental 8T bitcell tile, without macro views."""
import math
from pathlib import Path

import gdstk

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'depends/asap7_sram_0p0/gds/srambank_32b.gds'
# Nanometres. The source library uses a 0.25 nm database unit.
X, Y = 108, 432
FIN, GATE, CUT, ACTIVE, NSEL, PSEL = 2, 7, 10, 11, 12, 13
LIG, LISD, V0, M1, V1, M2, V2, M3, SDT = 16, 17, 18, 19, 21, 20, 25, 30, 88
SRAMDRC, BOUNDARY, SRAMVT = 99, 100, 110


def rect(layer, x0, y0, x1, y1):
    return gdstk.rectangle((x0 / 1000, y0 / 1000), (x1 / 1000, y1 / 1000), layer=layer)


def box(poly):
    return tuple(round(1000 * v, 2) for point in poly.bounding_box() for v in point)


def build_cell():
    # Derive the write port from the pinned OpenROAD 6T122 cell in memory.
    # See depends/asap7_sram_0p0/LICENSE for the source GDS license.
    lib = gdstk.read_gds(SOURCE)
    base, = (cell for cell in lib.cells if cell.name == 'sram_cell_6t_122')
    if base.references or base.paths or len(base.polygons) != 82 or lib.unit != 1e-6:
        raise ValueError('Unexpected SRAM reference cell')
    cell = gdstk.Cell('gpu_vrf8t')
    # Move the upper WWL contact clear of the Q tap.
    replaced = {(LIG, 54, 262), (V0, 59.5, 261), (M1, 59.5, 251),
                (V1, 59.5, 261), (M2, 36, 261)}
    for poly in base.polygons:
        x0, y0, _, _ = box(poly)
        key = poly.layer, x0, y0
        if key in replaced:
            replaced.remove(key)
        elif poly.layer in (BOUNDARY, SRAMDRC, SRAMVT):
            if box(poly) != (0, 0, X, 270):
                raise ValueError('Unexpected reference pitch')
            cell.add(rect(poly.layer, 0, 0, X, Y))
        else:
            cell.add(poly.copy())
    if replaced:
        raise ValueError('Missing upper wordline contacts')

    def contact(x, y):
        for layer in (V0, V1):
            cell.add(rect(layer, x - 9, y - 9, x + 9, y + 9))
        cell.add(rect(M1, x - 9, y - 19, x + 9, y + 19))

    contact(81, 270)
    cell.add(rect(LIG, 70, 262, 92, 278), rect(M2, 36, 261, 96, 279),
             rect(M3, 45, 270, 63, Y + 40))
    # Two three-fin devices share the intermediate diffusion. The left device
    # senses Q through a local interconnect. Its source goes to the new VSS rail.
    for y in range(297, Y + 1, 27):
        cell.add(rect(FIN, -27, y - 3.5, 135, y + 3.5))
    cell.add(rect(NSEL, -27, 270, 135, Y), rect(ACTIVE, -8, 337.5, 116, 418.5),
             rect(GATE, 17, 273, 37, Y + 8), rect(GATE, 71, 285, 91, Y + 8),
             rect(CUT, 54, 289, 108, 305), rect(CUT, 0, Y - 8, 108, Y + 8),
             rect(LISD, 42, 230, 58, 325), rect(LIG, 17, 309, 54, 325))
    for x in (0, 54, 108):
        cell.add(rect(SDT, x - 12, 337.5, x + 12, 418.5))
    # RWL runs parallel to WWL on M3. The RBL and supply run along M2.
    cell.add(rect(LIG, 71, 310, 100, 326), rect(M2, 81, 309, 99, 327),
             rect(V2, 81, 309, 99, 327), rect(M3, 81, -40, 99, Y + 40))
    contact(90, 318)
    for x, y in ((0, 360), (108, 396)):
        contact(x, y)
        cell.add(rect(LISD, x - 12, 337.5, x + 12, 418.5),
                 rect(M2, -27, y - 9, 135, y + 9))
    for label in base.labels:
        copy = label.copy()
        copy.text = {'BL': 'WBL', 'BLN': 'WBLB', 'WL': 'WWL'}.get(label.text, label.text)
        cell.add(copy)
    for name, x, y, layer in (('RWL', 90, 318, M3), ('RBL', 108, 396, M2), ('vss!', 0, 360, M2)):
        cell.add(gdstk.Label(name, (x / 1000, y / 1000), layer=layer, texttype=251))
    return cell


def tile(cell, rows, bits):
    if min(rows, bits) <= 0 or rows % 2 or bits % 2:
        raise ValueError('Reflected pairs require positive even dimensions')
    block = gdstk.Cell(f'gpu_vrf8t_{rows}x{bits}_core')
    # Alternate reflections share like source/drain contacts along each bitline.
    for i in range(2):
        for j in range(2):
            ref = gdstk.Reference(cell, origin=(2 * X * i / 1000, 2 * Y * j / 1000),
                                  rotation=math.pi * i, x_reflection=bool(i ^ j))
            ref.repetition = gdstk.Repetition(columns=rows // 2, rows=bits // 2,
                                              spacing=(2 * X / 1000, 2 * Y / 1000))
            block.add(ref)
    return block
