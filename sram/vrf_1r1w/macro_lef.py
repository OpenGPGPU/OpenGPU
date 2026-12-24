"""Write a zero-origin LEF routing abstract of the verified single-clock VRF GDS."""

import argparse
import math
from collections import Counter, defaultdict
from pathlib import Path

import gdstk

from check_banks import point
from check_macro import verify_macro
from extract_layout import boolean
from layout import M1, M2, M3, M4, M5, box, rect

METALS = {M1: 'M1', M2: 'M2', M3: 'M3', M4: 'M4', M5: 'M5'}
RIM = 216  # nm of the actual conductor available to a router at each pin
SUPPLIES = {'vdd!': 'POWER', 'vctrl!': 'POWER', 'vss!': 'GROUND'}


def edges(top):
    """Block the interior. Preserve the actual routing metal at the pin edges."""
    x0, y0, width, height = box(top)
    if x0 or y0:
        raise ValueError('Expected the GDS lower left at (0, 0)')
    full = (0, 0, width, height)
    left = (0, 0, RIM, height)
    right = (width - RIM, 0, width, height)
    bottom = (0, 0, width, RIM)
    upper = (0, height - RIM, width, height)
    # Allow off-track DOUT and DIN contacts to escape on M3 and M5.
    strips = {M2: [left], M3: [left], M4: [left, right], M5: [bottom, upper, right]}
    obs = {
        M1: [full],
        M2: [(RIM, 0, width, height)],
        M3: [(RIM, 0, width, height)],
        M4: [(RIM, 0, width - RIM, height)],
        M5: [],
    }
    # Leave a 24 nm margin on either side of each M5 supply stripe. Preserve
    # all metal in those openings, just as at the signal edges.
    start = 0
    for x in sorted(point(p)[0] for p in top.labels if p.layer == M5 and p.text in SUPPLIES):
        if x - 36 <= start or x + 36 >= width - RIM:
            raise ValueError('Overlapping supply access windows')
        obs[M5].append((start, RIM, x - 36, height - RIM))
        strips[M5].append((x - 36, RIM, x + 36, height - RIM))
        start = x + 36
    obs[M5].append((start, RIM, width - RIM, height - RIM))
    pins = defaultdict(list)
    for layer, windows in strips.items():
        rim = [rect(layer, *window) for window in windows]
        metal = boolean(top.get_polygons(layer=layer, datatype=0), rim, 'and')
        labels = [p for p in top.labels if p.layer == layer]
        for shape in metal:
            a, b, c, d = box(shape)
            if abs(shape.area() * 1e6 - (c - a) * (d - b)) > 1e-3:
                raise ValueError('Nonrectangular edge metal')
            names = [p.text for p in labels if shape.contain(p.origin)]
            if not names:
                # Round obstruction edges outward to the 1 nm LEF grid.
                obs[layer].append((math.floor(a), math.floor(b), math.ceil(c), math.ceil(d)))
                continue
            (name,) = names
            if any(v % 1 for v in (a, b, c, d)):
                raise ValueError(f'Off-grid pin {name}')
            dims = {M2: (RIM, 18), M4: (RIM, 24), M5: (24, RIM)}
            if name in SUPPLIES:
                dims[M5] = (24, 28056)
            if (c - a, d - b) != dims[layer]:
                raise ValueError(f'Insufficient pin metal for {name}')
            pins[name].append((layer, (a, b, c, d)))
    if Counter(p.text for p in top.labels) != Counter({k: len(v) for k, v in pins.items()}):
        raise ValueError('Missing or duplicate edge contacts')
    return pins, obs


def attributes(name):
    if name in SUPPLIES:
        return 'INOUT', SUPPLIES[name]
    if name == 'CLK':
        return 'INPUT', 'CLOCK'
    return ('OUTPUT' if name.startswith('DOUT[') else 'INPUT'), 'SIGNAL'


def rectangles(shapes):
    layer = None
    for metal, bounds in sorted(shapes):
        if layer != metal:
            yield f'LAYER {METALS[metal]} ;'
            layer = metal
        yield 'RECT ' + ' '.join(f'{v / 1000:.3f}' for v in bounds) + ' ;'


def abstract(top):
    pins, obs = edges(top)
    _, _, width, height = box(top)
    yield 'VERSION 5.8 ;'
    yield 'BUSBITCHARS "[]" ;'
    yield 'DIVIDERCHAR "/" ;'
    yield f'MACRO {top.name}'
    yield '  CLASS BLOCK ;'
    yield '  ORIGIN 0 0 ;'
    yield f'  FOREIGN {top.name} 0 0 ;'
    yield f'  SIZE {width / 1000:.3f} BY {height / 1000:.3f} ;'
    for name, shapes in sorted(pins.items()):
        direction, use = attributes(name)
        yield f'  PIN {name}'
        yield f'    DIRECTION {direction} ;'
        yield f'    USE {use} ;'
        yield '    PORT'
        for line in rectangles(shapes):
            yield '      ' + line
        yield '    END'
        yield f'  END {name}'
    yield '  OBS'
    for line in rectangles((layer, b) for layer, rects in obs.items() for b in rects):
        yield '    ' + line
    yield '  END'
    yield f'END {top.name}'
    yield 'END LIBRARY'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('gds', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists() or args.output.is_symlink():
        parser.error('Output already exists')
    lib = gdstk.read_gds(args.gds)
    if lib.unit != 1e-6:
        raise ValueError('Expected GDS in microns')
    (top,) = lib.top_level()
    verify_macro(top)
    text = '\n'.join(abstract(top)) + '\n'
    with args.output.open('x') as outfile:
        outfile.write(text)


if __name__ == '__main__':
    main()
