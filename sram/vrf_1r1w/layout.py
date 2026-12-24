#!/usr/bin/env python3
"""Construct a read-isolated 8T bitcell and tapped subarray for evaluation."""
import hashlib
import math
from pathlib import Path

import gdstk

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'depends/asap7_sram_0p0/gds/srambank_32b.gds'
SOURCE_SHA = 'bb2fe4b912afaf42103cc5a7f190d508de246ae9b7a682888c82a9c2e31d71b2'
# Nanometres. The source library uses a 0.25 nm database unit.
X, Y = 108, 432
NWELL, FIN, GATE, CUT, ACTIVE, NSEL, PSEL = 1, 2, 7, 10, 11, 12, 13
LIG, LISD, V0, M1, V1, M2, V2, M3, SDT = 16, 17, 18, 19, 21, 20, 25, 30, 88
SLVT, LVT, SRAMDRC, BOUNDARY, SRAMVT = 97, 98, 99, 100, 110
V3, M4, V4, M5 = 35, 40, 45, 50


def rect(layer, x0, y0, x1, y1):
    return gdstk.rectangle((x0 / 1000, y0 / 1000), (x1 / 1000, y1 / 1000), layer=layer)


def box(poly):
    return tuple(round(1000 * v, 2) for point in poly.bounding_box() for v in point)


def build_cell():
    # Derive the write port from the pinned OpenROAD 6T122 cell in memory.
    # See depends/asap7_sram_0p0/LICENSE for the source GDS license.
    if hashlib.sha256(SOURCE.read_bytes()).hexdigest() != SOURCE_SHA:
        raise ValueError('Expected the pinned ASAP7 SRAM reference GDS')
    lib = gdstk.read_gds(SOURCE)
    base, = (cell for cell in lib.cells if cell.name == 'sram_cell_6t_122')
    if base.references or base.paths or len(base.polygons) != 82 or lib.unit != 1e-6:
        raise ValueError('Unexpected SRAM reference cell')
    cell = gdstk.Cell('gpu_vrf8t')
    # Move the upper WWL contact clear of the Q tap and make room at the
    # lower WWL landing for the extended source and drain shapes.
    replaced = {(LIG, 54, 262), (V0, 59.5, 261), (M1, 59.5, 251),
                (V1, 59.5, 261), (M2, 36, 261), (M3, 45, -40),
                (V2, 45, -9), (V2, 45, 261), (LISD, 96, 202.5), (M1, 99, 167.5),
                (LIG, 22, -8), (V0, 30.5, -9), (V1, 30.5, -9), (M1, 30.5, -19),
                (LISD, -12, 19.5)}
    for poly in base.polygons:
        x0, y0, _, _ = box(poly)
        key = poly.layer, x0, y0
        if key in replaced:
            replaced.remove(key)
        elif poly.layer == SDT:
            # Cover the full fin rows of each source and drain. Align both edges
            # to the half-fin boundaries of the existing active rectangle.
            _, _, x1, y1 = box(poly)
            lo = 13.5 + 27 * math.floor((y0 - 13.5) / 27)
            hi = 13.5 + 27 * math.ceil((y1 - 13.5) / 27)
            cell.add(rect(SDT, x0, lo, x1, hi))
        elif poly.layer in (BOUNDARY, SRAMDRC, SRAMVT):
            if box(poly) != (0, 0, X, 270):
                raise ValueError('Unexpected reference pitch')
            cell.add(rect(poly.layer, 0, 0, X, Y))
        else:
            cell.add(poly.copy())
    if replaced:
        raise ValueError('Missing reference contact shapes')

    def contact(x, y):
        for layer in (V0, V1):
            cell.add(rect(layer, x - 9, y - 9, x + 9, y + 9))
        cell.add(rect(M1, x - 9, y - 19, x + 9, y + 19))

    def access(x, y, shift):
        cell.add(rect(V0, x - 9, y - 9, x + 9, y + 9),
                 rect(V1, x - 9, y + shift - 9, x + 9, y + shift + 9),
                 rect(M1, x - 9, y + shift - 14, x + 9, y + shift + 14))

    contact(33, 0)
    cell.add(rect(LIG, 21, -8, 42, 8), rect(LISD, -12, 21, 12, 67.5))
    # Leave the write-bitline drain contacted below the relocated WWL via.
    cell.add(rect(LISD, 96, 202.5, 120, 243), rect(M1, 99, 167.5, 117, 230))
    access(81, 270, 0)
    cell.add(rect(LIG, 69.5, 262, 90, 278), rect(M2, 27, 261, 91, 279),
             rect(V2, 33, -9, 51, 9), rect(V2, 33, 261, 51, 279),
             rect(M3, 33, -40, 51, Y + 40))
    # Two three-fin devices share the intermediate diffusion. The left device
    # senses Q through a local interconnect. Its source goes to the new VSS rail.
    for y in range(297, Y + 1, 27):
        cell.add(rect(FIN, -27, y - 3.5, 135, y + 3.5))
    cell.add(rect(NSEL, -27, 270, 135, Y), rect(ACTIVE, -8, 337.5, 116, 418.5),
             rect(GATE, 17, 273, 37, Y + 10), rect(GATE, 71, 285, 91, Y + 10),
             rect(CUT, 54, 285, 108, 302), rect(CUT, 0, Y - 9, 108, Y + 9),
             rect(LISD, 30, 222, 54, 322), rect(LIG, 17, 305, 44, 321))
    for x in (0, 54, 108):
        cell.add(rect(SDT, x - 12, 337.5, x + 12, 418.5))
    # RWL runs parallel to WWL on M3. The RBL and supply run along M2.
    cell.add(rect(LIG, 70, 311, 92, 327), rect(M2, 54, 315, 92, 333),
             rect(V2, 69, 315, 87, 333), rect(M3, 69, -40, 87, Y + 40))
    access(81, 319, 5)
    for x, y in ((0, 360), (108, 396)):
        contact(x, y)
        cell.add(rect(LISD, x - 12, 345, x + 12, 418.5),
                 rect(M2, -27, y - 9, 135, y + 9))
    # Signal names belong to the array. Repeated labels at cell level would
    # assign identical names to different physical rows or bit positions.
    for label in base.labels:
        if label.text in ('vdd!', 'vss!'):
            cell.add(label.copy())
    cell.add(gdstk.Label('vss!', (0, .36), layer=M2, texttype=251))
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


