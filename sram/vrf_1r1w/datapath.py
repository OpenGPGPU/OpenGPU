"""Pitch-matched transmission gate latch, edge registers and column data ports."""
import math

import gdstk

from banks import assemble
from column_io import LEFT, WRITE_WIDTH, column_base, diffusion, reach, via
from layout import (BOUNDARY, CUT, END, FIN, GATE, LIG, M1, M2, M3, M4,
                    NSEL, NWELL, PSEL, SIDE, V0, V2, V3, X, Y, rect)
from vrf_array import BANKS
from wordlines import DRIVER_DEPTH

LATCH = 648


def connect(cell, x, local, track, bottom):
    reach(cell, x, local, track)
    via(cell, V0, x, bottom)
    cell.add(rect(M1, x - 9, min(track, bottom) - 9, x + 9, max(track, bottom) + 9))


def latch(*, drive_bus=False):
    """Low-to-high bit direction. D and Q abut directly on the same M2 track."""
    if drive_bus:
        # Keep 27 nm of well enclosure around the five-fin output PMOS.
        cell = column_base('gpu_vrf8t_bus_latch', LATCH, 229.5, well_start=40.5)
    else:
        cell = column_base('gpu_vrf8t_latch', LATCH, 216)
    for rail in (135, 360):
        cell.add(rect(M2, 0, rail - 9, LATCH, rail + 9))
    # Opposite gates in the two transmission pairs.
    for start, fins in ((54, 2), (540, 1)):
        diffusion(cell, start, start + 54, 121.5 if fins == 1 else 94.5, fins)
        diffusion(cell, start, start + 54, 283.5, fins)
        cell.add(rect(CUT, start, 207, start + 54, 225))
        for y in (45, 396):
            x = start + 27
            cell.add(rect(LIG, x - 15, y - 9, x + 15, y + 9))
            reach(cell, x, y, y)
        connect(cell, start, 135, 315, 297)
        connect(cell, start + 54, 135, 225, 297)
    # The two inverters in the retention path.
    for start, fins, track in ((216, 2, 225), (378, 5 if drive_bus else 3, 270)):
        diffusion(cell, start, start + 54, 67.5 if fins == 5 else 94.5, fins)
        diffusion(cell, start, start + 54, 256.5 if fins == 5 else 283.5, fins)
        reach(cell, start, 135, 135)
        reach(cell, start, 315 if fins == 2 else 333, 360)
        gate = 229.5 if fins == 5 else 225
        cell.add(rect(LIG, start, gate - 9, start + 39, gate + 9))
        reach(cell, start + 9, gate, track)
        connect(cell, start + 54, 135, track + 45, 315)
    cell.add(rect(M2, 0, 306, 72, 324), rect(M2, 414, 306, LATCH, 324),
             rect(M2, 90, 216, 612, 234), rect(M2, 252, 261, 405, 279))
    # ENB at x=162 and EN at x=486. Cross the feedback gate over on M3.
    cell.add(rect(M2, 63, 36, 180, 54), rect(M2, 468, 36, 585, 54),
             rect(M2, 63, 387, 504, 405), rect(M2, 549, 387, 639, 405),
             rect(M2, 144, 81, 639, 99), rect(M3, 612, 72, 630, 414))
    for x, y in ((162, 45), (486, 45), (162, 90), (621, 90), (486, 396), (621, 396)):
        via(cell, V2, x, y)
    return cell


GAP = 108
COMP = 270
REGISTER_WIDTH = 2 * LATCH + COMP
INPUT_WIDTH = GAP + REGISTER_WIDTH + SIDE


def complement():
    cell = column_base('gpu_vrf8t_dinb', COMP, 229.5, well_start=40.5)
    # Trade one PMOS fin for an NMOS fin, keeping the gate and contacts fixed.
    diffusion(cell, 108, 162, 94.5, 4)
    diffusion(cell, 108, 162, 256.5, 6)
    reach(cell, 108, 135, 135)
    reach(cell, 108, 333, 360)
    reach(cell, 117, 229.5, 234)
    connect(cell, 162, 135, 315, 333)
    cell.add(rect(LIG, 108, 220.5, 147, 238.5),
             rect(M2, 18, 225, 135, 243), rect(M2, 0, 306, 54, 324),
             rect(M2, 144, 306, 180, 324))
    for y in (135, 360):
        cell.add(rect(M2, 0, y - 9, COMP, y + 9))
    for x, y in ((36, 234), (36, 315), (162, 315)):
        via(cell, V2, x, y)
    return cell


