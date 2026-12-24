"""Recover labeled conductors and transistor channels from the serialized VRF geometry."""
from collections import defaultdict

import gdstk

from layout import (ACTIVE, CUT, FIN, GATE, LIG, LISD, LVT, M1, M2, M3, M4, M5, NSEL, NWELL, PSEL,
                    SDT, SRAMVT, V0, V1, V2, V3, V4, X, Y, box)


def overlap(a, b):
    return min(a[2], b[2]) > max(a[0], b[0]) and min(a[3], b[3]) > max(a[1], b[1])


def boolean(a, b=(), op='or'):
    return gdstk.boolean(a, b, op, precision=0.00025)


def buckets(bounds):
    x0, y0, x1, y1 = bounds
    for x in range(int(x0 // X), int(x1 // X) + 1):
        for y in range(int(y0 // Y), int(y1 // Y) + 1):
            yield x, y


class Geometry:
    """Bucket by bitcell site, then test actual polygon intersections."""
    def __init__(self, tile):
        layers = (GATE, LIG, LISD, SDT, V0, M1, V1, M2, V2, M3, V3, M4, V4, M5)
        self.shapes = {layer: boolean(tile.get_polygons(layer=layer, datatype=0))
                       for layer in (*layers, CUT, ACTIVE, FIN, NSEL, PSEL, NWELL, SRAMVT, LVT)}
        self.shapes[GATE] = boolean(self.shapes[GATE], self.shapes[CUT], 'not')
        self.boxes = {k: [box(p) for p in group] for k, group in self.shapes.items()}
        self.spatial = defaultdict(list)
        for k, group in self.boxes.items():
            for i, bounds in enumerate(group):
                for site in buckets(bounds):
                    self.spatial[k, site].append(i)

        self.parent = {(k, i): (k, i) for k in layers for i in range(len(self.shapes[k]))}
        self.names, self.nets = {}, {}
        self.join(LIG, [GATE, LISD])
        self.join(LISD, [SDT])
        for via, below, above in ((V0, [LIG, LISD], M1), (V1, [M1], M2), (V2, [M2], M3), (V3, [M3], M4), (V4, [M4], M5)):
            self.join(via, below, True)
            self.join(via, [above], True)

    def candidates(self, layer, bounds):
        return {i for site in buckets(bounds) for i in self.spatial.get((layer, site), ())
                if overlap(bounds, self.boxes[layer][i])}

    def root(self, x):
        while self.parent[x] != x:
            self.parent[x] = self.parent[self.parent[x]]
            x = self.parent[x]
        return x

    def join(self, left, right, via=False):
        for i, a in enumerate(self.boxes[left]):
            connected = False
            for other in right:
                for j in self.candidates(other, a):
                    if boolean([self.shapes[left][i]], [self.shapes[other][j]], 'and'):
                        self.parent[self.root((left, i))] = self.root((other, j))
                        connected = True
            if via and not connected:
                raise ValueError(f'Open via {left} at {a}')

    def at_point(self, layer, x, y):
        site = int(x // X), int(y // Y)
        return [i for i in self.spatial.get((layer, site), ()) if self.shapes[layer][i].contain((x / 1000, y / 1000))]

    def node(self, layer, x, y):
        found = self.at_point(layer, x, y)
        if len(found) != 1:
            raise ValueError(f'Expected one conductor at layer {layer}, ({x},{y})')
        return self.root((layer, found[0]))

    def bind(self, point, label):
        if self.names.setdefault(point, label) != label:
            raise ValueError(f'Short from {self.names[point]} to {label}')
        if self.nets.setdefault(label, point) != point:
            raise ValueError(f'Open net {label}')

    def net(self, layer, x, y):
        label = self.names.get(self.node(layer, x, y))
        if label is None:
            raise ValueError(f'Unconnected terminal at ({x},{y})')
        return label

    def channels(self):
        for channel in boolean(self.shapes[ACTIVE], self.shapes[GATE], 'and'):
            bounds = box(channel)
            x0, y0, x1, y1 = bounds
            x, y = (x0 + x1) / 2, (y0 + y1) / 2

            def intersect(layer):
                local = [self.shapes[layer][i] for i in self.candidates(layer, bounds)]
                return boolean([channel], local, 'and')

            kind, = [name for select, name in ((NSEL, 'nmos'), (PSEL, 'pmos')) if intersect(select)]
            if bool(self.at_point(NWELL, x, y)) != (kind == 'pmos'):
                raise ValueError(f'Wrong well at ({x},{y})')
            yield x, y, kind, len(intersect(FIN))

    def routes(self):
        for layer in (M2, M3, M4, M5):
            for i, bounds in enumerate(self.boxes[layer]):
                label = self.names.get(self.root((layer, i)))
                if label is not None:
                    yield label, layer, bounds