# End the shared diffusions half a gate pitch past the outer S/D contacts.
# One 54 nm edge strip plus a 108 nm body-tap column per side.
SIDE = 162
END = 54


def connect_edges(block, rows, bits):
    """Separate read and write driver access on opposite edges of the array."""
    def pin(name, index, layer, x, y):
        block.add(gdstk.Label(f'{name}[{index}]', (x / 1000, y / 1000), layer=layer, texttype=251))

    width, height = X * rows, Y * bits
    # M2 crosses the edge supply straps on M3 without vias.
    for bit in range(bits):
        for name, offset in [('RBL', 396), ('WBL', 186.5), ('WBLB', 83.5)]:
            y = Y * bit + (Y - offset if bit % 2 else offset)
            lo, hi = (-SIDE, 0) if name == 'RBL' else (width, width + SIDE)
            block.add(rect(M2, lo, y - 9, hi, y + 9))
            pin(name, bit, M2, lo + 20 if name == 'RBL' else hi - 20, y)
    for row in range(rows):
        for name, offset in [('RWL', 78), ('WWL', 42)]:
            x = X * row + (X - offset if row % 2 else offset)
            lo, hi = (height, height + END) if name == 'RWL' else (-END, 0)
            block.add(rect(M3, x - 9, lo, x + 9, hi))
            pin(name, row, M3, x, hi - 20 if name == 'RWL' else lo + 20)


def terminate(core, rows, bits):
    """Add body contacts and VDD/VSS straps to a core before attaching peripherals."""
    width, height = X * rows, Y * bits
    block = gdstk.Cell(f'gpu_vrf8t_{rows}x{bits}_tapped')
    block.add(gdstk.Reference(core))
    strip = gdstk.Cell('gpu_vrf8t_edge')
    strip.add(rect(NWELL, -SIDE, 81, 0, 189),
              rect(PSEL, -SIDE, 0, -54, 81), rect(NSEL, -SIDE, 81, -54, 189),
              rect(PSEL, -SIDE, 189, -54, Y),
              rect(NSEL, -54, 0, 0, 81), rect(PSEL, -54, 81, 0, 189), rect(NSEL, -54, 189, 0, Y),
              rect(SRAMVT, -54, 0, 0, Y))
    for y in range(0, Y + 1, 27):
        strip.add(rect(FIN, -SIDE, y - 3.5, 0, y + 3.5))
    for x in (-135, -81, -27):
        strip.add(rect(GATE, x - 10, -8, x + 10, Y + 8))
    for y in (0, Y):
        strip.add(rect(CUT, -SIDE, y - 9, 0, y + 9))
    # P+ substrate taps and the N+ well tap connect to dedicated M3 trunks.
    for lo, hi, rail in [(13.5, 67.5, 36), (94.5, 175.5, 135),
                         (202.5, 256.5, 234), (337.5, 418.5, 360)]:
        trunk = -90 if rail == 135 else -126
        strip.add(rect(ACTIVE, -116, lo, -100, hi),
                  rect(SDT, -120, lo, -96, hi), rect(LISD, -120, lo, -96, hi),
                  rect(V0, -117, rail - 9, -99, rail + 9),
                  rect(M1, -117, rail - 19, -99, rail + 19),
                  rect(V1, -117, rail - 9, -99, rail + 9),
                  rect(M2, -SIDE, rail - 9, 0, rail + 9),
                  rect(V2, trunk - 9, rail - 9, trunk + 9, rail + 9))
    for x, mirror in [(0, False), (width, True)]:
        for flip in (False, True):
            ref = gdstk.Reference(strip, origin=(x / 1000, 2 * Y / 1000 if flip else 0),
                                  rotation=math.pi if mirror else 0, x_reflection=mirror ^ flip)
            ref.repetition = gdstk.Repetition(columns=1, rows=bits // 2, spacing=(0, 2 * Y / 1000))
            block.add(ref)
        for rail, dx in (('vdd!', 90), ('vss!', 126)):
            cx = x + dx if mirror else x - dx
            block.add(rect(M3, cx - 9, -40, cx + 9, height + 40))
            block.add(gdstk.Label(rail, (cx / 1000, 0), layer=M3, texttype=251))
    # Both bit-axis ends expose the lower side of the mirrored 6T write core.
    for y, sign in [(0, -1), (height, 1)]:
        lo, hi = sorted([y, y + sign * END])
        block.add(rect(NSEL, -54, lo, width + 54, hi),
                  rect(PSEL, -SIDE, lo, -54, hi), rect(PSEL, width + 54, lo, width + SIDE, hi),
                  rect(SRAMVT, -54, lo, width + 54, hi))
        for offset in (27, 54):
            cy = y + sign * offset
            block.add(rect(FIN, -SIDE, cy - 3.5, width + SIDE, cy + 3.5))
    for mark in (SRAMDRC, BOUNDARY):
        block.add(rect(mark, -SIDE, -END, width + SIDE, height + END))
    connect_edges(block, rows, bits)
    return block