def taps(well_end, well_start=54):
    cell = gdstk.Cell(f'gpu_vrf8t_port_tap{well_end}')
    for y in range(0, Y + 1, 27):
        cell.add(rect(FIN, 0, y - 3.5, SIDE, y + 3.5))
    for x in (27, 81, 135):
        cell.add(rect(GATE, x - 10, -8, x + 10, Y + 8))
    for y in (0, Y):
        cell.add(rect(CUT, 0, y - 9, SIDE, y + 9))
    cell.add(rect(NWELL, 0, well_start, SIDE, well_end), rect(PSEL, 0, well_start, 54, well_end),
             rect(NSEL, 0, 0, 54, well_start), rect(NSEL, 0, well_end, 54, Y),
             rect(PSEL, 54, 0, SIDE, well_start), rect(NSEL, 54, well_start, SIDE, well_end),
             rect(PSEL, 54, well_end, SIDE, Y))
    for bottom, level, x in ((94.5, 135, 90), (310.5, 360, 126)):
        diffusion(cell, 108, 108, bottom, 3)
        reach(cell, 108, level, level)
        cell.add(rect(M2, 0, level - 9, SIDE, level + 9))
        via(cell, V2, x, level)
    return cell


def isolation():
    cell = gdstk.Cell('gpu_vrf8t_supply_gap')
    cell.add(rect(NSEL, 0, 0, GAP, Y))
    for y in range(0, Y + 1, 27):
        cell.add(rect(FIN, 0, y - 3.5, GAP, y + 3.5))
    for x in (27, 81):
        cell.add(rect(GATE, x - 10, -8, x + 10, Y + 8))
    for y in (0, Y):
        cell.add(rect(CUT, 0, y - 9, GAP, y + 9))
    return cell


def input_strip(size, latch_cell):
    cell = gdstk.Cell(f'gpu_vrf8t_input_{size}')
    edge = GAP + REGISTER_WIDTH
    # Extend the select implants below the first row of five-fin drivers.
    cell.add(rect(NSEL, GAP + LATCH, -27, edge + 54, 0), rect(PSEL, edge + 54, -27, INPUT_WIDTH, 0))
    # The last six-fin NMOS ends 13.5 nm below the top of the strip.
    cell.add(rect(NSEL, edge - COMP, size * Y, edge, size * Y + 27))
    for device, dx in ((isolation(), 0), (latch_cell, GAP), (latch(drive_bus=True), GAP + LATCH),
                       (complement(), GAP + 2 * LATCH), (taps(229.5, 40.5), edge)):
        ref = gdstk.Reference(device, origin=(dx / 1000, 0))
        ref.repetition = gdstk.Repetition(columns=1, rows=size, spacing=(0, Y / 1000))
        cell.add(ref)
    for x in (edge + 90, edge + 126):
        cell.add(rect(M3, x - 9, -216, x + 9, size * Y + 216))
    for bit in range(size):
        base = bit * Y
        x = edge + 126
        cell.add(rect(V3, x - 9, base + 384, x + 9, base + 408))
        cell.add(rect(M4, 0, base + 384, INPUT_WIDTH, base + 408))
        for x, y, ys in ((GAP + 36, 252, [315]),
                         (GAP + 2 * LATCH + 36, 60 if bit % 2 else 348, [234, 315]),
                         (GAP + 2 * LATCH + 162, 348 if bit % 2 else 60, [315])):
            start, end = (x - 24, INPUT_WIDTH) if y == 252 else (0, x + 24)
            cell.add(rect(M4, start, base + y - 12, end, base + y + 12),
                     rect(M3, x - 9, base + min(y, *ys) - 18, x + 9, base + max(y, *ys) + 18),
                     rect(V3, x - 9, base + y - 12, x + 9, base + y + 12))
            if y == 252:
                via(cell, V2, x, base + 315)
    for track, xs in ((36, (162, LATCH + 486)), (108, (486, LATCH + 162))):
        y = size * Y + track
        cell.add(rect(M4, GAP + xs[0] - 24, y - 12, INPUT_WIDTH, y + 12))
        for dx in xs:
            x = GAP + dx
            cell.add(rect(M3, x - 9, 0, x + 9, y + 18), rect(V3, x - 9, y - 12, x + 9, y + 12))
    return cell


NOR = 540
OUTPUT_WIDTH = NOR + LATCH + SIDE


