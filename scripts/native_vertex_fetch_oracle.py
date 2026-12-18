"""Reference vertex fetch, primitive assembly and MRT pixels for the 4x4 GLES input draws."""
from fractions import Fraction
import struct

INDEX_WIDTHS = {'ubyte': 1, 'ushort': 2, 'uint': 4}
# Native input-v2 format IDs in attribute order. The second group exercises
# both packed conversions, including two-bit alpha and the SNORM minimum.
FORMATS = {
    1: (0, 7, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 24, 5),
    2: (0, 7, 1, 2, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 8),
    4: (0, 7, 1, 2, 5, 6, 3, 4, 20, 21, 14, 15, 12, 13, 24, 5),
}
DIVISORS = (0, 1, 0, 2, 3, 1, 0, 2, 3, 1, 0, 2, 3, 1, 2, 0)
COMPONENTS = (4, 4, 4, 2, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 1)
SIGNED = {2, 4, 6, 9, 11, 13, 15, 17, 19, 21, 23, 24}
NORMALIZED = range(14, 22)
ORDER = (2, 0, 3, 1, 5, 7, 4, 6)


def index_stream(width):
    high = 1 << (8 * width - 1)
    commands = (*ORDER[:4], high - 1, *ORDER[4:])
    return b''.join((high + i).to_bytes(width, 'little') for i in commands)


def layout(slot):
    # Mesa folds the four-byte relative offset into the buffer origin for
    # the first fifteen attributes. The last one retains the full offset.
    return (16, 2047, 2048) if slot == 15 else (8 + 4 * (slot % 4), 0, 32)


def bit_sizes(fmt, slot):
    if 20 <= fmt <= 23:
        return (10, 10, 10, 2)
    bits = (8 if fmt in (5, 6, 8, 9, 14, 15) else
            16 if fmt in (3, 4, 7, 10, 11, 16, 17) else 32)
    return (bits,) * COMPONENTS[slot]


def encode_record(width, slot, record):
    if slot == 0:
        run, corner = divmod(ORDER.index(record), 4)
        left, right = (1, 3/8) if run else (-1, 0)
        xs = (left, right, right, left) if width == 4 else (left, right, left, right)
        return struct.pack('<4f', xs[corner], -1 + (corner // 2) / 2, 0, 1)
    if slot == 1:
        return struct.pack('<4e', 0, record / 2, 2, 3)

    fmt = FORMATS[width][slot]
    signed = fmt in SIGNED
    result = shift = 0
    for c, bits in enumerate(bit_sizes(fmt, slot)):
        if bits == 2:
            magnitude = 1 if signed else record % 4
        else:
            magnitude = 1 + (2 * slot + 5 * record + 3 * c) % 19
        if fmt in NORMALIZED:
            fraction = (Fraction(magnitude, 1 if signed else 3) if bits == 2 else
                        Fraction(1 + (slot + record + c) % 4, 4))
            limit = 1 << (bits - signed)
            magnitude = limit if signed and fraction == 1 else int(fraction * (limit - 1) + Fraction(1, 2))
        if fmt == 24:
            magnitude *= 4096
        negative = (record + c) % 2 if fmt == 24 else signed
        value = -magnitude if negative else magnitude
        result |= (value % (1 << bits)) << shift
        shift += bits
    return result.to_bytes(shift // 8, 'little')


def binding_bytes(width, slot):
    origin, offset, stride = layout(slot)
    count = 1 + 3 // DIVISORS[slot] if DIVISORS[slot] else 8
    records = [encode_record(width, slot, i) for i in range(count)]
    pad = b'\xa5' * (stride - len(records[0]))
    return b'\xa5' * (origin + offset) + pad.join(records)


def attribute(width, buffers, slot, vertex, instance):
    """Decode the actual submitted records and fill missing components before interpolation."""
    origin, offset, stride = layout(slot)
    divisor = DIVISORS[slot]
    start = origin + offset + stride * (instance // divisor if divisor else vertex)
    data = buffers[slot]
    if slot in (0, 1):
        return tuple(map(Fraction, struct.unpack_from('<4e' if slot else '<4f', data, start)))
    fmt = FORMATS[width][slot]
    sizes = bit_sizes(fmt, slot)
    raw = int.from_bytes(data[start:start + sum(sizes) // 8], 'little')
    result = [0, 0, 0, 1]
    for c, bits in enumerate(sizes):
        value = raw & ((1 << bits) - 1)
        raw >>= bits
        signed = fmt in SIGNED
        if signed and value >= 1 << (bits - 1):
            value -= 1 << bits
        if fmt in NORMALIZED:
            value = max(-1, Fraction(value, (1 << (bits - signed)) - 1))
        elif fmt == 24:
            value = Fraction(value, 65536)
        result[c] = value
    return tuple(result)


def triangles(width, indices):
    """Consume restart before signed bias. Reset the strip parity or fan center at each break."""
    run = []
    for i in range(0, len(indices), width):
        raw = int.from_bytes(indices[i:i+width], 'little')
        if raw == (1 << (8 * width)) - 1:
            run.clear()
            continue
        run.append(raw - (1 << (8 * width - 1)))
        if len(run) < 3:
            continue
        if width == 1:
            yield tuple(run)
            run.clear()
        elif width == 2:
            a, b, c = run[-3:]
            yield (a, b, c) if len(run) % 2 else (b, a, c)
        else:
            yield run[0], run[-2], run[-1]


def edge(a, b, p):
    return (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])


def images(width, indices, buffers):
    """Four tightly packed RGBA8 images. All clip W are one, with no sample on an edge."""
    result = [bytearray(64) for _ in range(4)]
    for instance in range(4):
        shift = attribute(width, buffers, 1, 0, instance)
        for ids in triangles(width, indices):
            clip = [attribute(width, buffers, 0, i, instance) for i in ids]
            window = [tuple(2 * (p[k] + shift[k] + 1) for k in (0, 1)) for p in clip]
            area = edge(*window)
            varyings = [(ids[2], instance, *clip[2][2:]), None]
            for slot in range(2, 16):
                values = attribute(width, buffers, slot, ids[2], instance)
                varyings.append(tuple(16 * v for v in values) if slot == 14 else values)
            for y in range(4):
                for x in range(4):
                    center = (Fraction(2*x+1, 2), Fraction(2*y+1, 2))
                    weights = [edge(window[i-2], window[i-1], center) / area for i in range(3)]
                    if min(weights) < 0:
                        continue
                    start = (4*y+x)*4
                    if min(weights) == 0 or any(result[0][start:start+4]):
                        raise ValueError('ambiguous edge or overlapping input triangles')
                    # Only the centroid position varies across this single-sample primitive.
                    xy = [sum(w * p[c] * 16 for p, w in zip(clip, weights, strict=True)) for c in (0, 1)]
                    varyings[1] = (*xy, *shift[2:])
                    for target, rgba in enumerate(result):
                        group = varyings[4*target:4*target+4]
                        scale = 24 if FORMATS[width][4*target] in NORMALIZED else 1
                        for c in range(4):
                            rgba[start+c] = round(96 + scale * sum(v[c] for v in group))
    return tuple(map(bytes, result))
