"""Pitch-matched precharge, sense and differential write circuits for a tapped 8T core."""
import gdstk

from layout import (ACTIVE, BOUNDARY, CUT, END, FIN, GATE, LIG, LISD, M1, M2, M3,
                    NSEL, NWELL, PSEL, SDT, SIDE, V0, V1, V2, X, Y, rect)

READ_WIDTH = 432
LEFT = -SIDE - READ_WIDTH
NAND_WIDTH = 324
WRITE_WIDTH = 2 * NAND_WIDTH


def column_base(name, width, well_end, *, well_start=54):
    cell = gdstk.Cell(name)
    # RVT region outside the SRAM marker. Continue the cell well to the
    # existing edge tap and use the same fin and gate grids.
    cell.add(rect(NWELL, 0, well_start, width, well_end), rect(PSEL, 0, well_start, width, well_end),
             rect(NSEL, 0, 0, width, well_start), rect(NSEL, 0, well_end, width, Y))
    for y in range(0, Y + 1, 27):
        cell.add(rect(FIN, 0, y - 3.5, width, y + 3.5))
    for x in range(27, width, 54):
        cell.add(rect(GATE, x - 10, -8, x + 10, Y + 8))
    for y in (0, Y):
        cell.add(rect(CUT, 0, y - 9, width, y + 9))
    return cell


def diffusion(cell, first, last, bottom, fins):
    top = bottom + 27 * fins
    cell.add(rect(ACTIVE, first - 8, bottom, last + 8, top))
    for x in range(first, last + 1, 54):
        for layer in (SDT, LISD):
            cell.add(rect(layer, x - 12, bottom, x + 12, top))


def via(cell, layer, x, y):
    cell.add(rect(layer, x - 9, y - 9, x + 9, y + 9))


def reach(cell, x, local, track):
    via(cell, V0, x, local)
    via(cell, V1, x, track)
    cell.add(rect(M1, x - 9, min(local - 9, track - 19), x + 9, max(local + 9, track + 19)))


def read_column():
    cell = column_base('gpu_vrf8t_read', READ_WIDTH, 229.5)

    # Three four-fin PMOS fingers drive SENSE and two precharge RBL.
    # The single NMOS sense device discharges the bus during precharge.
    diffusion(cell, 54, 324, 94.5, 4)
    diffusion(cell, 54, 108, 283.5, 2)

    # The inverter drains connect on M1. Sense leaves on the left.
    reach(cell, 54, 108, 270)
    via(cell, V0, 54, 315)
    reach(cell, 162, 108, 270)
    cell.add(rect(M1, 45, 270, 63, 324), rect(M2, 0, 261, 180, 279))
    for x in (108, 216, 324):
        reach(cell, x, 135, 135)
    reach(cell, 108, 315, 360)
    for rail in (135, 360):
        cell.add(rect(M2, 90, rail - 9, READ_WIDTH, rail + 9))

    # The two precharge fingers share a drain. The M3 crossing at
    # x=162 has no via to the M2 sense bus.
    cell.add(rect(LIG, 69, 220.5, 201, 238.5), rect(M2, 90, 216, 286, 234),
             rect(M3, 153, 210, 171, 411), rect(M2, 146, 387, READ_WIDTH, 405))
    # Clear the taller PMOS diffusion and keep the RBL track on M2.
    reach(cell, 99, 229.5, 225)
    reach(cell, 270, 108, 225)
    for y in (225, 396):
        via(cell, V2, 162, y)
    # A shared bank select holds the precharge devices off during evaluation.
    cell.add(rect(LIG, 232, 36, 308, 54), rect(M2, 192, 36, 288, 54))
    reach(cell, 270, 45, 45)
    via(cell, V2, 216, 45)
    return cell