def collector():
    """Four independent sense inputs, an eight-fin PMOS stack and the positive buffer."""
    cell = gdstk.Cell('gpu_vrf8t_collect')
    for y in range(0, Y + 1, 27):
        cell.add(rect(FIN, 0, y - 3.5, NOR, y + 3.5))
    for x in range(27, NOR, 54):
        cell.add(rect(GATE, x - 10, -8, x + 10, Y + 8))
    for y in (0, Y):
        cell.add(rect(CUT, 0, y - 9, NOR, y + 9))
    cell.add(rect(NWELL, 0, 40.5, NOR, 310.5), rect(PSEL, 0, 40.5, NOR, 310.5),
             rect(NSEL, 0, 0, NOR, 40.5), rect(NSEL, 0, 310.5, NOR, Y))
    for rail in (135, 360):
        cell.add(rect(M2, 36, rail - 9, NOR, rail + 9))
    diffusion(cell, 54, 270, 67.5, 8)
    diffusion(cell, 54, 270, 337.5, 2)
    reach(cell, 54, 135, 135)
    for x in (108, 216):
        reach(cell, x, 360, 360)
    for x in (54, 162):
        reach(cell, x, 360, 225)
    connect(cell, 270, 135, 225, 360)
    for i, (gate, contact, local, track, x) in enumerate(((81, 81, 36, 36, 54), (135, 117, 310.5, 297, 108),
                                                       (189, 189, 36, 36, 180), (243, 225, 310.5, 297, 234))):
        bus = 156 + 48 * i
        cell.add(rect(LIG, min(gate - 15, contact - 9), local - 9, gate + 15, local + 9),
                 rect(M2, min(contact, x) - 18, track - 9, max(contact, x) + 18, track + 9),
                 rect(M3, x - 9, min(track, bus) - 18, x + 9, max(track, bus) + 18),
                 rect(V3, x - 9, bus - 12, x + 9, bus + 12),
                 rect(M4, 0, bus - 12, x + 24, bus + 12))
        reach(cell, contact, local, track)
        via(cell, V2, x, track)

    diffusion(cell, 378, 432, 94.5, 2)
    diffusion(cell, 378, 432, 337.5, 2)
    reach(cell, 378, 135, 135)
    reach(cell, 378, 360, 360)
    cell.add(rect(LIG, 378, 216, 417, 234),
             rect(M2, 36, 216, 405, 234), rect(M2, 414, 306, NOR, 324))
    reach(cell, 387, 225, 225)
    connect(cell, 432, 135, 315, 360)
    return cell


def output_strip(size, latch_cell):
    strip = gdstk.Cell(f'gpu_vrf8t_outputs_{size}')
    edge = NOR + LATCH
    strip.add(rect(NSEL, 0, -27, NOR, 0))
    for device, dx in ((collector(), 0), (latch_cell, NOR), (taps(216), edge)):
        ref = gdstk.Reference(device, origin=(dx / 1000, 0))
        ref.repetition = gdstk.Repetition(columns=1, rows=size, spacing=(0, Y / 1000))
        strip.add(ref)
    for x in (edge + 90, edge + 126, NOR + 162, NOR + 486):
        strip.add(rect(M3, x - 9, 0, x + 9, size * Y + 54))
    for bit in range(size):
        base = bit * Y
        strip.add(rect(M2, edge, base + 306, OUTPUT_WIDTH, base + 324))
        for x, y in ((edge + 90, 108), (edge + 126, 396)):
            strip.add(rect(V3, x - 9, base + y - 12, x + 9, base + y + 12),
                      rect(M4, 0, base + y - 12, OUTPUT_WIDTH, base + y + 12))
    return strip


def datapath(size=64):
    """Connect the input register bank and the four-way output latches."""
    block = gdstk.Cell(f'gpu_vrf8t_{size * BANKS}x{size}_ports')
    array = assemble(size)
    memory = latch()
    height = size * Y
    right = LEFT + BANKS * (size * X + SIDE + WRITE_WIDTH - LEFT)
    block.add(gdstk.Reference(array),
              gdstk.Reference(input_strip(size, memory), origin=(right / 1000, 0)),
              gdstk.Reference(output_strip(size, memory), origin=(LEFT / 1000, 0),
                              rotation=math.pi, x_reflection=True))
    depth = END + DRIVER_DEPTH
    block.add(rect(BOUNDARY, LEFT - OUTPUT_WIDTH, -depth, right + INPUT_WIDTH, height + depth))
    # Join both row control straps to the input-register supply.
    x = right + GAP + REGISTER_WIDTH + 90
    for y in (-180, height + 180):
        block.add(rect(M4, right, y - 12, x + 24, y + 12), rect(V3, x - 9, y - 12, x + 9, y + 12))

    def pin(name, layer, x, y):
        block.add(gdstk.Label(name, (x / 1000, y / 1000), layer=layer, texttype=251))

    for label in array.labels:
        if not label.text.startswith(('DIN', 'SENSE')):
            block.add(label.copy())
    for bit in range(size):
        pin(f'DIN[{bit}]', M4, right + INPUT_WIDTH - 24, bit * Y + 252)
        pin(f'DOUT[{bit}]', M2, LEFT - OUTPUT_WIDTH + 24, bit * Y + 315)
    pin('CLK', M4, right + INPUT_WIDTH - 24, height + 36)
    pin('CLKB', M4, right + INPUT_WIDTH - 24, height + 108)
    pin('CAP', M3, LEFT - NOR - 486, height + 30)
    pin('CAPB', M3, LEFT - NOR - 162, height + 30)
    return block
