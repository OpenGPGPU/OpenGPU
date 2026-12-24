"""Grouped final decode and wordline drivers for a column-terminated 8T bank."""
import gdstk

from column_io import LEFT, WRITE_WIDTH, diffusion, reach, via
from layout import (ACTIVE, BOUNDARY, CUT, END, FIN, GATE, LIG, LISD, M1, M2, M3, M4,
                    NSEL, NWELL, PSEL, SDT, SIDE, V0, V2, V3, X, Y, rect)

GROUP_ROWS = 8
GROUP_WIDTH = GROUP_ROWS * X
DRIVER_HEIGHT = 540
DRIVER_DEPTH = GROUP_ROWS * DRIVER_HEIGHT


def driver(port):
    """One NAND4 and a four-finger inverter. All coordinates in nm."""
    cell = gdstk.Cell(f'gpu_vrf8t_{port}driver')
    # The series NMOS chain runs EN, A, B, C from the common drain to VSS.
    diffusion(cell, 54, 270, 94.5, 3)
    diffusion(cell, 54, 270, 256.5, 8)
    for x, y, route in ((81, 45, 45), (135, 504, 504), (189, 45, 45), (243, 504, 465)):
        cell.add(rect(LIG, x - 15, y - 9, x + 15, y + 9))
        reach(cell, x, y, route)
    for x in (108, 216):
        reach(cell, x, 135, 135)
    reach(cell, 270, 405, 405)
    for x in (54, 162, 270):
        reach(cell, x, 135, 234)
    via(cell, V0, 54, 333)
    cell.add(rect(M1, 45, 234, 63, 342), rect(M2, 36, 225, 504, 243))

    # Both ports occupy the same pitch. The write inverter uses five fins
    # per finger to drive both access gates. The read stack needs three.
    fins = 3 if port == 'r' else 5
    diffusion(cell, 378, 594, 94.5 if port == 'r' else 67.5, fins)
    diffusion(cell, 378, 594, 283.5, fins)
    cell.add(rect(LIG, 390, 225, 582, 243))
    reach(cell, 486, 234, 234)
    for x in (378, 486, 594):
        reach(cell, x, 135, 135)
        reach(cell, x, 333, 405)
    for x in (432, 540):
        reach(cell, x, 135, 315)
        via(cell, V0, x, 333)
        cell.add(rect(M1, x - 9, 315, x + 9, 342))
    return cell


def supply(cell, width):
    """Continue both substrate trunks. Land the separate control rail on M3."""
    for side, edge in ((-1, 0), (1, width)):
        for dx, start in ((90, 54), (126, -14)):
            x = edge + side * dx
            cell.add(rect(M3, x - 9, start, x + 9, DRIVER_DEPTH - 36))
        for k in range(GROUP_ROWS):
            base = k * DRIVER_HEIGHT
            x = edge + side * 108
            for level, dx, bottom in ((135, 90, 94.5), (405, 126, 364.5)):
                lo = base + bottom
                cell.add(rect(ACTIVE, x - 8, lo, x + 8, lo + 81),
                         rect(SDT, x - 12, lo, x + 12, lo + 81),
                         rect(LISD, x - 12, lo, x + 12, lo + 81))
                reach(cell, x, base + level, base + level)
                via(cell, V2, edge + side * dx, base + level)

    for y in range(0, DRIVER_DEPTH + 1, 27):
        cell.add(rect(FIN, -SIDE, y - 3.5, width + SIDE, y + 3.5))
    for x in range(-SIDE + 27, width + SIDE, 54):
        cell.add(rect(GATE, x - 10, -END, x + 10, DRIVER_DEPTH + 8))
    for y in range(0, DRIVER_DEPTH + 1, DRIVER_HEIGHT):
        cell.add(rect(CUT, -SIDE, y - 9, width + SIDE, y + 9))
    for base in range(0, DRIVER_DEPTH, DRIVER_HEIGHT):
        cell.add(rect(NWELL, -SIDE, base + 40.5, width + SIDE, base + 229.5))
        for low, high, region, tap in ((0, 40.5, NSEL, PSEL), (40.5, 229.5, PSEL, NSEL),
                                        (229.5, DRIVER_HEIGHT, NSEL, PSEL)):
            cell.add(rect(region, -54, base + low, width + 54, base + high),
                     rect(tap, -SIDE, base + low, -54, base + high),
                     rect(tap, width + 54, base + low, width + SIDE, base + high))
        for y in (base + 135, base + 405):
            cell.add(rect(M2, -SIDE, y - 9, width + SIDE, y + 9))