def write_column():
    cell = column_base('gpu_vrf8t_write', WRITE_WIDTH, 202.5)
    # WBLB = NAND(DIN, WE), WBL = NAND(DINB, WE). Each NAND uses
    # mirrored A B B A fingers, three fins above and six fins below.
    for offset, output in ((0, 83.5), (NAND_WIDTH, 186.5)):
        diffusion(cell, offset + 54, offset + 270, 94.5, 3)
        diffusion(cell, offset + 54, offset + 270, 229.5, 6)
        for x in (offset + 54, offset + 270):
            reach(cell, x, 135, output)
            via(cell, V0, x, 315)
            cell.add(rect(M1, x - 9, 135, x + 9, 324))
        reach(cell, offset + 162, 135, output)
        reach(cell, offset + 162, 360, 360)
        # Connect both series midpoints, keeping them private to each NAND.
        for x in (offset + 108, offset + 216):
            reach(cell, x, 135, 135)
            reach(cell, x, 315, 315)
        cell.add(rect(M2, offset + 90, 306, offset + 232, 324),
                 rect(M2, 0, output - 9, offset + 286, output + 9))
        cell.add(rect(LIG, offset + 70, 36, offset + 108, 54),
                 rect(LIG, offset + 216, 36, offset + 254, 54),
                 rect(LIG, offset + 110, 193.5, offset + 200, 211.5))
        for x in (offset + 99, offset + 225):
            reach(cell, x, 45, 45)
        reach(cell, offset + 121.5, 202.5, 245)
    cell.add(rect(M2, 0, 126, NAND_WIDTH + 232, 144),
             rect(M2, 0, 351, NAND_WIDTH + 180, 369),
             rect(M2, 105, 236, NAND_WIDTH + 138, 254),
             rect(M2, 83, 36, 304, 54), rect(M2, NAND_WIDTH + 83, 36, WRITE_WIDTH, 54),
             rect(M3, 279, 30, 297, 411), rect(M2, 272, 387, WRITE_WIDTH, 405))
    for y in (45, 396):
        via(cell, V2, 288, y)
    via(cell, V2, NAND_WIDTH, 245)
    return cell


def install(block, column, size, origin, width, name, trunk, pins):
    height = size * Y
    for flip in (False, True):
        ref = gdstk.Reference(column, origin=(origin / 1000, 2 * Y / 1000 if flip else 0),
                              x_reflection=flip)
        ref.repetition = gdstk.Repetition(columns=1, rows=size // 2, spacing=(0, 2 * Y / 1000))
        block.add(ref)
    cx = origin + trunk
    block.add(rect(M3, cx - 9, -40, cx + 9, height + 40),
              gdstk.Label(name, (cx / 1000, 0), layer=M3, texttype=251))
    for bit in range(size):
        for signal, dx, dy in pins:
            y = bit * Y + (Y - dy if bit % 2 else dy)
            block.add(gdstk.Label(f'{signal}[{bit}]', ((origin + dx) / 1000, y / 1000), layer=M2, texttype=251))
    for y, sign in ((0, -1), (height, 1)):
        lo, hi = sorted((y, y + sign * END))
        block.add(rect(NSEL, origin, lo, origin + width, hi))
        for offset in (27, 54):
            cy = y + sign * offset
            block.add(rect(FIN, origin, cy - 3.5, origin + width, cy + 3.5))


def attach_columns(block, size):
    """Replace raw bitline pins with sense, data and shared controls."""
    right = size * X + SIDE
    block.name = f'gpu_vrf8t_{size}x{size}_columns'
    for label in list(block.labels):
        if label.text.startswith(('RBL[', 'WBL[', 'WBLB[')):
            block.remove(label)
    for boundary in list(block.polygons):
        if boundary.layer == BOUNDARY:
            block.remove(boundary)
    block.add(rect(BOUNDARY, LEFT, -END, right + WRITE_WIDTH, size * Y + END))
    install(block, read_column(), size, LEFT, READ_WIDTH, 'EVAL', 216, [('SENSE', 20, 270)])
    install(block, write_column(), size, right, WRITE_WIDTH, 'WE', NAND_WIDTH,
            [('DIN', WRITE_WIDTH - 20, 396), ('DINB', WRITE_WIDTH - 20, 45)])
    return block
