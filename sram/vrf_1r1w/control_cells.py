"""Control logic at the 432 nm register pitch. All inputs and outputs land on M2."""

from functools import lru_cache

import gdstk

from column_io import diffusion, reach, via
from datapath import LATCH, connect, latch
from layout import CUT, FIN, GATE, LIG, LVT, M2, NSEL, NWELL, PSEL, V2, Y, rect


def base(name, width):
    cell = gdstk.Cell('gpu_vrf_' + name)
    for y in range(0, Y + 1, 27):
        cell.add(rect(FIN, 0, y - 3.5, width, y + 3.5))
    for x in range(27, width, 54):
        cell.add(rect(GATE, x - 10, -8, x + 10, Y + 8))
    for y in (0, Y):
        cell.add(rect(CUT, 0, y - 9, width, y + 9))
    cell.add(
        rect(NWELL, 0, 40.5, width, 229.5),
        rect(PSEL, 0, 40.5, width, 229.5),
        rect(NSEL, 0, 0, width, 40.5),
        rect(NSEL, 0, 229.5, width, Y),
    )
    for y in (135, 360):
        cell.add(rect(M2, 0, y - 9, width, y + 9))
    return cell


def inverter(f, *, pulse=None):
    # Use the same size for every parallel finger on the common gate.
    if pulse:
        # Keep the original twelve-finger footprint and M2 output position.
        fingers, fins = {'read_pulse_inv': (5, 5), 'write_pulse_inv': (8, 3)}[pulse]
        width = 15 * 54
    else:
        fins = next(n for n in (4, 5, 3, 2) if f % n == 0)
        fingers = f // fins
        width = (fingers + 3) * 54
    cell = base(pulse or f'inv{f}', width)
    if pulse == 'write_pulse_inv':
        cell.add(rect(LVT, 0, 0, width, Y))
    last = 54 * (1 + fingers)
    diffusion(cell, 54, last, 67.5 if fins == 5 else 94.5, fins)
    pull_down = 4 if pulse == 'read_pulse_inv' else fins
    diffusion(cell, 54, last, 256.5 if pull_down == 5 else 283.5, pull_down)
    for x in range(54, last + 1, 54):
        if x % 108:
            reach(cell, x, 135, 135)
            reach(cell, x, 315, 360)
        else:
            connect(cell, x, 135, 315, 315)
    cell.add(
        rect(LIG, 54, 220.5, last - 12, 238.5),
        rect(M2, 18, 220.5, 81, 238.5),
        rect(M2, 90, 306, width - 36, 324),
    )
    reach(cell, 63, 229.5, 229.5)
    return cell, width, [(36, 229.5), (width - 54, 315)]


def two_input(f, nor=False):
    # Mirrored pairs share output and pull-down diffusions.
    # Odd strengths require one-fin pull-ups to preserve the total.
    unit = 1 if f % 2 else 2
    pairs = 1 if nor else f // unit
    width = 108 * pairs + 162
    cell = base('nor' if nor else f'nand{f}', width)
    last = pairs * 108 + 54
    diffusion(cell, 54, last, 121.5 if unit == 1 else 94.5, 4 if nor else unit)
    diffusion(cell, 54, last, 283.5 if nor or unit == 1 else 256.5, 2 if nor else 2 * unit)
    for j in range(pairs):
        offset = 108 * j
        if nor:
            reach(cell, 108, 315, 360)
            reach(cell, 162, 135, 135)
            reach(cell, 162, 315, 225)
        else:
            reach(cell, offset + 108, 135, 135)
            if pairs > 1:
                reach(cell, offset + 108, 315, 270)
        # A enters from below. B enters from above, beside the series node.
        a, b = (135, 81) if j % 2 else (81, 135)
        gate = offset + a
        cell.add(rect(LIG, gate - 15, 36, gate + 15, 54))
        reach(cell, gate, 45, 45)
        gate = offset + b
        pad = gate + (18 if nor or j % 2 else -18)
        cell.add(rect(LIG, min(gate - 15, pad - 9), 387, max(gate + 15, pad + 9), 405))
        reach(cell, pad, 396, 396)
        if j:
            # Adjacent mirrored fingers drive the same input.
            y = 396 if j % 2 else 45
            cell.add(rect(LIG, offset + 27, y - 9, offset + 81, y + 9))
    for j in range(pairs if nor else pairs + 1):
        x = 54 + j * 108
        if j % 2:
            reach(cell, x, 135, 225)
            reach(cell, x, 315, 360)
        else:
            connect(cell, x, 135, 225, 315)
    if pairs > 1:
        cell.add(rect(M2, 90, 261, pairs * 108 + 18, 279))
    cell.add(
        rect(M2, 36, 36, last - 9, 54), rect(M2, 90, 387, last + 9, 405), rect(M2, 36, 216, width - 36, 234)
    )
    return cell, width, [(54, 45), (108, 396), (width - 54, 225)]


@lru_cache(maxsize=None)
def logic(kind, f):
    if kind == 'inv':
        return inverter(f)
    if kind in ('read_pulse_inv', 'write_pulse_inv'):
        return inverter(f, pulse=kind)
    if kind == 'delay_inv':
        cell, width, pins = inverter(f)
        cell.name = f'gpu_vrf_delay_inv{f}'
        cell.add(rect(LVT, 0, 0, width, Y))
        return cell, width, pins
    if kind in ('nand2', 'nor'):
        return two_input(f, kind == 'nor')
    if kind == 'latch':
        memory = latch()
        memory.name = 'gpu_vrf_ctl_latch'
        return memory, LATCH, [(36, 315), (486, 45), (162, 45), (540, 315)]
    if kind == 'fill':
        return base(f'fill{f}', f), f, []
    raise ValueError(kind)


def body():
    cell = base('ctrl_tap', 162)
    for p in cell.polygons:
        if p.layer in (NSEL, PSEL):
            cell.remove(p)
    for lo, hi, region, tap in ((0, 40.5, NSEL, PSEL), (40.5, 229.5, PSEL, NSEL), (229.5, Y, NSEL, PSEL)):
        cell.add(rect(region, 0, lo, 54, hi), rect(tap, 54, lo, 162, hi))
    for bottom, level, x in ((94.5, 135, 90), (310.5, 360, 126)):
        diffusion(cell, 108, 108, bottom, 3)
        reach(cell, 108, level, level)
        via(cell, V2, x, level)
    return cell