def bus_y(code):
    # Keep every M4 crossing within the span of its local M3 risers.
    # Offset from END so both mirrored M4 edges land on the 24 nm grid.
    tracks = (66, 88, 111, 133, 33, 122, 39, 127, 94, 98, 102, 106, 81)
    return 6 + 24 * tracks[code]


def place_drivers(port, size):
    """Use one M3 riser per shared input in each eight-row group."""
    width = size * X
    bank = gdstk.Cell(f'gpu_vrf8t_{size}_{port}decode')
    supply(bank, width)
    gates = driver(port)
    read = port == 'r'
    # Leave every mirrored wordline position clear for the direct M3 drop.
    a_tracks, b_tracks = ((38, 180, 218, 256), (398, 454)) if read else ((90, 132, 216, 310), (348, 432))
    buses = {}
    for group in range(size // GROUP_ROWS):
        origin = group * GROUP_WIDTH
        ref = gdstk.Reference(gates, origin=(origin / 1000, 0))
        ref.repetition = gdstk.Repetition(columns=1, rows=GROUP_ROWS, spacing=(0, DRIVER_HEIGHT / 1000))
        bank.add(ref)
        inputs = {}
        for index in range(GROUP_ROWS):
            row, base = group * GROUP_ROWS + index, index * DRIVER_HEIGHT
            wl = 78 if read else 42
            x = row * X + (X - wl if row % 2 else wl)
            y = base + 315
            bank.add(rect(M2, min(x, origin + 432) - 18, y - 9, max(x, origin + 540) + 18, y + 9),
                     rect(M3, x - 9, -12, x + 9, y + 18))
            via(bank, V2, x, y)
            for code, dx, gate, dy in ((12, 0, 81, 45), (row % 4, a_tracks[index % 4], 135, 504),
                                        (4 + (row // 4) % 4, b_tracks[index // 4], 189, 45),
                                        (8 + row // 16, 648, 243, 465)):
                tx, gx, y = origin + dx, origin + gate, base + dy
                bank.add(rect(M2, min(tx, gx) - 18, y - 9, max(tx, gx) + 18, y + 9))
                via(bank, V2, tx, y)
                inputs.setdefault((code, tx), []).append(y)
        for (code, x), levels in inputs.items():
            y = bus_y(code)
            bank.add(rect(M3, x - 9, min(*levels, y) - 18, x + 9, max(*levels, y) + 18),
                     rect(V3, x - 9, y - 12, x + 9, y + 12))
            buses.setdefault(code, []).append(x)

    pins = []
    for code, taps in buses.items():
        y = bus_y(code)
        name = f'{port.upper()}PULSE' if code == 12 else f'{port.upper()}PRE[{code}]'
        if min(taps) < width - max(taps):
            lo, hi, pin = LEFT, max(taps) + 24, LEFT + 36
        else:
            lo, hi = min(taps) - 24, width + SIDE + WRITE_WIDTH
            pin = hi - 36
        bank.add(rect(M4, lo, y - 12, hi, y + 12))
        pins.append((name, M4, pin, y))
    for x in (-90, width + 90):
        pins.append(('vctrl!', M3, x, DRIVER_DEPTH - 60))
    return bank, pins


def attach_rows(block, size):
    """Connect decoded read and write wordlines at opposite edges of the core."""
    if size % GROUP_ROWS or size < GROUP_ROWS or size > 64:
        raise ValueError('Expected complete groups of eight rows')
    block.name = f'gpu_vrf8t_{size}x{size}_decoded'
    for label in block.labels:
        if label.text.startswith(('RWL[', 'WWL[')):
            block.remove(label)
    for boundary in block.polygons:
        if boundary.layer == BOUNDARY:
            block.remove(boundary)
    block.add(rect(BOUNDARY, LEFT, -END - DRIVER_DEPTH, size * X + SIDE + WRITE_WIDTH, size * Y + END + DRIVER_DEPTH))
    for port, edge, direction in (('r', size * Y + END, 1), ('w', -END, -1)):
        bank, pins = place_drivers(port, size)
        block.add(gdstk.Reference(bank, origin=(0, edge / 1000), x_reflection=direction < 0))
        for name, layer, x, y in pins:
            block.add(gdstk.Label(name, (x / 1000, (edge + direction * y) / 1000), layer=layer, texttype=251))
    return block
