"""Independent sample images/GNY2 and exact original physical byte guards.

This checks the fixed point and interpolation triangle recipes. It
never interprets shader instructions. A supplied OGNSF packet is byte-bound to
private RX; its original ESSL compilation provenance is a separate obligation.
"""
from fractions import Fraction
import json
from pathlib import Path
import re
import struct

import native_vertex_fetch_oracle as fetch
from compute_owner_cases import NORMALIZED_PACKING_FORMATS
from compute_owner_oracle import SparseMemory, bitfield_results
from compute_owner_protocol import required_flags, uint
from native_sample_owner_protocol import profile_bytes
from owner_resource_contract import (SAMPLE_PROFILE, SAMPLE_COVERAGE_PROFILE, SAMPLE_INTERPOLATION_PROFILE,
                                     SAMPLE_RASTER_MASK_PROFILE, SAMPLE_PIXEL_MASK_PROFILE, SAMPLE_JOINT_GEOMETRY_PROFILE)

ROOT = Path(__file__).resolve().parents[1]
ALPHA_COVERAGE_CASE = 'alpha-to-coverage'
ALPHA_COVERAGE_TILES_CASE = 'alpha-to-coverage-tiles'
INTERPOLATION_CASE = 'explicit-interpolation'
FUSED_ROUNDING_CASE = 'fused-rounding'
GALLIUM_SAMPLE_IDENTITY = (1, 1, 1)
COLOR_RESOLVE_BYTES = (1, 2, 3, 4, 2, 2, 2, 4, 4, 1, 1, 2, 2, 4, 4, 2, 2, 4, 4, 8, 8,
                       4, 4, 8, 8, 16, 16, 4, 2, 4, 4, 8, 6, 12, 8, 16)
GALLIUM_RESOLVE_CASES = {
    # Attachment slot, native format, samples and bytes per sample.
    **{f'color-{fmt}': (0, fmt, 4, size) for fmt, size in enumerate(COLOR_RESOLVE_BYTES)},
    'color-3-reuse': (0, 3, 4, 4),
    'rgba8': (0, 3, 4, 4),
    'rgba8-srgb': (0, 8, 4, 4),
    'r8-sample0': (0, 10, 4, 1),
    'rg8-sample0': (0, 12, 4, 2),
    'rgb8-sample0': (0, 2, 4, 3),
    'rgb16f-sample0': (0, 32, 4, 6),
    'rgb32f-sample0': (0, 33, 4, 12),
    'rgba8-srgb-sample0': (0, 22, 4, 4),
    'rgba16f-sample0': (0, 24, 2, 8),
    'rgba32f': (0, 35, 2, 16),
    'rgba32f-sample0': (0, 26, 2, 16),
    'd24s8': (4, 4, 4, 4),
    's8': (5, 6, 4, 1),
    'd16': (4, 1, 4, 2),
    'd24': (4, 2, 2, 4),
    'd32f': (4, 3, 2, 4),
    'd32fs8': (4, 5, 4, 8),
}
RGB_COLUMN_RESOLVES = ('rgb8-sample0', 'rgb16f-sample0', 'rgb32f-sample0')
SHADER_CASES = {
    'sample': (7, 1, 0, 0), 'mask-depth': (7, 1, 1, 1),
    'mask-depth-keep': (7, 1, 1, 1), 'mrt': (3, 15, 0, 0),
    'varying': (18, 8, 0, 0), 'signedness': (5, 1, 0, 0),
    'truncation': (3, 1, 0, 0), 'sample-qualifier': (84, 1, 0, 0),
    ALPHA_COVERAGE_CASE: (7, 3, 1, 1), INTERPOLATION_CASE: (19, 1, 0, 0),
}
CASES = SHADER_CASES | {
    ALPHA_COVERAGE_TILES_CASE: SHADER_CASES[ALPHA_COVERAGE_CASE],
    FUSED_ROUNDING_CASE: (16, 1, 0, 0),
}


def sample_vertex_words(case):
    return {INTERPOLATION_CASE: 428, FUSED_ROUNDING_CASE: 422}.get(case, 420)


def case_owner_profile(case):
    return {ALPHA_COVERAGE_CASE: SAMPLE_COVERAGE_PROFILE,
            INTERPOLATION_CASE: SAMPLE_INTERPOLATION_PROFILE,
            FUSED_ROUNDING_CASE: SAMPLE_RASTER_MASK_PROFILE,
            ALPHA_COVERAGE_TILES_CASE: SAMPLE_INTERPOLATION_PROFILE}.get(case, SAMPLE_PROFILE)


def sample_frame(case):
    return (25, 1, 4) if case == ALPHA_COVERAGE_TILES_CASE else (4, 4, 1)


def require(value, message):
    if not value:
        raise ValueError(message)


def program(data, case):
    require(case in CASES and type(data) is bytes and len(data) >= 68 and
            data[:8] == b'OGNSF001', 'invalid fixed sample program')
    meta = struct.unpack_from('<15I', data, 8)
    require(meta[:5] == (1, 6, 75, 512, 93 * 512) and
            meta[5:9] == CASES[case] and meta[9:14] == (1, 0, 128, 16, 4) and
            0 < meta[14] <= 512 and len(data) == 68 + meta[14] * 4,
            'wrong sample case ABI/capacity/metadata')
    return meta, data[68:]


def capture(data, observed_profile, *, owner_profile=SAMPLE_PROFILE):
    require(type(data) is bytes and data[:8] == b'OGCAP002', 'wrong sample capture magic')
    cursor = 8

    def take(fmt):
        nonlocal cursor
        size = struct.calcsize('<' + fmt)
        require(cursor + size <= len(data), 'truncated sample capture')
        result = struct.unpack_from('<' + fmt, data, cursor)
        cursor += size
        return result

    def section(fmt, maximum):
        count, = take('I')
        require(count <= maximum, 'oversized capture section')
        return [take(fmt) for _ in range(count)]

    budget, hold, identity = take('QII')
    require(0 < budget <= 1000000000 and 8 <= hold <= 4096 and 0 < identity < 256,
            'invalid capture command identity/budget')
    discovery = section('II', 256)
    # Reuse the exact public Python profile contract, not a second permissive
    # table. C++ SampleCapture independently validates the complete enqueue.
    wire = profile_bytes(observed_profile, owner_profile=owner_profile)
    expected = [struct.unpack_from('<II', wire, 12 + i * 8) for i in range(112)]
    expected += [struct.unpack_from('<II', wire, 912 + i * 8) for i in range(5)]
    require(discovery == expected, 'capture/profile discovery mismatch')
    writable = section('QQ', 4096)
    trace = section('IIII', 65536)
    checks = section('III', 256)
    finish = section('II', 256)
    require(cursor == len(data) and len(checks) == 13 and not finish,
            'noncanonical active capture tail')
    registers = {}
    for kind, address, value, mask in trace:
        if kind == 1:
            registers[address] = value
    require(registers.get(0xc4) == identity and registers.get(0xc8) == 7 and
            registers.get(0x11c) == 1, 'capture did not enqueue its native command')
    return identity, registers, writable


class AddressSpace:
    """Walk actual original Sv32 leaves and cross-check published owner maps."""
    def __init__(self, memory, description, satp):
        self.memory = memory
        require(satp >> 31 == 1 and satp >> 22 & 511, 'sample owner requires Sv32/nonzero ASID')
        self.root = (satp & 0x3fffff) << 12
        self.maps = description.get('privateSegments', []) + description.get('resourceMaps', [])
        require(self.maps and type(description.get('pteRanges')) is list, 'missing original maps/PTEs')
        self.ptes = [(uint(r['first']), uint(r['end'])) for r in description['pteRanges']]
        self.check_pte(self.root)

    def check_pte(self, physical):
        require(any(a <= physical and physical + 4096 <= b for a, b in self.ptes),
                'page table is not an actual original owner page')

    def word(self, address):
        return struct.unpack('<I', self.memory.read(address, 4))[0]

    def physical(self, va, count, *, writable=False, executable=False):
        uint(va); uint(count)
        require(count and va + count <= 1 << 32, 'invalid original virtual view')
        first = None
        for at in range(va & ~4095, (va + count + 4095) & ~4095, 4096):
            l0 = self.word(self.root + (at >> 22) * 4)
            require(l0 & 1 and not l0 & 14, 'invalid/nonleaf Sv32 root')
            table = (l0 >> 10) << 12
            self.check_pte(table)
            leaf = self.word(table + (at >> 12 & 1023) * 4)
            require(leaf & 3 == 3 and bool(leaf & 4) == writable and bool(leaf & 8) == executable,
                    'actual owner PTE permission differs from exact view')
            pa = (leaf >> 10) << 12
            if first is None:
                first = pa + (va & 4095)
            require(pa == (first & ~4095) + at - (va & ~4095), 'noncontiguous fixed original view')
        candidates = [m for m in self.maps if uint(m['va']) <= va and
                      va + count <= uint(m['va']) + uint(m['bytes'])]
        require(len(candidates) == 1, 'ambiguous/unbound original owner view')
        m = candidates[0]
        require(first == uint(m['physical']) + va - m['va'] and
                (not executable or m.get('executable') is True) and
                (not writable or m.get('writable') is True), 'map and actual leaf differ')
        self.memory.read(first, count)
        return first

    def read(self, va, count):
        return self.memory.read(self.physical(va, count), count)


def fields(path, prefix):
    text = path.read_text()
    words = dict((k, int(v)) for k, v in re.findall(r'#define ' + prefix + r'(\w+)_WORD (\d+)u', text))
    bits = dict((k, int(v)) for k, v in re.findall(r'#define ' + prefix + r'(\w+)_BITS (\d+)u', text))
    require(words.keys() == bits.keys(), 'incomplete committed descriptor catalog')
    return {k: (words[k], bits[k]) for k in words}


def field(data, catalog, name):
    word, width = catalog[name]
    raw = int.from_bytes(data[word * 4:(word + (width + 31) // 32) * 4], 'little')
    require(raw < 1 << width, 'nonzero descriptor high padding: ' + name)
    return raw


def sample_value(case, slot, sample, samples):
    px = .5 if samples == 1 else .75 if sample & 1 else .25
    py = .5 if samples == 1 else .75 if (sample & 1 if samples == 2 else sample & 2) else .25
    if case in (ALPHA_COVERAGE_CASE, ALPHA_COVERAGE_TILES_CASE):
        # At 4x the shader removes sample 1 and half-alpha removes samples 2
        # and 3. At 2x the shader keeps both and half-alpha removes sample 1.
        if slot == 4:
            return (.5 if sample == 0 else 1.0,)
        if sample == 0 and slot == 0:
            return px, py, .25, .5
        if sample == 0 and slot == 1:
            return py, px, 0.0, .75
        return (.25,) * 4
    if slot == 4:
        return (1.0 if case == 'mask-depth' else .5 if case == 'mask-depth-keep' else .25,)
    if case == 'mask-depth':
        return (.25,) * 4
    if case == 'mrt':
        return px, py, sample + slot, 1.0
    if case == 'varying' and slot == 3:
        return 61 / 16 + px, 62 / 16 + py, 63 / 16, 4.0
    if slot:
        return (.25,) * 4
    if case == FUSED_ROUNDING_CASE:
        return -(2.0 ** -26), 0.0, 0.0, 1.0
    if case == 'sample':
        return sample, px, py, 1 << sample
    if case == 'sample-qualifier':
        return 61 / 16, 62 / 16, 63 / 16, 1 << sample
    if case == 'mask-depth-keep':
        return px, py, .25, 1.0
    if case == 'signedness':
        value = (1 << sample) ^ 0x80000000
        return value, value - (1 << 32), sample, 1.0
    if case == 'truncation':
        return int(px * 3), int(py * 3) + sample, px, py
    return (.25,) * 4


def sample_locations(samples):
    return {1: ((.5, .5),), 2: ((.25, .25), (.75, .75)),
            4: ((.25, .25), (.75, .25), (.25, .75), (.75, .75))}[samples]


def interpolation_value(x, y, slot, sample, samples):
    # The vertices cover x + 2*y < 4 in window space. All sample positions
    # have a fractional edge distance, so no top-left tie affects coverage.
    locations = sample_locations(samples)
    covered = tuple(x + dx + 2 * (y + dy) < 4 for dx, dy in locations)
    if slot == 4:
        return (.25 if covered[sample] else 1.0,)
    if slot or not covered[sample]:
        return (.25,) * 4
    dx, dy = locations[sample]
    centroid_x = locations[covered.index(True)][0]
    # Varying XY simply copies clip-space XY with W=1. The viewport maps
    # window position back by x/2-1 and y/2-1 at any interpolation location.
    return ((x + .5) / 2 - 1, (x + centroid_x) / 2 - 1,
            (x + dx) / 2 - 1, (y + .5 + dy / 4) / 2 - 1)


def verify_guards(initial, returned, allowed):
    allowed = sorted(allowed)
    require(all(a[1] <= b[0] for a, b in zip(allowed, allowed[1:])), 'overlapping output/work views')
    require(initial.ranges == returned.ranges, 'returned memory replaced original physical allocations')
    for begin, end, _ in initial.ranges:
        for address in range(begin, end, 4096):
            size = min(4096, end - address)
            before, after = initial.read(address, size), returned.read(address, size)
            kept = bytearray(b'\x01' * size)
            for first, last in allowed:
                lo, hi = max(address, first) - address, min(address + size, last) - address
                if lo < hi:
                    kept[lo:hi] = b'\x00' * (hi - lo)
            require(not any(before[i] != after[i] for i in range(size) if kept[i]),
                    'original source/program/PTE/descriptor/backing guard changed')


def original_gem(memory, allocation):
    physical, size = uint(allocation['physical'], 64), uint(allocation['bytes'], 64)
    require((physical, physical + size) in {(a, b) for a, b, _ in memory.ranges}, 'missing original sample GEM')
    return physical, size


def catalog_fields(catalog):
    return {entry['name']: (entry['word'], entry['bits']) for entry in catalog['fields']}


def verify_sample_completion(result, expected):
    require(struct.unpack_from('<3I', result) == (0x474e5902, 16384, 2), 'missing GNY2 sample completion')
    catalog = json.loads((ROOT / 'docs/abi/native-layered-graphics-v2.json').read_text())['completion']
    indices = catalog_fields(catalog)
    for name, value in expected.items():
        actual = field(result, indices, name)
        require(actual == value, f'GNY2 sample field differs: {name} (expected {value}, got {actual})')


def color_resolve_texel(fmt, x, y, sample=None):
    """Encode the original four endpoint patterns or the independent resolved mean."""
    size = COLOR_RESOLVE_BYTES[fmt]
    if 9 <= fmt <= 27:
        # All signed, unsigned and 10:10:10:2 integer attachments select sample zero.
        return bytes((53 * x + 29 * y + 17 * i + 19 * (sample or 0)) & 255 for i in range(size))
    quarters = []
    for i in range(4):
        high = (x + y + i) % 2
        if sample is None:
            quarters.append(3 if high else 1)
        else:
            quarters.append(4 * (high != (sample == (x + 2 * y + i) % 4)))
    if fmt >= 28:
        code = 'e' if fmt % 2 == 0 else 'f'
        return struct.pack('<4' + code, *(q / 4 for q in quarters))[:size]
    widths = {4: (5, 6, 5), 5: (4, 4, 4, 4), 6: (5, 5, 5, 1), 7: (10, 10, 10, 2)}
    bits = widths.get(fmt, (8,) * size)
    codes = [(q * ((1 << n) - 1) + 2) // 4 for q, n in zip(quarters, bits)]
    if fmt == 8 and sample is None:
        # sRGB-encoded 0.25 and 0.75. Alpha is linear.
        codes[:3] = [137 if q == 1 else 225 for q in quarters[:3]]
    word = 0
    for i, (code, width) in enumerate(zip(codes, bits)):
        shift = sum(bits[i + 1:]) if fmt in (4, 5, 6) else sum(bits[:i])
        word |= code << shift
    return word.to_bytes(size, 'little')


def resolve_source_sample(case, x, y, sample):
    if case.startswith('color-'):
        return color_resolve_texel(GALLIUM_RESOLVE_CASES[case][1], x, y, sample)
    if case in ('rgba8', 'r8-sample0', 'rg8-sample0', 'rgb8-sample0'):
        return bytes(x + 3 * y + 11 * component + 4 * sample for component in range(GALLIUM_RESOLVE_CASES[case][3]))
    if case in ('rgba8-srgb', 'rgba8-srgb-sample0'):
        phase = ((x ^ y) + sample) % 4
        return bytes((255 * (phase in (1, 3)), 255 * (phase == 0), 255 * (phase < 3), x + 3 * y + 4 * sample))
    if case == 'rgba32f':
        return struct.pack('<4f', *((x + 3 * y + 11 * c + sample * (3 + 2 * c) - 57) / 4 for c in range(4)))
    if case in ('rgba16f-sample0', 'rgb16f-sample0', 'rgba32f-sample0', 'rgb32f-sample0'):
        _, _, samples, size = GALLIUM_RESOLVE_CASES[case]
        index = samples * (20 * y + x) + sample
        if size in (6, 8):
            return struct.pack('<4H', 0 if sample else 0x8000, 0x7e00 + index % 512,
                               index + 1, 0xbc00 + index)[:size]
        return struct.pack('<4I', (index & 1) << 31, 0x7fc00000 | index, 1 + 31 * index, 0xbf800000 + index)[:size]
    stencil = (0x53 + 5 * x + 7 * y + 11 * sample) & 255
    if case == 's8':
        return bytes((stencil,))
    if case == 'd16':
        return struct.pack('<H', 0x2900 + 257 * x + 109 * y + 7 * sample)
    if case in ('d32f', 'd32fs8'):
        depth = struct.pack('<f', (1 + x + 32 * y + 3 * sample) / 1024)
        return depth if case == 'd32f' else depth + bytes((stencil, 0xad, 0xdd, 0xba))
    require(case in ('d24', 'd24s8'), 'unknown Gallium resolve fixture')
    depth = 0x290000 + 257 * x + 65537 * y + 7 * sample
    return struct.pack('<I', depth | (stencil << 24))


def resolved_pixel(case, x, y):
    if case.startswith('color-'):
        return color_resolve_texel(GALLIUM_RESOLVE_CASES[case][1], x, y)
    if case == 'rgba8':
        return bytes(x + 3 * y + 11 * component + 6 for component in range(4))
    if case == 'rgba8-srgb':
        # Reencode the linear-light RGB means 1/2, 1/4 and 3/4. Alpha is linear.
        return bytes((188, 137, 225, x + 3 * y + 6))
    if case == 'rgba32f':
        # The seeded binary32 values and their two-sample mean are exact.
        return struct.pack('<4f', *((2 * (x + 3 * y + 11 * c - 57) + 3 + 2 * c) / 8 for c in range(4)))
    return resolve_source_sample(case, x, y, 0)


def resolve_dimensions(case):
    if case in RGB_COLUMN_RESOLVES:
        return 1, 17
    return (3, 2) if case.startswith('color-') or case in ('s8', 'd16', 'd24', 'd32f', 'd32fs8') else (17, 17)


def resolve_load_bytes(case):
    slot, fmt, samples, sample_bytes = GALLIUM_RESOLVE_CASES[case]
    width, height = resolve_dimensions(case)
    if case in RGB_COLUMN_RESOLVES:
        samples = 1
    selected_samples = 1 if slot >= 4 or 9 <= fmt <= 27 else samples
    # Resolve reads each distinct local 64-bit word once in scan order.
    # A refill credits only bytes within the active width of this tile.
    stride = samples * sample_bytes
    total = 0
    for left in range(0, width, 16):
        pixels = min(width - left, 16)
        words = {(x * stride + byte) // 8 for x in range(pixels)
                 for byte in range(selected_samples * sample_bytes)}
        total += sum(min(8, pixels * stride - word * 8) for word in words)
    return height * total


def verify_replacement_gem(initial, description, writable):
    source, size = original_gem(initial, description['source'])
    fresh, length = original_gem(initial, description['replacement'])
    require(fresh != source and length == size and initial.read(fresh, length) == b'\x3c' * length,
            'recycled handle did not acquire distinct initialized storage')
    end = fresh + length
    for entry in description['resourceMaps'] + description['privateSegments']:
        start = uint(entry['physical'], 64)
        require(start >= end or start + uint(entry['bytes'], 64) <= fresh,
                'replacement GEM mapped by original job')
    require(all(a >= end or b <= fresh for a, b in writable), 'replacement GEM acquired write authority')


def verify_gallium_resolve(initial, returned, description, programs, capture_data, observed_profile, *,
                           case='rgba8', owner_profile=SAMPLE_INTERPOLATION_PROFILE, previous=None):
    """Check one clipped resolve, including an optional adjacent raw RGB column."""
    require(not programs and all(not s['executable'] for s in description['privateSegments']),
            'resolve submitted executable code')
    slot, fmt, samples, sample_bytes = GALLIUM_RESOLVE_CASES[case]
    column = case in RGB_COLUMN_RESOLVES
    index = int(previous is not None)
    if previous is not None:
        require(column and all(description[key] == previous[key] for key in ('source', 'destination')),
                'adjacent resolve must use the same original allocations')
    identity = (1, 2, 2) if index else GALLIUM_SAMPLE_IDENTITY
    width, height = resolve_dimensions(case)
    tiles = ((width + 15) // 16) * ((height + 15) // 16)
    mode = 0 if column else {2: 1, 4: 2}[samples]
    command, registers, writable = capture(capture_data, observed_profile, owner_profile=owner_profile)
    require(registers[0x14c] == registers[0x150], 'resolve changed its address space')
    space = AddressSpace(initial, description, registers[0x14c])
    job = space.read(registers[0xf4], 512)
    require(struct.unpack_from('<3I', job) == (0x474e4a02, 512, 2) and
            struct.unpack_from('<2I', job, 16 * 4) == (0, 0) and
            struct.unpack_from('<3I', job, 24 * 4) == identity,
            'resolve did not enqueue its own zero-draw layered job')
    frame = space.read(struct.unpack_from('<I', job, 21 * 4)[0], 2048)
    fc = fields(ROOT / 'driver/opengpu_native_layered_abi.h', 'OPENGPU_NATIVE_LAYERED_FRAME_')

    def get(name):
        return field(frame, fc, name)

    attachment = {0: 'FRAME_IMAGE_PIXELS_COLORS_COLORS0_', 4: 'FRAME_IMAGE_PIXELS_DEPTH_',
                  5: 'FRAME_IMAGE_PIXELS_STENCIL_'}[slot]
    require(struct.unpack_from('<3I', frame) == (0x474e4603, 2048, 3) and get('LAYERED_LAYERS') == 1 and
            get('FRAME_BINS_BINS_TILECOUNT') == tiles and get('FRAME_IMAGE_PIXELS_COLORS_SAMPLEMODE') == mode and
            get(attachment + 'FORMAT') == fmt and get(attachment + 'LOADOP') == 0 and
            all(get(f'FRAME_IMAGE_RESOLVES{i}_ENABLE') == (i == slot) for i in range(6)),
            f'wrong {case} resolve frame')

    def view(name, prefix, pitch, offset, row, write):
        base = get(prefix + 'BASE')
        extent = (height - 1) * pitch + row
        actual = (get(prefix + 'IMAGEWIDTH'), get(prefix + 'IMAGEHEIGHT'), get(prefix + 'ROWPITCH'),
                  get(prefix + 'LIMIT') - base, get(prefix + 'READABLE'), get(prefix + 'WRITABLE'),
                  get(prefix + 'STORE'))
        expected = (width, height, pitch, extent, int(not write), int(write), int(write))
        require(actual == expected, f'wrong original clipped resolve view: {name} (expected {expected}, got {actual})')
        physical, size = original_gem(initial, description[name])
        require(offset + extent <= size and space.physical(base, extent, writable=write) == physical + offset,
                'resolve view is outside the original GEM: ' + name)
        return physical, size

    source_pixel = samples * sample_bytes
    source_pitch = (20 * source_pixel + 63) & ~63
    # The single-sample S8 target shares the linear 32-bit allocation
    # pitch with D24. Only one byte per stencil pixel is addressable.
    destination_pitch = 22 * (4 if slot == 5 else sample_bytes)
    if slot == 0 or case in ('d16', 'd32f', 'd32fs8'):
        destination_pitch = (destination_pitch + 63) & ~63
    destination_offset = 3 * destination_pitch + (3 + index) * sample_bytes
    destination_row = width * sample_bytes
    source, source_size = view('source', f'FRAME_IMAGE_VIEWS{slot}_',
                               source_pitch, 2 * source_pitch + (1 + index) * source_pixel,
                               sample_bytes if column else width * source_pixel, False)
    destination, destination_size = view('destination', f'FRAME_IMAGE_RESOLVES{slot}_DESTINATION_',
                                         destination_pitch, destination_offset, destination_row, True)
    require(all(b <= source or a >= source + source_size for a, b in writable),
            'source sample allocation acquired write authority')
    if case == 'color-3-reuse':
        verify_replacement_gem(initial, description, writable)
    expected_source = bytearray(b'\xa5' * source_size)
    for y in range(19):
        for x in range(20):
            start = y * source_pitch + x * source_pixel
            expected_source[start:start + source_pixel] = b''.join(
                resolve_source_sample(case, x, y, sample) for sample in range(samples))
    expected_destination = bytearray(b'\x5a' * destination_size)
    if previous is not None:
        for y in range(height):
            start = (y + 3) * destination_pitch + 3 * sample_bytes
            expected_destination[start:start + sample_bytes] = resolved_pixel(case, 1, y + 2)
    require(initial.read(source, source_size) == expected_source and
            initial.read(destination, destination_size) == expected_destination,
            'original source samples or destination canary differs')
    directory = space.physical(get('FRAME_BINS_BINS_DIRECTORYBASE'), tiles * 64, writable=True)
    completion = space.physical(struct.unpack_from('<I', job, 48 * 4)[0], 16384, writable=True)
    row_starts = [destination + destination_offset + y * destination_pitch for y in range(height)]
    pixels = [(start, start + destination_row) for start in row_starts]
    allowed = [*pixels, (directory, directory + tiles * 64), (completion, completion + 16384)]
    require(all(any(a <= start and end <= b for a, b in writable) for start, end in allowed),
            'resolve writes exceed the captured owner ranges')
    if returned is not None:
        for y, (start, end) in enumerate(pixels):
            expected = b''.join(resolved_pixel(case, x + 1 + index, y + 2) for x in range(width))
            require(returned.read(start, end - start) == expected, f'resolved {case} row {y} differs')
        result = returned.read(completion, 16384)
        expected = {'commandId': command, 'status': 0, 'issuedDraws': 0, 'completedDraws': 0,
                    'frame.images.images.tiles': tiles, 'frame.images.images.status': 0,
                    'frame.images.images.faultValid': 0, 'frame.images.images.storedBytes': 0,
                    'frame.images.images.loadBytes': resolve_load_bytes(case),
                    'frame.images.images.resolvedBytes': width * height * sample_bytes}
        verify_sample_completion(result, expected)
        verify_guards(initial, returned, allowed)
    return command


def qualifier_draw_sample(slot, x, y, sample, samples, clear, *, screen_linear=False):
    # The triangle covers x + 2*y < 4. The lowest covered sample is the centroid.
    locations = sample_locations(samples)
    covered = tuple(x + dx + 2 * (y + dy) < 4 for dx, dy in locations)
    if not covered[sample]:
        return clear
    dx, dy = locations[sample]
    if slot == 0:
        return bytes(int(255 * value + .5) for value in ((1 << sample) / 16, dx, dy, 1))
    if slot == 4:
        return struct.pack('<I', 0x5a800000)
    centroid_x = locations[covered.index(True)][0]
    selected_x = locations[sample & 2][0]
    offset_y = (dy - .5) * .5
    if screen_linear:
        centroid_y = locations[covered.index(True)][1]
        selected_y = locations[sample & 2][1]

        def interpolate(px, py, component, *, perspective=False):
            # Before clipping, the projected vertices are (-4,0), (4,0), (-4,4).
            right, top = (px + 4) / 8, py / 4
            weights = (1 - right - top, right, top)
            if perspective:
                weights = tuple(w / clip_w for w, clip_w in zip(weights, (1, 2, 4), strict=True))
            values = ((-3, 2, -12), (-1, -2, 4))[component]
            return sum(w * v for w, v in zip(weights, values, strict=True)) / sum(weights)

        return struct.pack('<4f', interpolate(x + .5, y + .5, 0),
                           interpolate(x + dx, y + dy, 0, perspective=True) +
                           2 * interpolate(x + selected_x, y + selected_y, 0),
                           interpolate(x + centroid_x, y + centroid_y, 0),
                           interpolate(x + .5, y + .5 + offset_y, 1))
    sample_x = (x + dx) / 2 - 1
    explicit_x = (x + selected_x) / 2 - 1
    return struct.pack('<4f', (x + .5) / 2 - 1, sample_x + 2 * explicit_x,
                       (x + centroid_x) / 2 - 1, (y + .5 + offset_y) / 2 - 1)


def verify_mixed_interpolation_program(state, catalog, program):
    require(field(state, catalog, 'interpolationProgramVersion') == 1,
            'mixed interpolation program was not enabled')
    modes = {(word >> 12) & 7 for (word,) in struct.iter_unpack('<I', program)
             if word & 0xfc00007f == 0x8800002b}
    require(modes == {0, 1, 2, 3}, 'mixed interpolation shader omitted a location query')


def verify_gallium_draw_inputs(initial, description, programs, space, writable, vertex, fragment_pc, triangle):
    def original_view(allocation, offset, expected):
        physical, size = original_gem(initial, allocation)
        require(offset + len(expected) <= size and initial.read(physical + offset, len(expected)) == expected,
                'original program or draw input bytes differ')
        require(all(b <= physical or a >= physical + size for a, b in writable),
                'original draw input acquired write authority')
        return physical + offset

    pcs = (vertex('SHADERPC'), fragment_pc)
    require(len(programs) == len(description['programs']) == 2, 'missing original shader programs')
    for program, view, pc in zip(programs, description['programs'], pcs, strict=True):
        require(0 < len(program) == view['codeBytes'] <= 2048 and len(program) % 4 == 0 and
                view['entry'] == 0, 'invalid original sample program view')
        original_view(view['allocation'], uint(view['offset']), program)
        private = space.physical(pc, len(program), executable=True)
        require(initial.read(private, len(program)) == program, 'private RX changed the original sample program')

    index_bytes = struct.pack('<4H', 0xbeef, 1, 2, 3)
    require(vertex('INPUT_COUNT') == 3 and vertex('INPUT_INDEXFORMAT') == 2 and
            vertex('INPUT_BASEVERTEX') == 0xffffffff and vertex('INPUT_BINDINGS0_STRIDE') == 16 and
            space.physical(vertex('INPUT_BINDINGS0_BASE'), 48) == original_view(description['vertex'], 64, triangle) and
            space.physical(vertex('INPUT_INDICES_BASE'), 6) == original_view(description['indices'], 0, index_bytes) + 2,
            'original indexed triangle or base vertex changed')


def verify_gallium_draw(initial, returned, description, programs, capture_data, observed_profile, *,
                        masked=False, pixel_mask=False, discard=False, qualifier_samples=None, owner_profile=None,
                        identity=GALLIUM_SAMPLE_IDENTITY, screen_linear=False):
    """Check an indexed Gallium draw with two MRTs and packed depth."""
    if pixel_mask:
        profile, version, raster, mask_in, covered, rgba8 = SAMPLE_PIXEL_MASK_PROFILE, 8, 0x1b, 11, 0b0010, '404040bf'
    elif discard:
        profile, version, raster, mask_in, covered, rgba8 = SAMPLE_PIXEL_MASK_PROFILE, 6, 0, 2, 0b0100, '404040bf'
    elif masked:
        profile, version, raster, mask_in, covered, rgba8 = SAMPLE_RASTER_MASK_PROFILE, 4, 0x15, 5, 0b0101, '404040bf'
    else:
        profile, version, raster, mask_in, covered, rgba8 = SAMPLE_INTERPOLATION_PROFILE, 6, 0, 0, 0b0001, '40404080'
    qualifiers = qualifier_samples is not None
    require(not screen_linear or qualifiers, 'screen-linear draws require the mixed interpolation fixture')
    samples = qualifier_samples if qualifiers else 4
    if qualifiers:
        require(owner_profile in (SAMPLE_INTERPOLATION_PROFILE, SAMPLE_RASTER_MASK_PROFILE, SAMPLE_PIXEL_MASK_PROFILE,
                                  SAMPLE_JOINT_GEOMETRY_PROFILE),
                'mixed interpolation requires the supported fragment interpolation program')
        profile = owner_profile
    elif owner_profile is not None:
        require(owner_profile in (profile, SAMPLE_JOINT_GEOMETRY_PROFILE),
                'ordinary Gallium draw requires its exact sample or shared factory')
        profile = owner_profile
    mode = {1: 0, 2: 1, 4: 2}[samples]
    command, registers, writable = capture(capture_data, observed_profile, owner_profile=profile)
    require(registers[0x14c] == registers[0x150], 'draw changed its address space')
    space = AddressSpace(initial, description, registers[0x14c])
    job = space.read(registers[0xf4], 512)
    draw_va, draw_count = struct.unpack_from('<2I', job, 16 * 4)
    require(struct.unpack_from('<3I', job) == (0x474e4a02, 512, 2) and draw_count == 1 and
            struct.unpack_from('<3I', job, 24 * 4) == identity,
            'wrong ordinary Gallium sample job')
    frame = space.read(struct.unpack_from('<I', job, 21 * 4)[0], 2048)
    draw = space.read(draw_va, 2048)
    fc = fields(ROOT / 'driver/opengpu_native_layered_abi.h', 'OPENGPU_NATIVE_LAYERED_FRAME_')
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))

    def get(name):
        return field(frame, fc, name)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    linear_mask = (3 << 52) | (1 << 56) if screen_linear else 0
    require(field(draw, dc, 'LINEARMASK') == linear_mask, 'ordinary draw screen-linear component mask changed')
    require(struct.unpack_from('<3I', frame) == (0x474e4603, 2048, 3) and
            get('LAYERED_LAYERS') == get('FRAME_BINS_BINS_TILECOUNT') == 1 and
            get('FRAME_IMAGE_PIXELS_COLORS_SAMPLEMODE') == mode and
            get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT') == 3 and
            get('FRAME_IMAGE_PIXELS_COLORS_COLORS1_FORMAT') == 35 and
            get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 4, 'wrong RGBA8/RGBA32F/D24S8 frame')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(struct.unpack_from('<3I', state) == (0x47465301, 512, 1) and
            tuple(field(state, sc, name) for name in ('fragment.version', 'fragment.sampleMode', 'fragment.colorMask',
                  'tests.version', 'tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite')) ==
            (version, mode, 3, 2 if mode else 1, 1, 0, 1), 'sample-rate, alpha-to-coverage or depth state changed')
    require(field(state, sc, 'rasterMask') == raster, 'ordinary draw raster sample mask changed')

    if qualifiers:
        verify_mixed_interpolation_program(state, sc, programs[1])
        triangle = struct.pack('<12f', -3, -1, 0, 1, 2, -2, 0, 2, -12, 4, 0, 4) if screen_linear else \
            struct.pack('<12f', -1, -1, 0, 1, 1, -1, 0, 1, -1, 0, 0, 1)
    else:
        triangle = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    verify_gallium_draw_inputs(initial, description, programs, space, writable, vertex,
                               field(state, sc, 'fragment.shaderPc'), triangle)

    allowed = []

    def write_view(base, limit):
        size = limit - base
        require(0 < size <= 65536, 'invalid writable sample view extent')
        physical = space.physical(base, size, writable=True)
        require(any(a <= physical and physical + size <= b for a, b in writable), 'missing captured write authority')
        allowed.append((physical, physical + size))
        return physical

    clear = (bytes.fromhex('4080bfff'), struct.pack('<4f', .25, .5, .75, 1), struct.pack('<I', 0x5abfffff))
    # With pixel-rate output the raster, shader and alpha masks are 1011,
    # 1010 and 0111 respectively. The surviving sample records the full 1011.
    shaded = (bytes.fromhex(rgba8), struct.pack('<4f', .25, .75 if discard else .25, mask_in, .75),
              struct.pack('<I', 0x5a800000))
    for slot, original, old, new in zip((0, 1, 4), description['images'], clear, shaded, strict=True):
        prefix = f'FRAME_IMAGE_VIEWS{slot}_'
        base = get(prefix + 'BASE')
        row_bytes = 4 * samples * len(old)
        pitch = (row_bytes + 63) & ~63 if mode or slot != 4 else row_bytes
        span = 3 * pitch + row_bytes
        require(get(prefix + 'LIMIT') == base + span, 'sample image authority exceeds the four rows')
        physical = write_view(base, get(prefix + 'LIMIT'))
        allocation, size = original_gem(initial, original)
        require((get(prefix + 'IMAGEWIDTH'), get(prefix + 'IMAGEHEIGHT'), get(prefix + 'ROWPITCH'),
                get(prefix + 'READABLE'), get(prefix + 'STORE')) == (4, 4, pitch, 1, 1) and
                physical == allocation and span <= size and
                all(initial.read(physical + y * pitch, row_bytes) == old * (4 * samples) for y in range(4)),
                f'original image {slot} or its clear differs')
        # Only the actual samples, not intermediate row padding, are mutable.
        allowed.pop()
        allowed.extend((physical + y * pitch, physical + y * pitch + row_bytes) for y in range(4))
        if returned is not None:
            for y in range(4):
                actual = returned.read(physical + y * pitch, row_bytes)
                for x in range(4):
                    for sample in range(samples):
                        if qualifiers:
                            expected = qualifier_draw_sample(slot, x, y, sample, samples, old,
                                                             screen_linear=screen_linear)
                        else:
                            # The discard shader also rejects the first column.
                            expected = new if covered & (1 << sample) and (not discard or x) else old
                        start = (x * samples + sample) * len(old)
                        got = actual[start:start + len(old)]
                        matches = got == expected
                        if screen_linear and slot == 1 and expected != old:
                            # Compare FP32 reconstruction after clipping against the original barycentrics.
                            matches = all(abs(a - b) <= 2e-5 for a, b in zip(
                                struct.unpack('<4f', got), struct.unpack('<4f', expected), strict=True))
                        require(matches, f'returned image {slot} pixel ({x}, {y}) sample {sample}: '
                                f'got {got.hex()}, expected {expected.hex()}')
    for prefix in ('FRAME_BINS_PRODUCER_ARENA_', 'FRAME_BINS_BINS_POOL_',
                   *(f'FRAME_SCRATCH{engine}_' for engine in range(4))):
        write_view(get(prefix + 'BASE'), get(prefix + 'LIMIT'))
    write_view(get('FRAME_BINS_BINS_DIRECTORYBASE'), get('FRAME_BINS_BINS_DIRECTORYLIMIT'))
    write_view(vertex('SCRATCH_BASE'), vertex('SCRATCH_LIMIT'))
    completion_va = struct.unpack_from('<I', job, 48 * 4)[0]
    completion = write_view(completion_va, completion_va + 16384)
    if returned is not None:
        verify_sample_completion(returned.read(completion, 16384),
            {'commandId': command, 'status': 0, 'issuedDraws': 1, 'completedDraws': 1,
             'frame.draws': 1, 'frame.images.images.tiles': 1, 'frame.images.images.status': 0,
             'frame.images.images.faultValid': 0})
        verify_guards(initial, returned, allowed)
    return command


def gl_varying_vertices(binding):
    if binding == 15:
        return ((-1, -1, 0, 1), (2, -2, 1, 2), (-4, 4, -1, 4))
    scale = Fraction(2 ** (binding % 4), 1024)
    return tuple(tuple(scale * (9 + (5 * binding + 3 * channel) % 37 +
                                  vertex * (3 + (binding + 2 * channel) % 7))
                       for channel in range(4)) for vertex in range(3))


def gl_varying_pixel(slot, x, y):
    # The in-clip triangle spans an 8x8 viewport. Evaluate at pixel centers
    # in the 4x4 render area using perspective-correct barycentrics.
    px, py = Fraction(2 * x + 1, 16), Fraction(2 * y + 1, 16)
    positions = gl_varying_vertices(15)
    weights = tuple(weight / vertex[3] for weight, vertex in zip((1 - px - py, px, py), positions, strict=True))
    digest = [Fraction(0) for _ in range(4)]
    for term in range(4):
        binding = 4 * slot + term
        values = gl_varying_vertices(binding)
        if binding == 15:
            values = tuple(tuple(Fraction(value + offset, 128)
                                 for value, offset in zip(vertex, (25, 34, 47, 55), strict=True))
                           for vertex in positions)
        for channel in range(4):
            component = (channel + term) % 4
            digest[channel] += sum(w * v[component] for w, v in zip(weights, values, strict=True))
    return bytes(int(channel * 255 / sum(weights) + Fraction(1, 2)) for channel in digest)


def gl_default_uniform_word(stage, word):
    return 9 + (53 * stage + 7 * word + 3 * (word // 4)) % 109


def gl_default_uniform_pixel(slot):
    vertex = ((28, 32, 36, 24), (32, 28, 24, 36))
    first_word = 1020 if slot % 2 else 0
    components = (gl_default_uniform_word(slot // 2, first_word + i) + (vertex[slot][i] if slot < 2 else 0)
                  for i in range(4))
    return bytes((255 * component + 128) // 256 for component in components)


def gl_uniform_snapshot(space, address, selector, stage, size, *, identity=GALLIUM_SAMPLE_IDENTITY):
    binding = struct.unpack('<16I', space.read(address, 64))
    base = binding[8]
    end = base + size
    allocation_end = (end + 63) & ~63
    require(base % 256 == 0 and
            binding == (0x47554201, 64, 1, *identity, selector, 1 << stage,
                        base, end & 0xffffffff, end >> 32, base,
                        allocation_end & 0xffffffff, allocation_end >> 32, 1, 0),
            'GL GUB1 view lost its exact read-only range')
    return space.physical(base, size)


def verify_gl_default_uniforms(initial, space, description, roots, writable):
    defaults = description['defaults']
    require(len(defaults) == len(roots) == 2 and roots[1] == roots[0] + 64,
            'missing two-stage GLES default uniform roots')
    payloads = []
    for stage, (view, root) in enumerate(zip(defaults, roots, strict=True)):
        source, allocation = original_gem(initial, view['allocation'])
        require(view['offset'] == 0 and view['bytes'] == 4096 and view['bytes'] <= allocation,
                'wrong original GLES default uniform window')
        data = struct.pack('<1024f', *(gl_default_uniform_word(stage, i) / 256 for i in range(1024)))
        require(initial.read(source, 4096) == data, 'original GLES uniform upload bytes differ')

        words = struct.unpack('<16I', space.read(root, 64))
        view_va = words[13]
        identity = GALLIUM_SAMPLE_IDENTITY
        require(words == (0x47555201, 64, 1, *identity, stage, 0, 0, 0, 0, 0, 0, view_va, 1, 0),
                'GLES GUR1 default root differs from the protected stage')
        private = gl_uniform_snapshot(space, view_va, 31, stage, 4096)
        for physical in (source, private):
            require(all(b <= physical or a >= physical + 4096 for a, b in payloads) and
                    all(b <= physical or a >= physical + 4096 for a, b in writable),
                    'GLES uniform data aliases another stage or a writable view')
            payloads.append((physical, physical + 4096))
        require(initial.read(private, 4096) == data, 'private GLES uniform snapshot differs from original bytes')


def gl_uniform_block_word(stage, block, word):
    return 3 + (5 * stage + 3 * block + 7 * word + word // 4) % 13


def gl_uniform_block_pixel(slot):
    attributes = ((28, 32, 36, 24), (32, 28, 24, 36))
    word = 4095 if slot % 2 else 0
    result = []
    for channel in range(4):
        numerator = sum(weight * gl_uniform_block_word(slot // 2, 3 * channel + i, word)
                        for i, weight in enumerate((1, 2, 4)))
        numerator += attributes[slot][channel] if slot < 2 else 0
        result.append((255 * numerator + 128) // 256)
    return bytes(result)


def verify_gl_uniform_blocks(initial, space, description, programs, roots, writable, *,
                             full_defaults=False, other_sources=()):
    stage_blocks = description['uniformBlocks']
    defaults = description['defaults']
    require(len(defaults) == len(stage_blocks) == len(roots) == len(programs) == 2 and roots[1] == roots[0] + 64 and
            all(len(views) == 12 for views in stage_blocks),
            'missing two-stage OpenGL uniform tables')
    if not full_defaults:
        require(all(any(word & 0xfe00707f == 0x1e00002b for (word,) in struct.iter_unpack('<I', code))
                    for code in programs), 'one OpenGL stage lost its dynamic checked uniform instruction')
    table = roots[0] + 128
    table_end = table + 24 * 64
    require(all(all(views) for views in stage_blocks) and all(defaults), 'missing active GL uniform view')
    allocation = original_gem(initial, stage_blocks[0][0]['allocation'])
    sources = {allocation[0]}
    occupied = list(writable) + [(start, end) for start, end, _ in initial.ranges if start in other_sources]

    def check_interval(start, size):
        end = start + size
        require(all(end <= lo or start >= hi for lo, hi in occupied),
                'OpenGL uniform windows overlap each other or writable storage')
        occupied.append((start, end))

    # All 24 blocks share one GEM. Reserve it once, including the stride
    # padding. The stage/index and seen checks below enforce distinct views.
    check_interval(*allocation)
    for stage, (views, defaults_view, root) in enumerate(zip(stage_blocks, defaults, roots, strict=True)):
        low, high = (sum((12 * stage + subgroup * 6 + i) << (5 * i) for i in range(6))
                     for subgroup in range(2))
        default_va = table_end + stage * 64
        require(struct.unpack('<16I', space.read(root, 64)) ==
                (0x47555201, 64, 1, *GALLIUM_SAMPLE_IDENTITY, stage, 4095, low, high,
                 table, table_end & 0xffffffff, table_end >> 32, default_va, 1, 0),
                'OpenGL GUR1 root did not preserve all twelve per-stage mappings')
        seen = set()
        for slot, view in enumerate(views):
            offset, size = uint(view['offset']), uint(view['bytes'])
            root_physical, allocation_size = original_gem(initial, view['allocation'])
            index, padding = divmod(offset, 16448)
            block = index % 12
            require((root_physical, allocation_size) == allocation and not padding and index // 12 == stage and
                    size == 16384 and offset + size <= allocation_size and block not in seen,
                    'OpenGL stage did not retain twelve distinct maximal windows from the original GEM')
            seen.add(block)
            physical = root_physical + offset
            data = struct.pack('<4096f', *(gl_uniform_block_word(stage, block, word) / 256 for word in range(4096)))
            require(initial.read(physical, size) == data, 'original OpenGL block bytes differ')
            selector = stage * 12 + slot
            private = gl_uniform_snapshot(space, table + selector * 64, selector, stage, size)
            check_interval(private, size)
            require(initial.read(private, size) == data, 'private OpenGL block bytes differ')

        physical, allocation_size = original_gem(initial, defaults_view['allocation'])
        if full_defaults:
            require(physical not in sources, 'GLES defaults alias another uniform allocation')
        sources.add(physical)
        offset, size = uint(defaults_view['offset']), uint(defaults_view['bytes'])
        require(4 <= size <= 4096 and size % 4 == offset % 4 == 0 and offset + size <= allocation_size,
                'invalid original OpenGL default index uniform window')
        physical += offset
        private = gl_uniform_snapshot(space, default_va, 31, stage, size)
        check_interval(physical, size)
        check_interval(private, size)
        data = initial.read(physical, size)
        if full_defaults:
            expected = struct.pack('<1024f', *(gl_default_uniform_word(stage, i) / 256 for i in range(1024)))
            require(offset == 0 and data == expected and initial.read(private, size) == expected,
                    'GLES combined default array differs from the stage upload')
        else:
            require(data[:4] == struct.pack('<I', 1023) and initial.read(private, size) == data,
                    'dynamic OpenGL block index was not preserved in the default uniform snapshot')
    return sources


def gl_instanced_vertices():
    points = ((2, 2), (-1, -1), (-0.5, -1), (-1, 1), (-1, 1), (-0.5, -1), (-0.5, 1), (3, 3))
    return struct.pack('<32f', *(value for x, y in points for value in (x, y, 0, 1)))


def public_gl_sample_job(initial, description, capture_data, observed_profile, draw_count, *,
                         owner_profile, samples, epoch=1, draw_height=4, draw_width=4, layers=1):
    command, registers, writable = capture(capture_data, observed_profile, owner_profile=owner_profile)
    space, job, get = public_sample_frame(initial, description, registers, draw_count, samples=samples,
                                         epoch=epoch, draw_height=draw_height, draw_width=draw_width, layers=layers)
    return command, space, job, get, writable


def public_sample_frame(initial, description, registers, draw_count, *, samples, epoch=1,
                        draw_height=4, draw_width=4, layers=1):
    require(registers[0x14c] == registers[0x150], 'OpenGL multisample command changed its address space')
    space = AddressSpace(initial, description, registers[0x14c])
    job = space.read(registers[0xf4], 512)
    require(struct.unpack_from('<3I', job) == (0x474e4a02, 512, 2) and
            struct.unpack_from('<I', job, 17 * 4)[0] == draw_count and
            struct.unpack_from('<3I', job, 24 * 4) == (1, epoch, epoch),
            'wrong original OpenGL draw or resolve job')
    frame = space.read(struct.unpack_from('<I', job, 21 * 4)[0], 2048)
    catalog = fields(ROOT / 'driver/opengpu_native_layered_abi.h', 'OPENGPU_NATIVE_LAYERED_FRAME_')

    def get(name):
        return field(frame, catalog, name)

    require(struct.unpack_from('<3I', frame) == (0x474e4603, 2048, 3) and
            get('LAYERED_LAYERS') == layers and get('FRAME_BINS_BINS_TILECOUNT') == 1 and
            get('FRAME_IMAGE_PIXELS_COLORS_SAMPLEMODE') == samples.bit_length() - 1 and
            (get('FRAME_BINS_PRODUCER_SCREENWIDTH'), get('FRAME_BINS_PRODUCER_SCREENHEIGHT')) ==
            (draw_width, draw_height if draw_count else 3), 'wrong OpenGL multisample frame extent or sample count')
    return space, job, get


def public_multisample_writable(space, writable, base, limit):
    size = limit - base
    require(0 < size <= 1 << 24, 'invalid OpenGL multisample view extent')
    physical = space.physical(base, size, writable=True)
    require(any(a <= physical and physical + size <= b for a, b in writable),
            'missing OpenGL multisample write authority')
    return physical, physical + size


def public_multisample_pixels(clear, shade, stencil=False):
    # Mesa inverts the first bit for 0.25 coverage at 4x. Alpha 0.75
    # intersects 1110 with 0111. Column 0 discards. The stencil case also
    # rejects columns 1 and 2 in the stencil and depth tests respectively.
    pixel = clear + shade + shade + clear
    first = 3 if stencil else 1
    return (clear * (4 * first) + pixel * (4 - first)) * 4


def public_dither_image(slot, enabled):
    """Four RGBA8 targets and D24S8. The shader constants are exact multiples of 1/256."""
    require(type(enabled) is bool and 0 <= slot <= 4, 'invalid GLES dither selection')
    ranks = (0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5)
    components = (63, 128, 192, 192)
    order = ((0, 1, 2, 3), (1, 2, 0, 3), (2, 0, 1, 3), (3, 2, 0, 1))
    clear = bytes(4) if slot < 4 else struct.pack('<I', 0x5affffff)
    result = bytearray()
    for pixel, rank in enumerate(ranks):
        if pixel % 4 == 0:
            result.extend(clear * 4)
            continue
        if slot < 4:
            def quantize(value):
                if enabled:
                    return (value * 255 + (2 * rank + 1) * 8) // 256
                return round(value * 255 / 256)
            value = bytes(quantize(components[index]) for index in order[slot])
        else:
            value = struct.pack('<I', 0x5a800000)
        # Inverted sample coverage excludes sample 0. Alpha 0.75 excludes sample 3.
        result.extend(clear + value + value + clear)
    return bytes(result)


def public_multisample_stencil(complete):
    clear = (0x5affffff, 0x41ffffff, 0x5a400000, 0x5affffff)
    if not complete:
        return b''.join(struct.pack('<I', pixel) * 4 for pixel in clear) * 4
    front = (clear[0], 0x4affffff, 0x5b400000, 0x55800000)
    back = (clear[0], 0xb1ffffff, 0x0a400000, 0xba800000)
    return b''.join(struct.pack('<4I', old, new, new, old)
                    for row in (front, front, back, back) for old, new in zip(clear, row, strict=True))


def public_center_pixel(slot, x, y):
    if y == 0 or x not in (1, 2):
        return struct.pack('<I', 0x5affffff) if slot == 4 else bytes(4)
    if slot == 4:
        # The pixel centers are at 1.5 and 2.5. Quantize z=0.25+x/8
        # to D24 and increment the original stencil byte once.
        depth = round((0.25 + (x + 0.5) / 8) * 0xffffff)
        return struct.pack('<I', 0x5b000000 | depth)
    return bytes(((96 if x == 1 else 159, 0, 0, 64), (0, 255, 0, 64),
                  (0, 0, 255, 128), (255, 255, 255, 255))[slot])


PUBLIC_GL_COLOR_TEXELS = tuple(bytes(pixel) for pixel in (
    (255, 0, 0, 255), (0, 255, 0, 255), (0, 0, 255, 255), (0, 255, 255, 255)))
PUBLIC_GL_D16_TEXELS = (0, 65535, 0x8080, 0x4040)


def public_gl_textured_pixel(slot, x, y):
    texel = (y // 2) * 2 + (x // 2)
    r, g, b, alpha = PUBLIC_GL_COLOR_TEXELS[texel]
    d = PUBLIC_GL_D16_TEXELS[texel] // 257
    return (bytes((r, g, b, alpha)), bytes((d, d, d, 255)), bytes((b, g, r, 255)),
            bytes((d, r, g, 255)), struct.pack('<I', 0x5a800000))[slot]


def public_gl_sample_rate_pixel(slot, samples):
    positions = {1: ((2, 2),), 2: ((1, 1), (3, 3)), 4: ((1, 1), (3, 1), (1, 3), (3, 3))}
    outputs = ((0, 1, 2, 3), (2, 0, 1, 3), (1, 2, 0, 3), (3, 0, 1, 2))
    pixel = bytearray()
    for sample, (x, y) in enumerate(positions[samples]):
        if not (0b0101 & (1 << sample)):
            pixel.extend(struct.pack('<I', 0x5affffff) if slot == 4 else bytes(4))
        elif slot == 4:
            pixel.extend(struct.pack('<I', 0x5a800000))
        else:
            components = (x * 2, y * 2, sample + samples, 8)
            pixel.extend(round(components[index] * 255 / 8) for index in outputs[slot])
    return bytes(pixel)


def resolve_rgba8_pixel(pixel, samples):
    return bytes((sum(pixel[channel::4]) + samples // 2) // samples for channel in range(4))


def public_gl_sample_rate_resolve_pixel(samples):
    return resolve_rgba8_pixel(public_gl_sample_rate_pixel(0, samples), samples)


def public_gles_interpolation_pixel(slot, x, y, samples):
    # The triangle has window vertices (5/8, 0), (4, 0) and (5/8, 4).
    # Centroid selects the first geometrically covered sample before the shader mask.
    locations = sample_locations(samples)
    covered = tuple(x + dx > .625 and 4 * (x + dx - .625) + 3.375 * (y + dy) < 13.5
                    for dx, dy in locations)
    pixel = bytearray()
    for sample, (dx, dy) in enumerate(locations):
        if not covered[sample] or not (0b1011 & (1 << sample)):
            pixel.extend(struct.pack('<I', 0x5affffff) if slot == 4 else bytes(4))
        elif slot == 4:
            pixel.extend(struct.pack('<I', 0x5a800000))
        else:
            cx, cy = locations[covered.index(True)]
            selected, _ = locations[sample ^ (samples - 1)]
            # The vertex shader's linear varying is the window coordinate divided by eight.
            color = (
                ((x + .5) / 8, (x + dx) / 8, (x + cx) / 8, 1),
                ((x + cx) / 8, (x + selected) / 8, (y + .3125 + dy * .5) / 8, 1),
                (dx, dy, (sample + samples) / 8, (1 << sample) / 16),
                ((y + .5) / 8, (y + dy) / 8, (y + cy) / 8, 1),
            )[slot]
            pixel.extend(round(component * 255) for component in color)
    return bytes(pixel)


PUBLIC_MINIMUM_SAMPLE_TESTS = ('minimum-zero', 'minimum-half')
PUBLIC_SAMPLE_TESTS = ('rate', 'interpolation', *PUBLIC_MINIMUM_SAMPLE_TESTS)


def public_gles_minimum_sample_pixel(slot, x, y, per_sample):
    if slot == 4:
        return struct.pack('<I', 0x5a800000) * 4
    locations = sample_locations(4) if per_sample else ((.5, .5),) * 4
    output = ((0, 1, 2, 3), (2, 0, 1, 3), (1, 2, 0, 3), (3, 0, 1, 2))[slot]
    pixel = bytearray()
    for dx, dy in locations:
        color = (((x + dx) / 4) ** 2, ((y + dy) / 4) ** 2, .25, 1)
        pixel.extend(round(color[channel] * 255) for channel in output)
    return bytes(pixel)


def public_gl_sample_test_image(slot, samples, sample_test):
    if sample_test == 'rate':
        return public_gl_sample_rate_pixel(slot, samples) * 16
    if sample_test == 'interpolation':
        return b''.join(public_gles_interpolation_pixel(slot, x, y, samples) for y in range(4) for x in range(4))
    require(sample_test in PUBLIC_MINIMUM_SAMPLE_TESTS and samples == 4, 'wrong public GLES minimum sample test')
    per_sample = sample_test == 'minimum-half'
    return b''.join(public_gles_minimum_sample_pixel(slot, x, y, per_sample) for y in range(4) for x in range(4))


def verify_public_gl_sample_count(initial, space, description, root, writable, samples):
    defaults = description['defaults']
    require(len(defaults) == 2 and defaults[0] is None, 'wrong OpenGL sample-count uniform stage')
    view = defaults[1]
    source, allocation = original_gem(initial, view['allocation'])
    offset, size = uint(view['offset']), uint(view['bytes'])
    require(20 <= size <= 4096 and offset % 4 == size % 4 == 0 and offset + size <= allocation,
            'wrong original gl_NumSamples uniform window')
    source += offset
    words = struct.unpack('<16I', space.read(root, 64))
    require(words[:13] == (0x47555201, 64, 1, *GALLIUM_SAMPLE_IDENTITY, 1, 0, 0, 0, 0, 0, 0) and
            words[14:] == (1, 0), 'wrong protected gl_NumSamples fragment uniform root')
    private = gl_uniform_snapshot(space, words[13], 31, 1, size)
    data = initial.read(source, size)
    require(data[16:20] == struct.pack('<I', samples) and initial.read(private, size) == data and
            all(end <= base or start >= base + size for base in (source, private) for start, end in writable),
            'OpenGL sample count or protected uniform permissions changed')


def verify_public_gl_texture_inputs(initial, space, writable, state, catalog, inputs):
    require(isinstance(inputs, list) and len(inputs) == 2 and
            field(state, catalog, 'fragment.resources.version') == 1,
            'OpenGL draw did not publish two original fragment textures')
    root_va = field(state, catalog, 'fragment.resources.address')
    root = struct.unpack('<32I', space.read(root_va, 128))
    require(root[:8] == (0x47585201, 128, 1, *GALLIUM_SAMPLE_IDENTITY, 1, 2) and
            root[8:18] == (root_va + 128, root_va + 256, 0, root_va + 256, root_va + 512, 0,
                           root_va + 512, 0, root_va + 640, 0) and not any(root[18:]),
            'wrong GXR1 identity or direct fragment table bounds')
    formats = set()
    for slot, view in enumerate(inputs):
        binding = struct.unpack('<16I', space.read(root[8] + slot * 64, 64))
        require(binding[:10] == (0x47584201, 64, 1, *GALLIUM_SAMPLE_IDENTITY, 1, slot, slot, slot) and
                not any(binding[10:]), 'invalid direct OpenGL sampler slot')
        image = struct.unpack('<32I', space.read(root[11] + slot * 128, 128))
        image_format = image[8]
        require(image[:8] == (0x47584901, 128, 1, *GALLIUM_SAMPLE_IDENTITY, slot, 0) and
                image_format in (3, 49) and image_format not in formats and image[9:15] == (0, 0, 2, 2, 1, 1),
                'wrong original OpenGL RGBA8 or D16 image')
        formats.add(image_format)
        sampler = struct.unpack('<16I', space.read(root[14] + slot * 64, 64))
        require(sampler[:12] == (0x47585301, 64, 1, *GALLIUM_SAMPLE_IDENTITY, slot, 0, 0, 1, 1, 0) and
                sampler[14:] == (0, 0), 'wrong OpenGL nearest/clamp sampler')
        level = struct.unpack('<32I', space.read(image[19], 128))
        texel_bytes = 4 if image_format == 3 else 2
        rows = (b''.join(PUBLIC_GL_COLOR_TEXELS[:2]), b''.join(PUBLIC_GL_COLOR_TEXELS[2:])) if texel_bytes == 4 else (
            struct.pack('<2H', *PUBLIC_GL_D16_TEXELS[:2]), struct.pack('<2H', *PUBLIC_GL_D16_TEXELS[2:]))
        pitch = 8 if texel_bytes == 4 else 64
        extent = pitch + 2 * texel_bytes
        start, size = original_gem(initial, view['allocation'])
        offset = uint(view['offset'])
        require(offset + extent <= size and uint(view['bytes']) == extent and
                all(b <= start or a >= start + size for a, b in writable),
                'OpenGL texture source extent or original GEM permissions changed')
        base = image[15]
        require(image[16:18] == (base + extent, 0) and
                level[:9] == (0x47584c01, 128, 1, *GALLIUM_SAMPLE_IDENTITY, 0, 0, 0) and
                level[9:19] == (base, base + extent, 0, base, 2, 2, 1, 1, pitch, 0) and
                level[24] == texel_bytes and space.physical(base, extent) == start + offset,
                'protected texture level did not retain the original read-only view')
        for y, row in enumerate(rows):
            require(space.read(base + y * pitch, len(row)) == row,
                    'original OpenGL texture upload changed')


def public_gl_draw_inputs(initial, space, writable, description, programs, vertex, fragment_pc, vertices,
                          *, vertex_offset=64, vertex_stride=16, index_format=0, base_vertex=0,
                          index_count=None, position_count=None, restart=False, instances=1,
                          instance_data=None, instance_divisor=1, components=4, first_vertex=0,
                          instance_stride=16, instance_format=0, attr_format=0, attr_elem_bytes=4,
                          first_index=0, instance_offset=None, attribute2_data=None,
                          attribute2_stride=16, attribute2_format=0, short_vertex_bytes=0):
    instance_offset = vertex_offset if instance_offset is None else instance_offset
    count = vertex('INPUT_COUNT')
    index_count = count if index_count is None else index_count
    position_count = count if position_count is None else position_count
    slots = 3 if attribute2_data is not None else (1 if instance_data is None else 2)
    require(vertex('ATTRIBUTESLOTS') == slots and count == index_count and count and
            0 <= short_vertex_bytes < attr_elem_bytes * components and
            len(vertices) + short_vertex_bytes == (position_count - 1) * vertex_stride + attr_elem_bytes * components and
            vertex('INPUT_FIRSTVERTEX') == first_vertex and vertex('INPUT_BASEVERTEX') == base_vertex and
            vertex('INPUT_FIRSTINDEX') == first_index and
            vertex('INPUT_RESTART') == restart and vertex('INPUT_INSTANCES') == instances and
            vertex('INPUT_INDEXFORMAT') == index_format and
            vertex('INPUT_ATTRIBUTES0_ENABLED') == 1 and vertex('INPUT_ATTRIBUTES0_COMPONENTS') == components and
            vertex('INPUT_ATTRIBUTES0_BINDINGINDEX') == 0 and
            vertex('INPUT_ATTRIBUTES0_FORMAT') == attr_format and
            vertex('INPUT_ATTRIBUTES0_OFFSET') == 0 and vertex('INPUT_BINDINGS0_STRIDE') == vertex_stride,
            'wrong original OpenGL vertex input')
    if instance_data is not None:
        require(vertex('INPUT_ATTRIBUTES1_ENABLED') == 1 and vertex('INPUT_ATTRIBUTES1_COMPONENTS') == 4 and
                vertex('INPUT_ATTRIBUTES1_BINDINGINDEX') == 1 and
                vertex('INPUT_ATTRIBUTES1_FORMAT') == instance_format and
                vertex('INPUT_ATTRIBUTES1_OFFSET') == 0 and vertex('INPUT_BINDINGS0_DIVISOR') == 0 and
                vertex('INPUT_BINDINGS1_STRIDE') == instance_stride and
                vertex('INPUT_BINDINGS1_DIVISOR') == instance_divisor,
                'wrong original OpenGL divisor attribute input')
    if attribute2_data is not None:
        require(vertex('INPUT_ATTRIBUTES2_ENABLED') == 1 and vertex('INPUT_ATTRIBUTES2_COMPONENTS') == 4 and
                vertex('INPUT_ATTRIBUTES2_BINDINGINDEX') == 2 and
                vertex('INPUT_ATTRIBUTES2_FORMAT') == attribute2_format and
                vertex('INPUT_ATTRIBUTES2_OFFSET') == 0 and
                vertex('INPUT_BINDINGS2_STRIDE') == attribute2_stride and
                vertex('INPUT_BINDINGS2_DIVISOR') == 0,
                'wrong original OpenGL third attribute input')

    def original_read(allocation, offset, data):
        start, size = original_gem(initial, allocation)
        require(offset + len(data) <= size and initial.read(start + offset, len(data)) == data and
                all(b <= start or a >= start + size for a, b in writable),
                'OpenGL original shader or vertex source changed bytes or permissions')
        return start + offset

    require(len(programs) == len(description['programs']) == 2 and len(description['bindings']) == slots,
            'missing original OpenGL programs or vertex buffer')
    for code, view, pc in zip(programs, description['programs'], (vertex('SHADERPC'), fragment_pc), strict=True):
        require(0 < len(code) == view['codeBytes'] <= 2048 and len(code) % 4 == view['entry'] == 0,
                'wrong original OpenGL program view')
        original_read(view['allocation'], uint(view['offset']), code)
        require(initial.read(space.physical(pc, len(code), executable=True), len(code)) == code,
                'protected RX does not contain the original OpenGL program')
    base = vertex('INPUT_BINDINGS0_BASE')
    require(vertex('INPUT_BINDINGS0_LIMIT') == base + len(vertices) and
            space.physical(base, len(vertices)) ==
            original_read(description['bindings'][0], vertex_offset, vertices),
            'protected draw moved the original OpenGL vertices')
    if instance_data is not None:
        ibase = vertex('INPUT_BINDINGS1_BASE')
        require(vertex('INPUT_BINDINGS1_LIMIT') == ibase + len(instance_data) and
                space.physical(ibase, len(instance_data)) ==
                original_read(description['bindings'][1], instance_offset, instance_data),
                'protected draw moved the original OpenGL instance offsets or attributes')
    if attribute2_data is not None:
        abase = vertex('INPUT_BINDINGS2_BASE')
        require(vertex('INPUT_BINDINGS2_LIMIT') == abase + len(attribute2_data) and
                space.physical(abase, len(attribute2_data)) ==
                original_read(description['bindings'][2], vertex_offset, attribute2_data),
                'protected draw moved the original OpenGL third attribute')


def public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, pixels):
    work = [(get(prefix + 'BASE'), get(prefix + 'LIMIT')) for prefix in
            ('FRAME_BINS_PRODUCER_ARENA_', 'FRAME_BINS_BINS_POOL_', *(f'FRAME_SCRATCH{i}_' for i in range(4)))]
    work.extend(((get('FRAME_BINS_BINS_DIRECTORYBASE'), get('FRAME_BINS_BINS_DIRECTORYLIMIT')),
                 (vertex('SCRATCH_BASE'), vertex('SCRATCH_LIMIT'))))
    completion_va = struct.unpack_from('<I', job, 48 * 4)[0]
    work.append((completion_va, completion_va + 16384))
    allowed = pixels + [public_multisample_writable(space, writable, a, b) for a, b in work]
    if returned is not None:
        verify_sample_completion(returned.read(allowed[-1][0], 16384),
            {'commandId': command, 'status': 0, 'issuedDraws': 1, 'completedDraws': 1,
             'frame.draws': 1, 'frame.images.images.tiles': 1, 'frame.images.images.status': 0,
             'frame.images.images.faultValid': 0})
        verify_guards(initial, returned, allowed)


def verify_gallium_color_output(initial, returned, description, command, space, job, get, vertex, writable,
                                *, color_format, clear, pixels):
    color_images = description['images']
    require(len(color_images) == 3 and color_images[1:] == [None, None], 'wrong ordinary color framebuffer')
    physical, allocation = original_gem(initial, color_images[0])
    target = 'FRAME_IMAGE_VIEWS0_'
    require(get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT') == color_format and
            get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_CHANNELMASK') == 15 and get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 0 and
            tuple(get(target + name) for name in ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'STORE')) == (4, 4, 64, 1) and
            allocation >= 256 and public_multisample_writable(space, writable,
                get(target + 'BASE'), get(target + 'LIMIT')) == (physical, physical + 256) and
            initial.read(physical, 256) == clear * 16, 'wrong original color attachment for ordinary draw')
    if returned is not None:
        require(returned.read(physical, 256) == pixels, 'ordinary draw returned the wrong color pixels')
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable,
                              [(physical, physical + 256)])


def verify_gallium_texture_output(initial, returned, description, command, space, job, get, vertex, writable,
                                   expected_color):
    verify_gallium_color_output(initial, returned, description, command, space, job, get, vertex, writable,
        color_format=35, clear=struct.pack('<4f', .25, .5, .75, 1), pixels=struct.pack('<4f', *expected_color) * 16)


def verify_gallium_integer_shader(initial, returned, description, programs, capture_data, observed_profile,
                                  *, owner_profile, version, pixels):
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data, observed_profile, 1,
        owner_profile=owner_profile, samples=1)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    require(tuple(field(state, sc, name) for name in
        ('fragment.version', 'fragment.sampleMode', 'fragment.colorMask')) == (version, 0, 1),
        'wrong fragment state for the original integer shader')
    triangle = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    verify_gallium_draw_inputs(initial, description, programs, space, writable, vertex,
                               field(state, sc, 'fragment.shaderPc'), triangle)
    verify_gallium_color_output(initial, returned, description, command, space, job, get, vertex, writable,
        color_format=26, clear=struct.pack('<4I', 7, 11, 13, 17), pixels=pixels)
    return command


def verify_gallium_extended_multiply(initial, returned, description, programs, capture_data, observed_profile,
                                    *, owner_profile):
    mask = (1 << 32) - 1
    row = bytearray()
    for x in range(4):
        unsigned_product = (mask - x) * ((1 << 31) + 4 + x)
        signed_product = (x + 1 - (1 << 31)) * ((x - 2) * (1 << 16))
        row.extend(struct.pack('<4I', unsigned_product >> 32, unsigned_product & mask,
                               (signed_product >> 32) & mask, signed_product & mask))
    return verify_gallium_integer_shader(initial, returned, description, programs, capture_data, observed_profile,
                                         owner_profile=owner_profile, version=4, pixels=row * 4)


def verify_gallium_half_packing(initial, returned, description, programs, capture_data, observed_profile,
                               *, owner_profile):
    # Column zero rounds to the largest positive subnormal and the largest
    # finite negative magnitude. The next column hits the two midpoints.
    row = struct.pack('<4I', 0xfbff03ff, 0x387fc000, 0xc77fe000, 0)
    row += b''.join(struct.pack('<4I', 0xfc000400, 0x38800000, 0xff800000, column)
                    for column in range(1, 4))
    return verify_gallium_integer_shader(initial, returned, description, programs, capture_data, observed_profile,
                                         owner_profile=owner_profile, version=4, pixels=row * 4)


def verify_gallium_normalized_packing(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile, stage, case):
    bits, signed = NORMALIZED_PACKING_FORMATS[case]
    mask = (1 << bits) - 1
    scale = mask >> signed
    # The first and last vertices both choose column two for the flat varying.
    columns = (2,) * 4 if stage == 'vertex' else range(4)
    row = bytearray()
    for column in columns:
        values = ((column - 1) / 2, 0.5, 1.5, -1.5)
        fields = [round(min(1, max(-1 if signed else 0, value)) * scale) & mask
                  for value in values[:32 // bits]]
        packed = sum(field << (bits * index) for index, field in enumerate(fields))
        if bits == 16:
            low = max(-32767, column - 32768) if signed else 32768 + column
            row.extend(struct.pack('<IffI', packed, low / scale, 32767 / scale, column))
        else:
            # The second byte is 0xff, which encodes -1 for SNORM and 255 for UNORM.
            row.extend(struct.pack('<I3f', packed, (1 << column) / scale, -1 / scale if signed else 1.0,
                                   1.0 if signed else 128 / scale))
    return verify_gallium_integer_shader(initial, returned, description, programs, capture_data, observed_profile,
                                         owner_profile=owner_profile, version=1 if stage == 'vertex' else 4,
                                         pixels=row * 4)


def arithmetic_pixel(case, column):
    if case == 'abs-sign':
        a, b = column - 3, column - 1
        result = (abs(a), abs(b), (a > 0) - (a < 0), (b > 0) - (b < 0))
    else:
        a, b = 0x7ffffffd + column, (0x80000001 if column % 2 == 0 else 0x7ffffffd)
        if case == 'carry-borrow':
            result = (a + b, (a + b) >> 32, a - b, int(a < b))
        else:
            require(case == 'minmax', 'unknown integer graphics case')
            signed = sorted((a, b), key=lambda x: x ^ 0x80000000)
            result = (*sorted((a, b)), *signed)
    return struct.pack('<4I', *(word & 0xffffffff for word in result))


def verify_gallium_arithmetic(initial, returned, description, programs, capture_data, observed_profile,
                              *, owner_profile, stage, case):
    # Both candidate provoking vertices have x = -1, giving column 2.
    columns = (2,) * 4 if stage == 'vertex' else range(4)
    row = b''.join(arithmetic_pixel(case, column) for column in columns)
    return verify_gallium_integer_shader(initial, returned, description, programs, capture_data, observed_profile,
                                         owner_profile=owner_profile, version=1 if stage == 'vertex' else 4,
                                         pixels=row * 4)


def verify_gallium_bitfields(initial, returned, description, programs, capture_data, observed_profile,
                             *, owner_profile, stage, case):
    def color(column):
        source = 0xf1234560 | column
        if case == 'fields':
            width = 8 + (column & 1)
            field, _, signed, _ = bitfield_results('bitfield-extract', source, source, column, width)
            inserted, _, _, _ = bitfield_results('bitfield-insert', source, 0xbb, column, width)
            return field, signed, inserted, column
        if case == 'reverse-count':
            reversed_bits, _, count, _ = bitfield_results('bitfield-reverse-count', source, source, 0, 0)
            return reversed_bits, count, source, column
        if case == 'find-lsb':
            index = (source & -source).bit_length() - 1
        else:
            bits = source ^ 0xffffffff if case == 'find-signed-msb' else source
            index = bits.bit_length() - 1
        return index, source, column, 0

    # Both the first and last provoking vertices of the original triangle have x = -1.
    columns = (2,) * 4 if stage == 'vertex' else range(4)
    row = b''.join(struct.pack('<4I', *(word & 0xffffffff for word in color(column))) for column in columns)
    return verify_gallium_integer_shader(initial, returned, description, programs, capture_data, observed_profile,
                                         owner_profile=owner_profile, version=1 if stage == 'vertex' else 4,
                                         pixels=row * 4)


def verify_gallium_sampler_index(initial, description, space, writable, address, selector):
    view = description['fragmentDefault']
    source, allocation = original_gem(initial, view['allocation'])
    size, offset = uint(view['bytes']), uint(view['offset'])
    require(size == 16 and offset + size <= allocation, 'wrong original sampler-index uniform extent')
    source += offset
    ident = GALLIUM_SAMPLE_IDENTITY
    uniforms = struct.unpack('<16I', space.read(address, 64))
    require(uniforms[:13] == (0x47555201, 64, 1, *ident, 1, 0, 0, 0, 0, 0, 0) and uniforms[14:] == (1, 0),
            'wrong fragment sampler-index uniform root')
    private = gl_uniform_snapshot(space, uniforms[13], 31, 1, size)
    data = initial.read(source, size)
    require(data[:4] == struct.pack('<I', selector) and initial.read(private, size) == data and private != source and
            all(b <= base or a >= base + size for base in (source, private) for a, b in writable),
            'protected sampler index differs from the original readonly uniform')


def verify_gallium_sampler_array(initial, returned, description, programs, capture_data, observed_profile,
                                 *, owner_profile, index, nested=False):
    slots = (6, 9) if nested else (0, 15)
    require(index in slots, 'wrong sampler-array test slot')
    selector = index
    if nested:
        row, column = divmod(index, 4)
        selector = 4 * column + row
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data, observed_profile, 1,
        owner_profile=owner_profile, samples=1)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    require(tuple(field(state, sc, name) for name in
        ('fragment.version', 'fragment.sampleMode', 'fragment.colorMask', 'fragment.resources.version',
         'fragment.uniforms.version')) == (4, 0, 1, 1, 1), 'wrong fragment sampler-array state')
    triangle = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    verify_gallium_draw_inputs(initial, description, programs, space, writable, vertex,
                               field(state, sc, 'fragment.shaderPc'), triangle)
    require(any(word & 0xfe00707f == (62 << 26) | (1 << 25) | 0x2b
                for word, in struct.iter_unpack('<I', programs[1])),
            'original fragment code has no native vector sampler selection')

    verify_gallium_sampler_index(initial, description, space, writable,
                                 field(state, sc, 'fragment.uniforms.address'), selector)
    ident = GALLIUM_SAMPLE_IDENTITY
    root_va = field(state, sc, 'fragment.resources.address')
    root = struct.unpack('<32I', space.read(root_va, 128))
    # Direct fragment snapshots extend through the highest bound slot.
    binding_count = slots[-1] + 1
    bindings = root_va + 128
    images = bindings + binding_count * 64
    samplers = images + binding_count * 128
    samplers_limit = samplers + binding_count * 64
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, binding_count) and
            root[8:18] == (bindings, images, 0, images, samplers, 0, samplers, 0, samplers_limit, 0) and
            not any(root[18:]) and all(space.read(bindings + slot * 64, 64) == bytes(64)
                                       for slot in range(binding_count) if slot not in slots),
            'GXR1 array bounds or unbound slots changed')
    inputs = description['textures']
    require(len(inputs) == 2, 'missing original sampler array views')
    for slot, rgba, view in zip(slots, ('ff0000ff', '0000ffff'), inputs, strict=True):
        binding = struct.unpack('<16I', space.read(bindings + slot * 64, 64))
        require(binding == (0x47584201, 64, 1, *ident, 1, slot, slot, slot, 0, 0, 0, 0, 0, 0),
                'wrong direct sampler array binding')
        sampler = struct.unpack('<16I', space.read(samplers + slot * 64, 64))
        require(sampler[:11] == (0x47585301, 64, 1, *ident, slot, 2, 0, 1, 1),
                'wrong sampler array endpoint filters or wrap')
        image = struct.unpack('<32I', space.read(images + slot * 128, 128))
        require(image[:15] == (0x47584901, 128, 1, *ident, slot, 0, 3, 0, 0, 2, 2, 1, 1),
                'wrong original sampler array endpoint image')
        base = image[15]
        level = struct.unpack('<32I', space.read(image[19], 128))
        physical, allocation = original_gem(initial, view['allocation'])
        offset = uint(view['offset'])
        require(view['bytes'] == 16 and offset + 16 <= allocation and image[16:18] == (base + 16, 0) and
                level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 16, 0, base, 2, 2, 1, 1, 8, 0) and
                level[24] == 4 and space.physical(base, 16) == physical + offset and
                space.read(base, 16) == bytes.fromhex(rgba) * 4 and
                all(b <= physical or a >= physical + allocation for a, b in writable),
                'sampler array endpoint lost its original readonly texels')

    expected = (1, 0, 0, 1) if index == slots[0] else (0, 0, 1, 1)
    verify_gallium_texture_output(initial, returned, description, command, space, job, get, vertex, writable, expected)
    return command


def verify_gallium_special_textures(initial, returned, description, programs, capture_data, observed_profile,
                                     *, owner_profile, packed_stencil=False):
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data, observed_profile, 1,
        owner_profile=owner_profile, samples=1)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    require(tuple(field(state, sc, name) for name in
        ('fragment.version', 'fragment.sampleMode', 'fragment.colorMask', 'fragment.resources.version')) == (4, 0, 1, 1),
        'wrong ordinary fragment state for special textures')
    triangle = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    verify_gallium_draw_inputs(initial, description, programs, space, writable, vertex,
                               field(state, sc, 'fragment.shaderPc'), triangle)
    functions = {word >> 26 for word, in struct.iter_unpack('<I', programs[1]) if word & 0x0200007f == 0x0200002b}
    require(({5} if packed_stencil else {4, 5, 6, 28, 29, 62}) <= functions,
            'original fragment code lost a special-texture operation')
    if not packed_stencil:
        require(field(state, sc, 'fragment.uniforms.version') == 1, 'missing original stencil array selector')
        verify_gallium_sampler_index(initial, description, space, writable,
                                     field(state, sc, 'fragment.uniforms.address'), 1)

    ident = GALLIUM_SAMPLE_IDENTITY
    slots = (0, 1, 2, 3) if packed_stencil else (0, 1, 2, 5)
    count = slots[-1] + 1
    stride = 64 if packed_stencil else 128
    root_va = field(state, sc, 'fragment.resources.address')
    root = struct.unpack('<32I', space.read(root_va, 128))
    bindings = root_va + 128
    images = bindings + count * 64
    samplers = images + count * 128
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, count) and
            root[8:18] == (bindings, images, 0, images, samplers, 0, samplers, 0, samplers + count * stride, 0) and
            not any(root[18:]) and all(space.read(bindings + slot * 64, 64) == bytes(64)
                                       for slot in range(count) if slot not in slots),
            'wrong GXR1 bounds or unbound slots for the four special textures')
    inputs = description['textures']
    require(len(inputs) == 4, 'missing original special-texture allocations')

    if packed_stencil:
        require(vertex('RESOURCES_VERSION') == 0 and vertex('RESOURCES_ADDRESS') == 0,
                'packed stencil unexpectedly bound vertex resources')
        require(inputs[0] == inputs[1] and inputs[2] == inputs[3] and
                inputs[0]['allocation'] != inputs[2]['allocation'],
                'depth and stencil views did not share each original packed attachment')
        d24, d32 = struct.pack('<I', 0x40ffffff), struct.pack('<2I', 0x3f000000, 0xa5b6c7c0)
        layouts = (
            (1, 52, 0, 2, 2, 2, 64, 128, 0, 0, 4, 128, 200, ((196, d24),)),
            (1, 93, 1, 2, 2, 2, 64, 128, 0, 0, 4, 128, 200, ((196, d24),)),
            (1, 53, 0, 2, 2, 2, 64, 128, 0, 0, 8, 128, 208, ((200, d32),)),
            (1, 94, 1, 2, 2, 2, 64, 128, 0, 0, 8, 128, 208, ((200, d32),)),
        )
        row = struct.pack('<4f', 1, 64, .5, 192) * 4
    else:
        buffer_bytes = 65536 * 12
        cube_last = (41 * 6 - 1) * 64
        sample_layer = (255 - 1) * 512
        sample_values = (2, 19, 36, 53)
        layouts = (
            (5, 33, 0, 1, 1, 1, 0, 0, 0, 0, 12, 4092, buffer_bytes,
             ((0, struct.pack('<3f', .25, 2, 3)), (buffer_bytes - 12, struct.pack('<3f', .75, 5, 6)))),
            (4, 3, 0, 1, 1, 41, 64, 64, 0, 0, 4, 384, cube_last + 4,
             ((cube_last, bytes((0, 255, 0, 255))),)),
            (7, 22, 1, 2, 2, 255, 64, 512, 4, 128, 4, 512, sample_layer + 3 * 128 + 72,
             tuple((sample_layer + sample * 128 + 68, bytes((0, 0, value, 255)))
                   for sample, value in enumerate(sample_values))),
            (1, 64, 1, 4, 4, 2, 64, 256, 0, 0, 1, 256, 452,
             ((448, bytes((44, 45, 46, 47))),)),
        )
        border = struct.unpack('<32I', space.read(samplers + 5 * stride, stride))
        require(border[:11] == (0x47585302, 128, 1, *ident, 10, 0, 0, 3, 1) and
                border[16:24] == (0, 0, 0, 0, 73, 0, 0, 0),
                'stencil gather lost its unsigned border sampler')
        require(space.read(samplers, stride) == bytes(stride), 'buffer view acquired a sampler record')
        row = b''.join(struct.pack('<4f', value, 1, sample, stencil)
                       for value, sample, stencil in zip((.875, 1.375, .875, 1.375), sample_values, (73, 44, 45, 46)))

    def verify_view(stage, table, sampler_stride, slot, view, layout):
        (target, image_format, kind, width, height, layers, row_pitch, layer_pitch, samples, sample_pitch,
         texel_bytes, offset, extent, source_texels) = layout
        binding = struct.unpack('<16I', space.read(table[8] + slot * 64, 64))
        require(binding == (0x47584201, 64, 1, *ident, stage, slot, slot, slot * (sampler_stride // 64),
                            kind, target, 0, 0, 0, 0),
                'wrong direct special-texture binding')
        image = struct.unpack('<32I', space.read(table[11] + slot * 128, 128))
        base = image[15]
        level = struct.unpack('<32I', space.read(image[19], 128))
        buffer_layout = (extent // texel_bytes, extent, 0) if target == 5 else (0, 0, 0)
        require(image[:15] == (0x47584901, 128, 1, *ident, slot, target, image_format, 0, 0, width, height, 1, layers) and
                image[16:18] == (base + extent, 0) and image[28:31] == buffer_layout and
                level[:13] == (0x47584c01, 128, 1, *ident, 0, target, 0, base, base + extent, 0, base) and
                level[13:28] == (width, height, 1, layers, row_pitch, 0, 0, 0, layer_pitch, 0, 0,
                                 texel_bytes, *buffer_layout) and level[30:32] == (samples, sample_pitch),
                'wrong protected special-texture layout')
        physical, allocation = original_gem(initial, view['allocation'])
        require(uint(view['offset']) == offset and uint(view['bytes']) == extent and offset + extent <= allocation and
                all(b <= physical or a >= physical + allocation for a, b in writable) and
                space.physical(base, extent) == physical + offset and
                all(space.read(base + selected, len(data)) == data for selected, data in source_texels),
                'special-texture binding lost its original read-only GEM range or texels')

    for slot, view, layout in zip(slots, inputs, layouts, strict=True):
        verify_view(1, root, stride, slot, view, layout)

    if not packed_stencil:
        vertex_functions = {word >> 26 for word, in struct.iter_unpack('<I', programs[0])
                            if word & 0x0200007f == 0x0200002b}
        vertex_va = vertex('RESOURCES_ADDRESS')
        require({5, 6} <= vertex_functions and vertex('RESOURCES_VERSION') == 1 and vertex_va != root_va,
                'original vertex code lacks a separately bound buffer query and fetch')
        vertex_root = struct.unpack('<32I', space.read(vertex_va, 128))
        require(vertex_root[:8] == (0x47585201, 128, 1, *ident, 0, 1) and
                vertex_root[8:18] == (vertex_va + 128, vertex_va + 192, 0,
                                      vertex_va + 192, vertex_va + 320, 0, 0, 0, 0, 0) and
                not any(vertex_root[18:]), 'wrong buffer-only vertex texture table')
        verify_view(0, vertex_root, 64, 0, inputs[0], layouts[0])

    verify_gallium_color_output(initial, returned, description, command, space, job, get, vertex, writable,
        color_format=35, clear=struct.pack('<4f', .25, .5, .75, 1), pixels=row * 4)
    return command


def verify_gallium_rendered_msaa(initial, returned, description, programs, capture_data, observed_profile,
                                 *, owner_profile, samples, original_attachment=None):
    require(samples in (2, 4), 'wrong rendered multisample array sample count')
    sampling = original_attachment is not None
    epoch = 2 if sampling else 1
    frame_samples = 1 if sampling else samples
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data,
        observed_profile, 1, owner_profile=owner_profile, samples=frame_samples, epoch=epoch)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    require(tuple(field(state, sc, name) for name in
        ('fragment.version', 'fragment.sampleMode', 'fragment.colorMask', 'fragment.resources.version')) ==
        (4 if sampling else 6, frame_samples.bit_length() - 1, 1, int(sampling)),
        'wrong fragment state for rendering or sampling a multisample array')
    bindings, colors, index = description['bindings'], description['colors'], description['indexView']
    require(len(bindings) == len(colors) == 1 and (index['offset'], index['bytes']) == (2, 6),
            'wrong original multisample array draw bindings')
    triangle = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    inputs = dict(description, vertex=bindings[0], indices=index['allocation'])
    verify_gallium_draw_inputs(initial, inputs, programs, space, writable, vertex,
                               field(state, sc, 'fragment.shaderPc'), triangle)

    # For sample IDs 0–3, the first draw writes RGB (sample ID / 4, 0, 1).
    red = (0, 64, 128, 191)
    pixel = b''.join(bytes((r, 0, 255, 255)) for r in red[:samples])
    row_bytes, pitch, layer = 4 * len(pixel), 64, 256
    extent = 3 * pitch + row_bytes
    if not sampling:
        allocation, size = original_gem(initial, colors[0])
        start, end = allocation + 2 * layer, allocation + 2 * layer + extent
        view = 'FRAME_IMAGE_VIEWS0_'
        require(get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT') == 3 and
                get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_CHANNELMASK') == 15 and
                get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 0 and end <= allocation + size and
                tuple(get(view + name) for name in ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'STORE')) ==
                (4, 4, pitch, 1) and public_multisample_writable(space, writable,
                    get(view + 'BASE'), get(view + 'LIMIT')) == (start, end),
                'multisample draw lost its original RGBA8 attachment layer or pitch')
        for y in range(4):
            row = start + y * pitch
            require(initial.read(row, row_bytes) == bytes((64, 128, 191, 255)) * (4 * samples),
                    'wrong initial clear values in the original multisample layer')
            if returned is not None:
                require(returned.read(row, pitch) == pixel * 4 + initial.read(row + row_bytes, pitch - row_bytes),
                        'multisample array draw returned the wrong samples or changed row padding')
        public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, [(start, end)])
        return command

    identity = (1, epoch, epoch)
    require(sum(word & 0xfe00007f == (29 << 26) | (1 << 25) | 0x2b
                for word, in struct.iter_unpack('<I', programs[1])) >= 3,
            'sampling draw omitted a native multisample fetch')
    texture = description['colorTexture']
    physical, size = original_gem(initial, original_attachment)
    require(texture['allocation'] == original_attachment and
            (texture['offset'], texture['bytes']) == (layer, layer + extent) and 2 * layer + extent <= size and
            all(b <= physical or a >= physical + size for a, b in writable),
            'multisample texture did not retain a read-only range of the original attachment')
    root_va = field(state, sc, 'fragment.resources.address')
    root = struct.unpack('<32I', space.read(root_va, 128))
    bindings = root_va + 128
    images = bindings + 2 * 64
    samplers = images + 2 * 128
    require(root[:8] == (0x47585201, 128, 1, *identity, 1, 2) and
            root[8:18] == (bindings, images, 0, images, samplers, 0, samplers, 0, samplers + 2 * 64, 0) and
            not any(root[18:]), 'wrong GXR1 multisample descriptor ranges')
    binding = struct.unpack('<16I', space.read(bindings, 64))
    require(binding == (0x47584201, 64, 1, *identity, 1, 0, 0, 0, 0, 7, 0, 0, 0, 0),
            'wrong multisample array binding')
    image = struct.unpack('<32I', space.read(images, 128))
    base = image[15]
    limit = base + layer + extent
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[:15] == (0x47584901, 128, 1, *identity, 0, 7, 3, 0, 0, 4, 4, 1, 2) and
            image[16:18] == (limit, 0) and
            level[:19] == (0x47584c01, 128, 1, *identity, 0, 7, 0, base, limit, 0, base, 4, 4, 1, 2, pitch, 0) and
            level[21] == layer and level[24] == 4 and level[30:32] == (samples, 0) and
            space.physical(base, layer + extent) == physical + layer and
            all(space.read(base + layer + row * pitch, row_bytes) == pixel * 4 for row in range(4)),
            'multisample texture changed the original interleaved layout or device-written samples')

    planar, = description['textures']
    planar_phys, planar_size = original_gem(initial, planar['allocation'])
    require(planar['allocation'] != original_attachment and (planar['offset'], planar['bytes']) == (0, 200) and
            planar_size >= 200 and all(b <= planar_phys or a >= planar_phys + planar_size for a, b in writable),
            'planar samples lost their separate read-only original allocation')
    binding = struct.unpack('<16I', space.read(bindings + 64, 64))
    require(binding == (0x47584201, 64, 1, *identity, 1, 1, 1, 1, 0, 6, 0, 0, 0, 0),
            'wrong planar multisample binding')
    image = struct.unpack('<32I', space.read(images + 128, 128))
    base = image[15]
    limit = base + 200
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[:15] == (0x47584901, 128, 1, *identity, 1, 6, 3, 0, 0, 2, 2, 1, 1) and
            image[16:18] == (limit, 0) and
            level[:19] == (0x47584c01, 128, 1, *identity, 0, 6, 0, base, limit, 0, base, 2, 2, 1, 1, 64, 0) and
            not level[21] and level[24] == 4 and level[30:32] == (2, 128) and
            space.physical(base, 200) == planar_phys and space.read(base, 4) == b'\xa5' * 4 and
            space.read(base + 196, 4) == bytes((0, 0, 211, 255)),
            'planar multisample texture changed its original stride or selected texel')

    defaults = description['defaults']
    require(len(defaults) == 2 and defaults[0] is None, 'wrong final sample uniform stage')
    view = defaults[1]
    source, allocation = original_gem(initial, view['allocation'])
    offset, size = uint(view['offset']), uint(view['bytes'])
    require(size in (4, 16) and offset + size <= allocation, 'wrong final sample uniform range')
    source += offset
    uniforms = struct.unpack('<16I', space.read(field(state, sc, 'fragment.uniforms.address'), 64))
    require(uniforms[:13] == (0x47555201, 64, 1, *identity, 1, 0, 0, 0, 0, 0, 0) and uniforms[14:] == (1, 0),
            'wrong final sample uniform root')
    private = gl_uniform_snapshot(space, uniforms[13], 31, 1, size, identity=identity)
    expected_index = struct.pack('<I', samples - 1) + bytes(size - 4)
    require(initial.read(source, size) == initial.read(private, size) == expected_index and private != source and
            all(b <= start or a >= start + size for start in (source, private) for a, b in writable),
            'final sample did not come from the original read-only uniform')
    verify_gallium_texture_output(initial, returned, {'images': [colors[0], None, None]},
        command, space, job, get, vertex, writable, (0, red[samples - 1] / 255, 211 / 255, 1))
    return command


def verify_cube_array_backing(memory, physical, selected_pixel):
    expected = bytearray()
    for mip, size in enumerate((8, 4)):
        for face in range(12):
            pixel = bytes((21 + 7 * face + 48 * mip, 32 + 9 * face + 64 * mip, 48 + 11 * face + 32 * mip, 255))
            if mip == 1 and face == 9:
                pixel = selected_pixel
            expected.extend((pixel * size + bytes([0xa5]) * (64 - 4 * size)) * size)
    require(memory.read(physical, len(expected)) == expected,
            'the cube-array face, its neighbors, mip data or row padding changed')


def verify_gallium_rendered_cube_array(initial, returned, description, programs, capture_data, observed_profile,
                                       *, owner_profile, original_attachment=None):
    sampling = original_attachment is not None
    epoch = 2 if sampling else 1
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data,
        observed_profile, 1, owner_profile=owner_profile, samples=1, epoch=epoch)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    require(tuple(field(state, sc, name) for name in
        ('fragment.version', 'fragment.sampleMode', 'fragment.colorMask', 'fragment.resources.version')) ==
        (4 if sampling else 1, 0, 1, int(sampling)), 'wrong cube-array fragment state')
    bindings, colors, index = description['bindings'], description['colors'], description['indexView']
    require(len(bindings) == len(colors) == 1 and (index['offset'], index['bytes']) == (2, 6),
            'wrong original cube-array draw bindings')
    triangle = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    verify_gallium_draw_inputs(initial, dict(description, vertex=bindings[0], indices=index['allocation']),
                               programs, space, writable, vertex, field(state, sc, 'fragment.shaderPc'), triangle)

    physical, size = original_gem(initial, original_attachment if sampling else colors[0])
    require(size >= 9216, 'the original cube-array GEM is undersized')
    shaded = bytes((255, 0, 64, 255))
    verify_cube_array_backing(initial, physical, shaded if sampling else bytes((64, 128, 191, 255)))
    if not sampling:
        start = physical + 6144 + 9 * 256
        end = start + 3 * 64 + 16
        target = 'FRAME_IMAGE_VIEWS0_'
        require(get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT') == 3 and
                get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_CHANNELMASK') == 15 and
                get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 0 and
                tuple(get(target + name) for name in ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'STORE')) ==
                (4, 4, 64, 1) and public_multisample_writable(space, writable,
                    get(target + 'BASE'), get(target + 'LIMIT')) == (start, end),
                'the draw lost the original cube-array face attachment or its pitch')
        if returned is not None:
            verify_cube_array_backing(returned, physical, shaded)
        public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, [(start, end)])
        return command

    view = description['colorTexture']
    require(view['allocation'] == original_attachment and (view['offset'], view['bytes']) == (0, 9168) and
            all(end <= physical or start >= physical + size for start, end in writable),
            'the sampling draw did not retain the original read-only cube-array GEM')
    identity = (1, epoch, epoch)
    root = struct.unpack('<32I', space.read(field(state, sc, 'fragment.resources.address'), 128))
    require(root[:8] == (0x47585201, 128, 1, *identity, 1, 1), 'wrong cube-array texture table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding == (0x47584201, 64, 1, *identity, 1, 0, 0, 0, 0, 4, 0, 0, 0, 0),
            'wrong protected cube-array binding')
    image = struct.unpack('<32I', space.read(root[11], 128))
    base = image[15]
    limit = base + 9168
    require(image[:18] == (0x47584901, 128, 1, *identity, 0, 4, 3, 0, 1, 8, 8, 1, 2, base, limit, 0) and
            space.physical(base, 9168) == physical, 'wrong protected cube-array image view')
    for mip, (extent, offset) in enumerate(((8, 0), (4, 6144))):
        level = struct.unpack('<32I', space.read(image[19] + mip * 128, 128))
        require(level[:25] == (0x47584c01, 128, 1, *identity, mip, 4, mip, base, limit, 0, base + offset,
                              extent, extent, 1, 2, 64, 0, 0, 0, extent * 64, 0, 0, 4),
                'wrong protected cube-array mip view')
    verify_gallium_texture_output(initial, returned, {'images': [colors[0], None, None]},
        command, space, job, get, vertex, writable, (1, 123 / 255, 147 / 255, .5))
    return command


def public_gles_textured_job(initial, description, programs, capture_data, observed_profile, owner_profile, *,
                             height=4, width=4, vertex_stride=16, color_mask=1, index_format=0,
                             base_vertex=0, index_count=None, position_count=None, restart=False,
                             instances=1, instance_data=None, instance_divisor=1, components=4, instance_stride=16,
                             instance_format=0, attr_format=0, attr_elem_bytes=4, first_index=0,
                             binding_offset=0, pad_position=None, first_vertex=0,
                             positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
                             instance_offset=None, attribute2_data=None, attribute2_stride=16,
                             attribute2_format=0, full_attributes=False, samples=1):
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data, observed_profile, 1,
        owner_profile=owner_profile, samples=samples, draw_height=height, draw_width=width)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    require(tuple(field(state, sc, name) for name in ('fragment.version', 'fragment.sampleMode',
        'fragment.colorMask', 'fragment.resources.version')) == (4, samples.bit_length() - 1, color_mask, 1),
        'wrong textured fragment state')
    if isinstance(positions[0], (bytes, bytearray)):
        sep = b'\xa5' * (vertex_stride - len(positions[0]))
        vertices = sep.join(bytes(position) for position in positions)
    else:
        fmt = '<{}f'.format(len(positions[0]))
        sep = struct.pack(fmt, *pad_position) if pad_position is not None else \
            b'\xa5' * (vertex_stride - 4 * len(positions[0]))
        vertices = sep.join(struct.pack(fmt, *position) for position in positions)
    public_gl_draw_inputs(initial, space, writable, description, programs, vertex,
                          field(state, sc, 'fragment.shaderPc'), vertices, vertex_offset=binding_offset,
                          vertex_stride=vertex_stride, index_format=index_format,
                          base_vertex=base_vertex, index_count=index_count,
                          position_count=position_count, restart=restart, instances=instances,
                          instance_data=instance_data, instance_divisor=instance_divisor,
                          instance_stride=instance_stride, instance_format=instance_format,
                          attr_format=attr_format, attr_elem_bytes=attr_elem_bytes,
                          first_index=first_index,
                          components=components, first_vertex=first_vertex,
                          instance_offset=instance_offset,
                          attribute2_data=attribute2_data, attribute2_stride=attribute2_stride,
                          attribute2_format=attribute2_format) if not full_attributes else None
    root_va = field(state, sc, 'fragment.resources.address')
    root = struct.unpack('<32I', space.read(root_va, 128))
    return command, space, job, get, vertex, writable, root_va, root


def verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                        expected, *, height=4, width=4, depth_format=0, initial_rows=None,
                                        channel_mask=15):
    color = 'FRAME_IMAGE_PIXELS_COLORS_COLORS0_'
    view = 'FRAME_IMAGE_VIEWS0_'
    require(len(description['colors']) == 1, 'missing original GLES textured output')
    physical, size = original_gem(initial, description['colors'][0])
    extent = (height - 1) * 64 + 4 * width
    require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) == (1, 3, channel_mask, 0) and
            get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == depth_format and size >= extent and
            tuple(get(view + name) for name in ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE',
                                                'STORE')) == (width, height, 64, 1, 1, 1) and
            public_multisample_writable(space, writable, get(view + 'BASE'), get(view + 'LIMIT')) ==
            (physical, physical + extent), 'wrong GLES textured draw writable image')
    allowed = []
    for row in range(height):
        start = physical + row * 64
        allowed.append((start, start + 4 * width))
        expected_initial = (bytes(4 * width) if initial_rows is None else initial_rows[row])
        require(initial.read(start, 4 * width) == expected_initial, 'wrong initial GLES textured output row')
        if returned is not None:
            result = returned.read(start, 4 * width)
            expected_row = (expected[row * 4 * width:(row + 1) * 4 * width]
                            if isinstance(expected, bytes) else expected[row])
            require(result == expected_row, f'wrong GLES textured output at row {row}: {result.hex()}')
    if depth_format:
        # The depth attachment is a stored writable image: the rasterizer
        # writes fragment depths there, so its view is an allowed output
        # range for completion guards rather than untouched backing.
        allowed.append(public_multisample_writable(space, writable, get('FRAME_IMAGE_VIEWS4_BASE'),
                                                   get('FRAME_IMAGE_VIEWS4_LIMIT')))
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)


def verify_public_gles_stencil_draw(initial, returned, description, programs, capture_data, observed_profile,
                                    *, owner_profile, scissored_clear=False, array=False):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    inputs = description['textures']
    target, layers = (1, 2) if array else (0, 1)
    require(len(inputs) == 1 and root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and
            root[8:18] == (root_va + 128, root_va + 192, 0, root_va + 192, root_va + 320, 0,
                           root_va + 320, 0, root_va + 384, 0) and not any(root[18:]),
            'wrong protected standalone stencil descriptor bounds')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 1, target, 0, 0, 0, 0),
            'wrong unsigned integer stencil sampler binding')
    image = struct.unpack('<32I', space.read(root[11], 128))
    texel_bytes = {64: 1, 93: 4}.get(image[8])
    require(texel_bytes and image[:15] ==
            (0x47584901, 128, 1, *ident, 0, target, image[8], 0, 0, 2, 2, 1, layers),
            'wrong protected standalone stencil image')
    base, pitch, view = image[15], 64, inputs[0]
    layer_pitch = 2 * pitch if array else 0
    extent = layer_pitch + pitch + 2 * texel_bytes
    physical, size = original_gem(initial, view['allocation'])
    require(image[16:18] == (base + extent, 0) and view['offset'] + extent <= size and view['bytes'] == extent and
            space.physical(base, extent) == physical + view['offset'] and
            all(end <= physical or start >= physical + size for start, end in writable),
            'standalone stencil sampler lost its original read-only GEM')
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(level[:25] == (0x47584c01, 128, 1, *ident, 0, target, 0, base, base + extent, 0,
                           base, 2, 2, 1, layers, pitch, 0, 0, 0, layer_pitch, 0, 0, texel_bytes),
            'wrong standalone stencil level extent')
    data = (((3, 7), (11, 23 if scissored_clear else 19)),)
    if array:
        data += (((29, 47), (67, 89)),)
    for layer, rows in enumerate(data):
        for y, row in enumerate(rows):
            original = space.read(base + layer * layer_pitch + y * pitch, 2 * texel_bytes)
            require(tuple(original[texel_bytes - 1::texel_bytes]) == row, 'standalone stencil texels differ')
    pixels = tuple(data[0][y] + data[1][y] if array else
                   tuple(value for value in data[0][y] for _ in range(2)) for y in range(2))
    expected = tuple(b''.join(bytes((value, 0, 0, 255)) for value in row) for row in pixels)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       expected, height=2)
    return command


def verify_public_gles_stencil_raster(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, writable = public_gl_sample_job(
        initial, description, capture_data, observed_profile, 1, owner_profile=owner_profile, samples=1, draw_height=2)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    require(tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name)
                  for name in ('ENABLE', 'MINX', 'MINY', 'MAXX', 'MAXY')) == (1, 1, 0, 3, 2),
            'wrong stencil raster scissor')
    require(tuple(field(state, sc, 'tests.' + name) for name in ('depthEnable', 'depthWrite', 'stencilEnable'))
            == (0, 0, 1), 'wrong stencil-only raster test state')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (6, 37, 0xff, 0x3f, 0, 0, 2), f'wrong {face} stencil replacement')
    vertices = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    public_gl_draw_inputs(initial, space, writable, description, programs, vertex,
                          field(state, sc, 'fragment.shaderPc'), vertices, vertex_offset=0)
    require(len(description['colors']) == 2 and get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 4 and
            get('FRAME_IMAGE_PIXELS_DEPTH_LOADOP') == 0 and
            tuple(get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_' + name)
                  for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) == (1, 3, 15, 0),
            'wrong stencil raster attachments')
    stencil = ((3, 71, 139, 19), (67, 135, 203, 51))
    allowed = []
    for slot, allocation in zip((0, 4), description['colors'], strict=True):
        start, size = original_gem(initial, allocation)
        view = f'FRAME_IMAGE_VIEWS{slot}_'
        pitch = get(view + 'ROWPITCH')
        extent = pitch + 16
        require(pitch == 64 and extent <= size and
                tuple(get(view + name) for name in ('IMAGEWIDTH', 'IMAGEHEIGHT', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 2, 1, 1, 1) and public_multisample_writable(space, writable, get(view + 'BASE'),
                    get(view + 'LIMIT')) == (start, start + extent), 'wrong stencil raster attachment range')
        for y in range(2):
            row = start + y * pitch
            allowed.append((row, row + 16))
            before = initial.read(row, 16)
            if slot == 4:
                require(tuple(before[3::4]) == stencil[y], 'stencil attachment lost its original texels')
                expected = bytearray(before)
                for x in (1, 2):
                    expected[4 * x + 3] = stencil[y][x] & 0xc0 | 37
            else:
                require(before == bytes(16), 'wrong initial stencil raster color')
                expected = bytes(4) + b'\xff' * 8 + bytes(4)
            if returned is not None:
                require(returned.read(row, 16) == expected, f'wrong stencil raster output in slot {slot}, row {y}')
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command


def verify_public_gles_border_draw(initial, returned, description, programs, capture_data, observed_profile,
                                   *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=1, vertex_stride=2048)
    ident = GALLIUM_SAMPLE_IDENTITY
    inputs = description['textures']
    require(len(inputs) == 2 and root[:8] == (0x47585201, 128, 1, *ident, 1, 2) and
            root[8:18] == (root_va + 128, root_va + 256, 0, root_va + 256, root_va + 512, 0,
                           root_va + 512, 0, root_va + 768, 0) and not any(root[18:]),
            'wrong protected GLES border texture table bounds')
    upload = {
        3: (8, bytes((64, 128, 0, 255, 192, 0, 128, 255, 32, 96, 224, 255, 224, 64, 32, 255))),
        22: (64, bytes((48, 15, 23, 33, 160, 27, 39, 51, 120, 59, 71, 83, 195, 87, 99, 111))),
    }
    for slot, view in enumerate(inputs):
        image = struct.unpack('<32I', space.read(root[11] + slot * 128, 128))
        image_format = image[8]
        require(image_format in upload and image[:15] ==
                (0x47584901, 128, 1, *ident, slot, 0, image_format, 0, 0, 2, 2, 1, 1),
                'wrong normalized or unsigned integer GLES border texture image')
        integer = int(image_format == 22)
        pitch, data = upload.pop(image_format)
        binding = struct.unpack('<16I', space.read(root[8] + slot * 64, 64))
        require(binding[:11] == (0x47584201, 64, 1, *ident, 1, slot, slot, slot * 2, integer) and
                not any(binding[11:]), 'wrong direct GLES border texture binding')
        sampler = struct.unpack('<32I', space.read(root[14] + slot * 128, 128))
        border_float = (0, 0x3f800000, 0x3f800000, 0) if not integer else (0,) * 4
        border_int = (73, 11, 207, 199) if integer else (0,) * 4
        require(sampler[:12] == (0x47585302, 128, 1, *ident, slot * 2, 1 + integer, 1 - integer, 3, 1, 0) and
                sampler[14:24] == (0, 0, *border_float, *border_int) and not any(sampler[24:]),
                'protected GXS2 changed the GLES wrap, filter or typed border color')
        private, size = original_gem(initial, view['allocation'])
        base, extent = image[15], pitch + 8
        require(image[16:18] == (base + extent, 0) and view['offset'] + extent <= size and view['bytes'] == extent and
                space.physical(base, extent) == private + view['offset'] and
                all(b <= private or a >= private + size for a, b in writable),
                'protected GLES border input did not preserve its original read-only GEM')
        level = struct.unpack('<32I', space.read(image[19], 128))
        require(level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + extent, 0,
                               base, 2, 2, 1, 1, pitch, 0) and level[24] == 4,
                'wrong original GLES border texture level extent')
        require(space.read(base, 8) + space.read(base + pitch, 8) == data, 'GLES border texture upload changed')

    # The normalized taps blend border and texture in columns 0 and 2.
    # Alpha exposes the integer nearest sample independently of the normalized RGB.
    expected = bytes((16, 223, 191, 73, 96, 96, 32, 48, 144, 64, 160, 160, 0, 255, 255, 73))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       expected, height=1)
    return command


def verify_public_gles_texture_capacity_draw(initial, returned, description, programs, capture_data, observed_profile,
                                             *, owner_profile):
    height = 1  # Each of the four pixels exercises a different source coordinate.
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=height)
    vertex_va = vertex('RESOURCES_ADDRESS')
    require(vertex('RESOURCES_VERSION') == 1 and vertex_va != root_va,
            'missing separate GLES vertex sampler table')
    vertex_root = struct.unpack('<32I', space.read(vertex_va, 128))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(len(views) == 16, 'missing original GLES sampler views')
    for stage, (table_va, table) in enumerate(((vertex_va, vertex_root), (root_va, root))):
        samples = [word for word, in struct.iter_unpack('<I', programs[stage])
                   if word & 0xfe00007f == (4 << 26) | (1 << 25) | 0x2b]
        require(len(samples) == 16 and not any(word & 0x7000 for word in samples),
                f'GLES capacity stage {stage} must sample red from sixteen views, found {len(samples)} sample words')
        bindings = table_va + 128
        images = bindings + 16 * 64
        samplers = images + 16 * 128
        require(table[:8] == (0x47585201, 128, 1, *ident, stage, 16) and
                table[8:18] == (bindings, images, 0, images, samplers, 0, samplers, 0, samplers + 16 * 64, 0) and
                not any(table[18:]), 'wrong GLES sixteen-sampler stage root')
        sources = set()
        for slot, view in enumerate(views):
            binding = struct.unpack('<16I', space.read(bindings + slot * 64, 64))
            sampler = struct.unpack('<16I', space.read(samplers + slot * 64, 64))
            image = struct.unpack('<32I', space.read(images + slot * 128, 128))
            require(binding[:11] == (0x47584201, 64, 1, *ident, stage, slot, slot, slot, 1) and not any(binding[11:]) and
                    sampler[:11] == (0x47585301, 64, 1, *ident, slot, 2, 0, 1, 1) and
                    image[:15] == (0x47584901, 128, 1, *ident, slot, 0, 22, 0, 0, 4, 1, 1, 1),
                    'wrong direct integer GLES texture view')
            base = image[15]
            level = struct.unpack('<32I', space.read(image[19], 128))
            source, size = original_gem(initial, view['allocation'])
            require(image[16:18] == (base + 16, 0) and
                    level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 16, 0, base, 4, 1, 1, 1, 64, 0) and
                    level[24] == 4 and view['bytes'] == 16 and view['offset'] + 16 <= size and
                    space.physical(base, 16) == source + view['offset'] and source not in sources and
                    all(b <= source or a >= source + size for a, b in writable),
                    'GLES draw lost an original read-only GEM or its extent')
            sources.add(source)
            group, bit = divmod(slot, 4)
            texels = bytearray(16)
            texels[4 * ((group + bit) % 4)] = 17 << bit
            require(space.read(base, 16) == texels, 'GLES texture unit lost its original uploaded texels')
    expected = bytes(17 << ((x - component) % 4) for x in range(4) for component in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       expected, height=height)
    return command


def verify_public_gles_sampler_array_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    height = 1
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=height)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(len(views) == 16, 'missing the original GLES sampler array')
    bindings = root_va + 128
    images = bindings + 16 * 64
    samplers = images + 16 * 128
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 16) and
            root[8:18] == (bindings, images, 0, images, samplers, 0, samplers, 0, samplers + 16 * 64, 0) and
            not any(root[18:]), 'wrong GLES fragment sampler-array table')
    selector = [word for word, in struct.iter_unpack('<I', programs[1]) if (word >> 26) == 62]
    sample = [word for word, in struct.iter_unpack('<I', programs[1])
              if word & 0xfe00007f in ((4 << 26) | (1 << 25) | 0x2b, (4 << 26) | 0x2b)]
    require(len(selector) >= 1 and len(sample) >= 1,
            'sampler-array shader lost its selector or sampled texture')
    sources = set()
    for slot, view in enumerate(views):
        binding = struct.unpack('<16I', space.read(bindings + slot * 64, 64))
        sampler = struct.unpack('<16I', space.read(samplers + slot * 64, 64))
        image = struct.unpack('<32I', space.read(images + slot * 128, 128))
        require(binding[:11] == (0x47584201, 64, 1, *ident, 1, slot, slot, slot, 1) and not any(binding[11:]) and
                sampler[:11] == (0x47585301, 64, 1, *ident, slot, 2, 0, 1, 1) and
                image[:15] == (0x47584901, 128, 1, *ident, slot, 0, 22, 0, 0, 4, 1, 1, 1),
                'wrong direct integer sampler-array view')
        base = image[15]
        level = struct.unpack('<32I', space.read(image[19], 128))
        source, size = original_gem(initial, view['allocation'])
        require(image[16:18] == (base + 16, 0) and
                level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 16, 0, base, 4, 1, 1, 1, 64, 0) and
                level[24] == 4 and view['bytes'] == 16 and view['offset'] + 16 <= size and
                space.physical(base, 16) == source + view['offset'] and source not in sources and
                all(b <= source or a >= source + size for a, b in writable),
                'sampler-array draw lost an original read-only GEM or its extent')
        sources.add(source)
        texels = bytearray(16)
        for x in range(4):
            texels[4 * x] = 16 + slot
            texels[4 * x + 3] = 255
        require(space.read(base, 16) == texels, 'sampler-array unit lost its original uploaded texels')
    expected = bytes((31, 0, 0, 255)) * 4
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       expected, height=height)
    return command


def verify_public_gles_srgb_decode_draw(initial, returned, description, programs, capture_data, observed_profile,
                                       *, owner_profile):
    command, space, job, get, vertex, writable, addr, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=1)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(len(views) == 2 and views[0] == views[1], 'the two sRGB samplers lost the shared input')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 2) and
            root[8:18] == (addr + 128, addr + 256, 0, addr + 256, addr + 512, 0, addr + 512, 0, addr + 640, 0) and
            not any(root[18:]), 'wrong two-view sRGB table bounds')
    texels = bytes((10, 0, 0, 17, 64, 0, 0, 81, 128, 0, 0, 129, 192, 0, 0, 239))
    source, size = original_gem(initial, views[0]['allocation'])
    offset = uint(views[0]['offset'])
    require(views[0]['bytes'] == len(texels) and offset + len(texels) <= size and
            all(end <= source or start >= source + size for start, end in writable),
            'the sRGB views must use the read-only application allocation')
    for slot, fmt in enumerate((8, 3)):
        binding = struct.unpack('<16I', space.read(root[8] + 64 * slot, 64))
        image = struct.unpack('<32I', space.read(root[11] + 128 * slot, 128))
        sampler = struct.unpack('<16I', space.read(root[14] + 64 * slot, 64))
        require(binding == (0x47584201, 64, 1, *ident, 1, slot, slot, slot, 0, 0, 0, 0, 0, 0) and
                sampler[:12] == (0x47585301, 64, 1, *ident, slot, 0, 0, 1, 1, 0) and not any(sampler[14:]) and
                image[:15] == (0x47584901, 128, 1, *ident, slot, 0, fmt, 0, 0, 4, 1, 1, 1),
                f'wrong sRGB sampler or format at slot {slot}')
        base = image[15]
        level = struct.unpack('<32I', space.read(image[19], 128))
        # Both views inherit the sRGB allocation's 64-byte stride. The
        # protected span ends at the last texel of the single row.
        require(image[16:18] == (base + 16, 0) and level[:19] ==
                (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 16, 0, base, 4, 1, 1, 1, 64, 0) and
                level[24] == 4, f'wrong sRGB layout at slot {slot}, got pitch {level[17]}')
        require(space.physical(base, 16) == source + offset and space.read(base, 16) == texels,
                f'wrong original sRGB texels at slot {slot}')
    expected = bytearray()
    for red, _, _, alpha in struct.iter_unpack('4B', texels):
        c = red / 255
        linear = c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
        expected.extend((round(linear * 255), red, alpha, alpha))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       bytes(expected), height=1)
    return command


def verify_public_gles_runtime_gather_draw(initial, returned, description, programs, capture_data, observed_profile,
                                           *, owner_profile):
    height = 1
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=height)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(len(views) == 1, 'missing the original GLES gather view')
    gathers = [word for word, in struct.iter_unpack('<I', programs[1]) if (word >> 26) == 28]
    require(len(gathers) >= 4, 'gather shader lost its gather taps')
    bindings = root_va + 128
    images = bindings + 64
    samplers = images + 128
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and
            root[8:18] == (bindings, images, 0, images, samplers, 0, samplers, 0, samplers + 64, 0) and
            not any(root[18:]), 'wrong GLES gather table')
    view = views[0]
    binding = struct.unpack('<16I', space.read(bindings, 64))
    image = struct.unpack('<32I', space.read(images, 128))
    require(binding[:11] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 1) and
            image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 22, 0, 0, 2, 2, 1, 1),
            'wrong direct integer GLES gather view')
    base = image[15]
    level = struct.unpack('<32I', space.read(image[19], 128))
    pitch = level[17]
    source, size = original_gem(initial, view['allocation'])
    row0 = bytes((13, 0, 0, 255, 19, 0, 0, 255))
    row1 = bytes((27, 0, 0, 255, 43, 0, 0, 255))
    require(view['bytes'] >= 16 and view['offset'] + 16 <= size and
            space.physical(base, 16) == source + view['offset'] and
            space.read(base, 8) == row0 and space.read(base + pitch, 8) == row1 and
            all(b <= source or a >= source + size for a, b in writable),
            'gather view lost its original read-only GEM or texels')
    expected = bytes((40, 46, 40, 26)) * 4
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       expected, height=height)
    return command


def verify_public_gles31_scissor_empty_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES scissor-empty resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES scissor-empty selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES scissor-empty upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES scissor-empty lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (0, 0, 0, 0),
            'GLES scissor-empty did not encode the null zero-area scissor rectangle')
    black = bytes(4)
    rows = tuple(black * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command






def verify_public_gles31_scissor_outside_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES scissor-outside resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES scissor-outside selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES scissor-outside upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES scissor-outside lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (0, 0, 0, 0),
            'GLES scissor-outside did not encode the null zero-area scissor rectangle')
    black = bytes(4)
    rows = tuple(black * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command






def verify_public_gles31_scissor_clamp_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES scissor-clamp resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES scissor-clamp selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES scissor-clamp upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES scissor-clamp lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (0, 0, 4, 4),
            'GLES scissor-clamp did not clamp the scissor rectangle to the framebuffer')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_scissor_negative_origin_draw(initial, returned, description, programs, capture_data,
                                                      observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES scissor-negative-origin resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES scissor-negative-origin selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES scissor-negative-origin upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES scissor-negative-origin lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (0, 0, 1, 1),
            'GLES scissor-negative-origin did not clip the scissor rectangle to the framebuffer')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x == 0 and y == 0 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(black * 4 for _ in range(4)))
    return command


def verify_public_gles31_scissor_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES scissor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES scissor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES scissor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES scissor lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if 1 <= x < 3 and 1 <= y < 3 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_viewport_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES viewport resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES viewport selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES viewport upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES viewport lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if 1 <= x < 3 and 1 <= y < 3 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_viewport_clamp_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES viewport-clamp resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES viewport-clamp selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES viewport-clamp upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES viewport-clamp lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_VERTEX_VIEWPORT_' + name) for name in
                  ('X', 'Y', 'EXTENTX', 'EXTENTY')) == (0xfffffffd, 0xfffffffe, 10, 9),
            'GLES viewport-clamp did not program the expected clipped viewport extent')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_viewport_min_origin_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES viewport-min-origin resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES viewport-min-origin selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES viewport-min-origin upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES viewport-min-origin lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_VERTEX_VIEWPORT_' + name) for name in
                  ('X', 'Y', 'EXTENTX', 'EXTENTY')) == (0xffff8000, 0xffff8000, 1, 1),
            'GLES viewport-min-origin did not program the minimum signed viewport origin')
    black = bytes(4)
    rows = tuple(black * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command







def verify_public_gles31_viewport_boundary_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES viewport-boundary resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES viewport-boundary selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES viewport-boundary upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES viewport-boundary lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_VERTEX_VIEWPORT_' + name) for name in
                  ('X', 'Y', 'EXTENTX', 'EXTENTY')) == (32767, 32767, 1, 1),
            'GLES viewport-boundary did not program the maximum signed viewport origin')
    black = bytes(4)
    rows = tuple(black * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_viewport_negative_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES viewport-negative resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES viewport-negative selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES viewport-negative upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES viewport-negative lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x == 0 and y == 0 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_line_endpoint_precision_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.25, 0, 1), (0.5, -0.25, 0, 1),
                   (-0.25, 0.25, 0, 1), (0.25, 0.25, 0, 1)), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES line-endpoint-precision resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES line-endpoint-precision selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES line-endpoint-precision upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES line-endpoint-precision lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if ((y == 1 and x < 2) or (y == 2 and x == 1)) else black)
                          for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command






def verify_public_gles31_line_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.25, 0, 1), (0.75, -0.25, 0, 1)), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES line resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES line selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES line upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES line lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if y == 1 and x < 3 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_frontfacing_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES frontfacing resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES frontfacing selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES frontfacing upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES frontfacing lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_fragment_white_texture(initial, description, space, writable, root):
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong fragment draw resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'fragment draw selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'fragment draw lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'fragment draw lost its original allocation or texel')


def verify_public_gles31_discard_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile)
    verify_fragment_white_texture(initial, description, space, writable, root)
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple((red * 3 + black) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def projective_texel(level, x, y):
    return bytes(12 + 64 * level + 4 * y + x + 32 * c for c in range(4))


def projective_pixel(x, y, *, offsets=False):
    # Implicit footprints are 1 or 1/2 texel in each quad. The explicit
    # gradients are in projected space and span two base-level texels.
    q = 2 if x < 2 else 4
    s, t = (Fraction(2 * i + 1, 4 * q) for i in (x, y))

    def sample(level, u, dx=0, dy=0):
        size = 4 >> level
        return projective_texel(level, (int((u % 1) * size) + dx) % size,
                                (int((t % 1) * size) + dy) % size)

    if offsets:
        # textureSize at mip one is (2,2). The integer fetch subtracts
        # (0,1), then applies (-1,2) at mip zero without wrapping.
        fetch = projective_texel(0, 2 - 1, 2 - 1 + 2)
        return bytes((sample(0, s, -8, 7)[0], sample(1, s, -1, 1)[1],
                      sample(1, s, 1, 0)[2], fetch[3]))
    return bytes((sample(0, s)[0], sample(2, s)[1], sample(1, s)[2], sample(0, -s)[3]))


def sampler_texel(level, x, y, *, generated=False):
    if generated and level:
        # Each mip texel covers an exact square of the patched base.
        # These colors have integral means at both levels.
        size = 1 << level
        taps = [sampler_texel(0, x * size + dx, y * size + dy) for dy in range(size) for dx in range(size)]
        sums = [sum(channel) for channel in zip(*taps)]
        require(all(value % len(taps) == 0 for value in sums), 'ambiguous generated mip texel')
        return bytes(value // len(taps) for value in sums)
    patch = 8 if level == 0 and 1 <= x <= 2 and 1 <= y <= 2 else 0
    return bytes(8 + 64 * level + 16 * y + 4 * x + 32 * c + patch for c in range(4))


def sampler_pixel(x, y, *, generated=False):
    # Compute the four bilinear taps in unnormalized texel space. S mirrors
    # individual indices and T clamps. The two extreme LOD inputs are
    # clamped to half way between consecutive levels by the sampler object.
    def taps(coord, size, mirror):
        center = coord * size - Fraction(1, 2)
        first = center // 1
        for i in (first, first + 1):
            folded = i % (2 * size)
            index = min(folded, 2 * size - 1 - folded) if mirror else min(size - 1, max(0, i))
            yield index, 1 - abs(center - i)

    result = []
    for channel, source in enumerate((2, 0, 3, 1)):
        lower = channel // 2
        s, t = (Fraction(2 * i - 1 + lower, 4) for i in (x, y))
        color = 0
        for mip in (lower, lower + 1):
            size = 4 >> mip
            color += sum(wx * wy * sampler_texel(mip, u, v, generated=generated)[source]
                         for u, wx in taps(s, size, True) for v, wy in taps(t, size, False)) / 2
        require(color.denominator == 1, 'ambiguous filtered byte')
        result.append(int(color))
    return bytes(result)


def verify_rgba8_mips(initial, description, space, writable, root_va, root, *, filtered=False, generated=False):
    ident = GALLIUM_SAMPLE_IDENTITY
    require(len(description['textures']) == 1 and root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and
            root[8:18] == (root_va + 128, root_va + 192, 0, root_va + 192, root_va + 320, 0,
                           root_va + 320, 0, root_va + 384, 0) and not any(root[18:]),
            'wrong projected fragment resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:10] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0) and not any(binding[10:]),
            'projected sample changed its texture unit')
    sampler = struct.unpack('<16I', space.read(root[14], 64))
    lo, hi = struct.unpack('<ff', struct.pack('<II', *sampler[12:14]))
    filters = (5, 1, 2, 1, 0) if filtered else (2, 0, 0, 0, 0)
    lod = (lo, hi) == (0.5, 1.5) if filtered else lo <= 0 and hi >= 2
    require(sampler[:12] == (0x47585301, 64, 1, *ident, 0, *filters) and
            lod and sampler[14:] == (0, 0), 'wrong mip sampler or LOD bounds')
    swizzle = (2, 0, 3, 1) if filtered else (0, 1, 2, 3)
    image = struct.unpack('<32I', space.read(root[11], 128))
    base = image[15]
    extent = 6 * 64 + 4
    view = description['textures'][0]
    source, size = original_gem(initial, view['allocation'])
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 2, 4, 4, 1, 1) and
            image[16:23] == (base + extent, 0, 1, root[16], root[16] + 16 * 128, 0, 0) and
            image[23:28] == (1, *swizzle) and not any(image[28:]) and
            view['offset'] == 0 and view['bytes'] == extent <= size and
            space.physical(base, extent) == source and
            all(end <= source or start >= source + size for start, end in writable),
            'wrong projective RGBA8 mip image or read-only mapping')
    start = base
    for mip in range(3):
        width = 4 >> mip
        level = struct.unpack('<32I', space.read(image[19] + mip * 128, 128))
        require(level[:19] == (0x47584c01, 128, 1, *ident, mip, 0, mip, base, base + extent, 0,
                               start, width, width, 1, 1, 64, 0) and not any(level[19:24]) and
                level[24] == 4 and not any(level[25:]), f'wrong projective mip {mip} layout')
        for y in range(width):
            row = b''.join(sampler_texel(mip, x, y, generated=generated) if filtered else projective_texel(mip, x, y)
                           for x in range(width))
            require(space.read(start + 64 * y, len(row)) == row, f'wrong projective mip {mip} row {y}')
        start += 64 * width


def verify_projective_program(program, *, offsets=False):
    words = [word for word, in struct.iter_unpack('<I', program)]
    reciprocal = [i for i, word in enumerate(words) if word & 0xfe00707f == 0x82001057]
    require(len(reciprocal) == 1, 'lost shared projective reciprocal')
    samples, pairs, sizes, mode = [], [], [], None
    packed = (0x78, 0x1f, 0x01, 0x2f)
    for i, word in enumerate(words):
        # The emitter fills the eight captured pairs, sets the mode in v27
        # and uses v26 to select texture unit zero at each scalar channel.
        if word & 0xfff07fff == 0x5e003dd7:
            mode = (word >> 15) & 31
        if word & 127 != 0x2b:
            continue
        function = word >> 26
        channel = (word >> 12) & 7
        if function == 6:
            require(offsets and len(samples) == 3 and not pairs and channel == len(sizes) and
                    word >> 15 & 31 == 26 and word >> 20 & 31 == 27 and
                    (words[i - 2:i] == [0x5e00bdd7, 0x5e003d57] if channel == 0 else
                     words[i - 1] == word - 0x1080), 'wrong projected size query or mip')
            sizes.append(channel)
        elif function == 3:
            pairs.append(channel)
            if offsets and channel == 6:
                require(len(samples) < 4, 'extra offset capture')
                # Word 13 is the right source of pair six. The gradient
                # path preserves the last Z derivative in its left source.
                register = word >> 20 & 31
                value = packed[len(samples)]
                if value == 1:
                    require(register == 27 and words[i - 1] == 0x5e00bdd7, 'lost gradient offset')
                else:
                    require(register == 26 and words[i - 4:i - 2] == [value << 20 | 0x513, 0x5e054d57],
                            'wrong packed signed offsets')
        elif function in (4, 5, 28, 29):
            if offsets and function == 5 and channel:
                # Mesa fetches RGBA with one coordinate capture even
                # though the shader consumes only the alpha component.
                require(not pairs and words[i - 1] == word - 0x1080 and
                        samples[-1:] == [(5, channel - 1, 0)], 'broken projected fetch sequence')
                samples.append((function, channel, 0))
                continue
            require(i > reciprocal[0] and pairs == list(range(8)) and
                    word >> 15 & 31 == 26 and word >> 20 & 31 == 27 and words[i - 1] == 0x5e003d57,
                    'invalid projected coordinate capture or sampler unit')
            samples.append((function, channel, mode))
            pairs, mode = [], None
    require(sizes == ([0, 1] if offsets else []), 'wrong projected size query')
    tail = [(5, c, 0) for c in range(4)] if offsets else [(4, 3, 0)]
    require(not pairs and samples == [(4, 0, 0), (4, 1, 1), (4, 2, 2)] + tail,
            'wrong projected component or LOD mode')


def verify_public_gles31_projective_draw(initial, returned, description, programs, capture_data,
                                         observed_profile, *, owner_profile, offsets=False):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile)
    verify_rgba8_mips(initial, description, space, writable, root_va, root)
    verify_projective_program(programs[1], offsets=offsets)
    pixels = b''.join(projective_pixel(x, y, offsets=offsets) for y in range(4) for x in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       pixels)
    return command


def verify_public_gles31_mip_sampler_draw(initial, returned, description, programs, capture_data,
                                          observed_profile, *, owner_profile, generated=False):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile)
    verify_rgba8_mips(initial, description, space, writable, root_va, root, filtered=True, generated=generated)
    words = [word for word, in struct.iter_unpack('<I', programs[1])]
    ops = [(word >> 26, word >> 12 & 7) for word in words if word & 127 == 0x2b]
    pairs = [(3, pair) for pair in range(8)]
    require(ops == pairs + [(4, 0), (4, 1)] + pairs + [(4, 2), (4, 3)],
            'lost filtered mip capture or output channels')
    for i, word in enumerate(words):
        if word & 127 == 0x2b and word >> 26 == 4 and not word & 0x1000:
            require(words[i - 2:i] == [0x5e00bdd7, 0x5e003d57], 'wrong sampler unit or LOD mode')
    pixels = b''.join(sampler_pixel(x, y, generated=generated) for y in range(4) for x in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       pixels)
    return command


def gles32_fragment_pixel(x, y, *, helpers):
    if helpers:
        # Pixel centers on the diagonal x+y=3 belong to this triangle.
        # The discarded lower-left invocation was initially covered.
        def helper(i, j):
            return int(i + j > 3)

        if helper(x, y) or (x, y) == (0, 0):
            return bytes(4)
        left, bottom = x & ~1, y & ~1
        hx = helper(left + 1, y) - helper(left, y)
        hy = helper(x, bottom + 1) - helper(x, bottom)
        # (i+3/2)^2 - (i+1/2)^2 = 2i+2 within each quad.
        values = (Fraction(left + 1, 4), Fraction(bottom + 1, 4),
                  Fraction(hx + 3 * hy, 4), Fraction(1 + 2 * (abs(hx) + abs(hy)), 4))
    else:
        # Products +/- (1-d^2) are less than half an ulp below unit
        # magnitude. Only the fused operation retains the signed residual.
        def residual(i, sign):
            d = Fraction(2 * i + 1, 65536)
            product = sign * (1 + d) * (1 - d)
            require(abs(product - sign) < Fraction(1, 1 << 25), 'expected separate product to round to unity')
            return (product - sign) * -sign * (1 << 26)

        values = residual(x, 1), residual(y, -1), Fraction(1, 2), Fraction(1, 2)
    return bytes(round(value * 255) for value in values)


def gles32_stage_precision_pixel(x, y):
    # The triangle spans eight pixels in each direction. W is constant,
    # so clipping preserves the plane evaluated at these sample centers.
    def cancellation(d, sign):
        product = sign * (1 + d) * (1 - d)
        # All products are in [1/2, 1] in magnitude. Adjacent FP32 values
        # in that interval are spaced by 2^-24.
        require(Fraction(1, 2) <= abs(product) <= 1, 'unexpected precision product')
        rounded = Fraction(round(product * (1 << 24)), 1 << 24)
        return (product - sign) * -sign * (1 << 26), (rounded - sign) * (1 << 26)

    def vertex(coord, sign):
        return cancellation(Fraction(coord + 1, 32768), sign)

    def interpolate(i, sign):
        t = Fraction(2 * i + 1, 16)
        return tuple((1 - t) * a + t * b for a, b in zip(vertex(-1, sign), vertex(3, sign)))

    vx, sx = interpolate(x, 1)
    vy, sy = interpolate(y, -1)
    red, fx = cancellation(vy / 4096, -1)
    green, fy = cancellation(vx / 4096, 1)
    values = (red, green, Fraction(1, 2) + sx + fx, Fraction(1, 2) + sy + fy)
    return bytes(round(value * 255) for value in values)


def verify_rounding_operands(words):
    # Track definitions through the emitter's vadd.vx copies with x0.
    # Output scaling may also use vfmacc. Only match fused operations whose
    # two multipliers and bias also reach a separate multiply followed by add.
    definitions = [None] * 32
    products = {}
    fused, separate = set(), set()
    for i, word in enumerate(words):
        opcode = word & 0x7f
        if opcode not in (0x07, 0x0b, 0x2b, 0x57) or (opcode == 0x57 and (word >> 12 & 7) == 7):
            continue
        dst, a, b = (word >> shift & 31 for shift in (7, 15, 20))
        op = word & 0xfe00707f
        if op == 0x02004057 and a == 0:
            definitions[dst] = definitions[b]
            continue
        left, right = definitions[b], definitions[a]
        if left is not None and right is not None:
            factors = tuple(sorted((left, right)))
            if op == 0x92001057:  # vfmul.vv
                products[i] = factors
            elif op == 0x02001057:  # vfadd.vv
                for product, bias in ((left, right), (right, left)):
                    if product in products:
                        separate.add((products[product], bias))
            elif op == 0xb2001057 and definitions[dst] is not None:  # vfmacc.vv
                fused.add((factors, definitions[dst]))
        definitions[dst] = i
    require(len(fused & separate) == 2, 'missing matched fused and separately rounded operand triples')


def verify_gles32_fragment_program(code, *, helpers):
    # Check the original RX words independently of the expected pixel math.
    words = [w for w, in struct.iter_unpack('<I', code)]
    if not helpers:
        return verify_rounding_operands(words)
    ops = [word & 0xfe00707f for word in words]
    axes = []
    for i, op in enumerate(ops):
        if op != 0x52002057:  # vid.v
            continue
        require(ops[i + 1:i + 6] == [0x26003057, 0x2a003057, 0x32000057, 0x32000057, 0x0a001057],
                'expected quad index mask, pair of gathers and FP32 subtraction')
        dst, a, b = ([w >> shift & 31 for w in words[i:i + 6]] for shift in (7, 15, 20))
        axis = a[2]
        require(a[0] == 17 and b[0] == 0 and axis in (1, 2) and a[1] == 31 - axis and
                b[1] == dst[0] and b[2] == dst[1] and a[3:5] == dst[1:3] and b[3] == b[4] and
                dst[3] != dst[4] and (b[5], a[5]) == (dst[4], dst[3]),
                'wrong quad axis, gathered operands or difference order')
        axes.append(axis)
    require(axes.count(1) >= 2 and axes.count(2) >= 2, 'missing position or helper quad differences')


def verify_public_gles32_fragment_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile, case):
    require(case in ('helpers', 'rounding', 'staged'), 'unknown GLES 3.2 fragment fixture')
    helpers, staged = case == 'helpers', case == 'staged'
    extent = 1 if helpers else 3
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile,
        positions=((-1, -1, 0, 1), (extent, -1, 0, 1), (-1, extent, 0, 1)))
    verify_fragment_white_texture(initial, description, space, writable, root)
    verify_gles32_fragment_program(programs[1], helpers=helpers)
    if staged:
        verify_rounding_operands([word for word, in struct.iter_unpack('<I', programs[0])])
    if not helpers:
        draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
        dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
        flat = field(draw, dc, 'DRAW_VERTEX_GEOMETRY_FLATMASK')
        mask = vertex('VARYINGMASK')
        # The linker may allocate either member first. The scalar is flat,
        # and the smooth vector must occupy a different slot.
        smooth = 0xf if staged else 0x3
        require((mask, flat) in ((0x10 | smooth, 0x10), ((smooth << 4) | 1, 1)),
                f'wrong block interpolation: mask={mask:#x}, flat={flat:#x}')

    def pixel(x, y):
        return gles32_stage_precision_pixel(x, y) if staged else gles32_fragment_pixel(x, y, helpers=helpers)

    rows = tuple(b''.join(pixel(x, y) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable, rows)
    return command




def verify_public_gles31_fragcoord_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.25, 0, 1), (0.75, -0.25, 0, 1)), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES fragcoord resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES fragcoord selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES fragcoord upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES fragcoord lost its original allocation or texel')
    gradient = tuple(bytes((v, 0, 0, 255)) for v in (32, 96, 159, 223))
    black = bytes(4)
    rows = tuple(b''.join((gradient[x] if y == 1 and x < 3 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_edge_tie_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (1, -1, 0, 1), (-1, 1, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES edge-tie resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES edge-tie selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES edge-tie upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES edge-tie lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 4, red * 3 + black, red * 2 + black * 2, red + black * 3)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_mediump_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.25, 0, 1), (0.75, -0.25, 0, 1)), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES mediump resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES mediump selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES mediump upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES mediump lost its original allocation or texel')
    red = bytes((128, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if y == 1 and x < 3 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_uniform_block_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES uniform-block resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES uniform-block selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES uniform-block upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES uniform-block lost its original allocation or texel')
    green = bytes((0, 255, 0, 255))
    rows = tuple(green * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_vertex_uniform_block_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (-1, 1, 0, 1),
                                 (0, -1, 0, 1), (0, 1, 0, 1), (-1, 1, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES vertex-uniform-block resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES vertex-uniform-block selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES vertex-uniform-block upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES vertex-uniform-block lost its original allocation or texel')
    green = bytes((0, 255, 0, 255))
    black = bytes(4)
    rows = tuple(black * 2 + green * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_ubo_alias_limit_draw(initial, returned, description, programs, capture_data, observed_profile,
                                              *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES ubo-alias-limit resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES ubo-alias-limit selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES ubo-alias-limit upload lost the native format or extent')
    base = image[15]
    view = views[0]
    texture_source, texture_size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= texture_size and
            space.physical(base, 4) == texture_source + view['offset'] and
            all(end <= texture_source or start >= texture_source + texture_size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES ubo-alias-limit lost its original texture allocation or texel')

    def expected_block(offset):
        data = bytearray(16384)
        struct.pack_into('<f', data, 16384 - 4, 1.0 if offset == 0 else 0.5)
        return bytes(data)

    stages = description['uniformBlocks']
    require(len(stages) == 2 and all(len(stage) == 12 for stage in stages),
            'missing GLES ubo-alias-limit uniform tables')
    require(all(view is None for view in stages[0]),
            'GLES ubo-alias-limit captured vertex uniform blocks')
    fragment = stages[1]
    require(fragment[0] is not None and fragment[1] is not None and
            all(view is None for view in fragment[2:]),
            'GLES ubo-alias-limit captured an unexpected active block count')
    require(fragment[0]['allocation'] == fragment[1]['allocation'],
            'GLES ubo-alias-limit descriptors did not alias one original GEM')
    uniform_source, uniform_allocation = original_gem(initial, fragment[0]['allocation'])
    offsets = sorted((uint(view['offset']), uint(view['bytes'])) for view in fragment[:2])
    require(offsets == [(0, 16384), (16384, 16384)] and uniform_allocation >= 32768,
            'GLES ubo-alias-limit captured ranges differ')
    require(all(end <= uniform_source or start >= uniform_source + uniform_allocation
                for start, end in writable),
            'GLES ubo-alias-limit original GEM acquired write authority')
    require(initial.read(uniform_source, 32768) == expected_block(0) + expected_block(16384),
            'GLES ubo-alias-limit original upload bytes differ')
    require(not description.get('defaults') or all(view is None for view in description['defaults']),
            'GLES ubo-alias-limit retained unexpected default uniforms')

    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(vertex('UNIFORMS_VERSION') == 0 and vertex('UNIFORMS_ADDRESS') == 0 and
            field(state, sc, 'fragment.uniforms.version') == 1,
            'GLES ubo-alias-limit did not bind only the fragment uniform root')
    uniform_root = field(state, sc, 'fragment.uniforms.address')
    # The two-stage snapshot reserves a 64-byte root per stage before the
    # 24-entry binding table; stage 1's root is the second 64-byte slot.
    table = uniform_root + 64
    table_end = table + 24 * 64
    require(struct.unpack('<16I', space.read(uniform_root, 64)) ==
            (0x47555201, 64, 1, *ident, 1, 3, 32, 0, table,
             table_end & 0xffffffff, table_end >> 32, 0, 0, 0),
            'GLES ubo-alias-limit GUR1 root lost its two fragment block mappings')
    private_copies = []
    for selector, block in enumerate(fragment[:2]):
        size, offset = uint(block['bytes']), uint(block['offset'])
        private = gl_uniform_snapshot(space, table + selector * 64, selector, 1, size)
        require(initial.read(private, size) == expected_block(offset) and
                all(b <= private or a >= private + size for a, b in writable),
                'GLES ubo-alias-limit private uniform copy differs')
        private_copies.append(private)
    require(len(set(private_copies)) == 2,
            'GLES ubo-alias-limit descriptors did not retain distinct private views')

    pixel = bytes((255, 128, 0, 255))
    rows = tuple(pixel * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_lowp_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.25, 0, 1), (0.75, -0.25, 0, 1)), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES lowp resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES lowp selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES lowp upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES lowp lost its original allocation or texel')
    red = bytes((128, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if y == 1 and x < 3 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_fixed16_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\xff\xff\x00\x00\xff\xff\x00\x00\x00\x00\x00\x00\x01\x00',
                                 b'\x00\x00\x03\x00\x00\x00\xff\xff\x00\x00\x00\x00\x00\x00\x01\x00',
                                 b'\x00\x00\xff\xff\x00\x00\x03\x00\x00\x00\x00\x00\x00\x00\x01\x00'),
                                 attr_format=24)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES fixed16 resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES fixed16 selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES fixed16 upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES fixed16 lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_s8_normalized_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x80\x80\x00\x7f', b'\x70\x80\x00\x7f', b'\x80\x70\x00\x7f'),
                                 attr_format=15, attr_elem_bytes=1, vertex_stride=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES s8-normalized resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES s8-normalized selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES s8-normalized upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES s8-normalized lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_snorm32_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\x00\x80' * 2 + b'\x00\x00\x00\x00\xff\xff\xff\x7f',
                                 b'\x00\x00\x00\x60\x00\x00\x00\x80\x00\x00\x00\x00\xff\xff\xff\x7f',
                                 b'\x00\x00\x00\x80\x00\x00\x00\x60\x00\x00\x00\x00\xff\xff\xff\x7f'),
                                 attr_format=19, attr_elem_bytes=4, vertex_stride=16)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES snorm32 resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES snorm32 selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES snorm32 upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES snorm32 lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_unorm2101010_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\xc0\xff', b'\x80\x03\xc0\xff', b'\x00\x00\xce\xff'),
                                 attr_format=20, attr_elem_bytes=1, vertex_stride=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES unorm2101010 resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES unorm2101010 selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES unorm2101010 upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES unorm2101010 lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_uint2101010_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\xc0\xff', b'\x80\x03\xc0\xff', b'\x00\x00\xce\xff'),
                                 attr_format=22, attr_elem_bytes=1, vertex_stride=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES uint2101010 resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES uint2101010 selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES uint2101010 upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES uint2101010 lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_snorm16_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x80\x00\x80\x00\x00\xff\x7f', b'\x00\x60\x00\x80\x00\x00\xff\x7f',
                                 b'\x00\x80\x00\x60\x00\x00\xff\x7f'),
                                 attr_format=17, attr_elem_bytes=2, vertex_stride=8)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES snorm16 resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES snorm16 selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES snorm16 upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES snorm16 lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_s16_raw_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x80\x00\x80\x00\x00\xff\x7f', b'\x00\x60\x00\x80\x00\x00\xff\x7f',
                                 b'\x00\x80\x00\x60\x00\x00\xff\x7f'),
                                 attr_format=11, attr_elem_bytes=2, vertex_stride=8)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES s16-raw resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES s16-raw selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES s16-raw upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES s16-raw lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_u16_raw_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\x00\x00\x00\x00\xff\xff', b'\x00\xb0\x00\x00\x00\x00\xff\xff',
                                 b'\x00\x00\x00\xb0\x00\x00\xff\xff'),
                                 attr_format=10, attr_elem_bytes=2, vertex_stride=8)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES u16-raw resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES u16-raw selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES u16-raw upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES u16-raw lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 2 + black * 2, red + black * 3, black * 4, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_u32_raw_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\x00\x00' * 3 + b'\xff\xff\xff\xff',
                                 b'\x00\x00\x00\xa0' + b'\x00\x00\x00\x00' * 2 + b'\xff\xff\xff\xff',
                                 b'\x00\x00\x00\x00\x00\x00\x00\xa0' + b'\x00\x00\x00\x00\xff\xff\xff\xff'),
                                 attr_format=12, attr_elem_bytes=4, vertex_stride=16)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES u32-raw resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES u32-raw selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES u32-raw upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES u32-raw lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 2 + black * 2, red + black * 3, black * 4, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_u32_pure_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\x00\x00' * 3 + b'\xff\xff\xff\xff',
                                 b'\x00\x00\x00\xa0' + b'\x00\x00\x00\x00' * 2 + b'\xff\xff\xff\xff',
                                 b'\x00\x00\x00\x00\x00\x00\x00\xa0' + b'\x00\x00\x00\x00\xff\xff\xff\xff'),
                                 attr_format=1, attr_elem_bytes=4, vertex_stride=16)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES u32-pure resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES u32-pure selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES u32-pure upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES u32-pure lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 2 + black * 2, red + black * 3, black * 4, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_u16_pure_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\x00\x00\x00\x00\xff\xff', b'\x00\xb0\x00\x00\x00\x00\xff\xff',
                                 b'\x00\x00\x00\xb0\x00\x00\xff\xff'),
                                 attr_format=3, attr_elem_bytes=2, vertex_stride=8)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES u16-pure resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES u16-pure selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES u16-pure upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES u16-pure lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 2 + black * 2, red + black * 3, black * 4, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_s16_pure_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x80\x00\x80\x00\x00\xff\x7f', b'\x00\x60\x00\x80\x00\x00\xff\x7f',
                                 b'\x00\x80\x00\x60\x00\x00\xff\x7f'),
                                 attr_format=4, attr_elem_bytes=2, vertex_stride=8)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES s16-pure resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES s16-pure selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES s16-pure upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES s16-pure lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_unorm32_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\x00\x00' * 3 + b'\xff\xff\xff\xff',
                                 b'\x00\x00\x00\xa0' + b'\x00\x00\x00\x00' * 2 + b'\xff\xff\xff\xff',
                                 b'\x00\x00\x00\x00\x00\x00\x00\xa0' + b'\x00\x00\x00\x00\xff\xff\xff\xff'),
                                 attr_format=18, attr_elem_bytes=4, vertex_stride=16)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES unorm32 resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES unorm32 selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES unorm32 upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES unorm32 lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 2 + black * 2, red + black * 3, black * 4, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_s32_raw_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\x00\x80' * 2 + b'\x00\x00\x00\x00\xff\xff\xff\x7f',
                                 b'\x00\x00\x00\x30\x00\x00\x00\x80\x00\x00\x00\x00\xff\xff\xff\x7f',
                                 b'\x00\x00\x00\x80\x00\x00\x00\x30\x00\x00\x00\x00\xff\xff\xff\x7f'),
                                 attr_format=13, attr_elem_bytes=4, vertex_stride=16)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES s32-raw resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES s32-raw selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES s32-raw upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES s32-raw lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 2 + black * 2, red + black * 3, black * 4, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_s32_pure_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\x00\x80' * 2 + b'\x00\x00\x00\x00\xff\xff\xff\x7f',
                                 b'\x00\x00\x00\x30\x00\x00\x00\x80\x00\x00\x00\x00\xff\xff\xff\x7f',
                                 b'\x00\x00\x00\x80\x00\x00\x00\x30\x00\x00\x00\x00\xff\xff\xff\x7f'),
                                 attr_format=2, attr_elem_bytes=4, vertex_stride=16)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES s32-pure resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES s32-pure selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES s32-pure upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES s32-pure lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 2 + black * 2, red + black * 3, black * 4, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_s8_raw_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x80\x80\x00\x7f', b'\x70\x80\x00\x7f', b'\x80\x70\x00\x7f'),
                                 attr_format=9, attr_elem_bytes=1, vertex_stride=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES s8-raw resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES s8-raw selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES s8-raw upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES s8-raw lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_s8_pure_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x80\x80\x00\x7f', b'\x70\x80\x00\x7f', b'\x80\x70\x00\x7f'),
                                 attr_format=6, attr_elem_bytes=1, vertex_stride=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES s8-pure resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES s8-pure selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES s8-pure upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES s8-pure lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_u8_raw_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\x00\xff', b'\xe0\x00\x00\xff', b'\x00\xe0\x00\xff'),
                                 attr_format=8, attr_elem_bytes=1, vertex_stride=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES u8-raw resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES u8-raw selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES u8-raw upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES u8-raw lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_u8_pure_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\x00\xff', b'\xe0\x00\x00\xff', b'\x00\xe0\x00\xff'),
                                 attr_format=5, attr_elem_bytes=1, vertex_stride=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES u8-pure resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES u8-pure selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES u8-pure upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES u8-pure lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_unorm16_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\x00\x00\x00\x00\x00\xff\xff', b'\x00\xd0\x00\x00\x00\x00\xff\xff',
                                 b'\x00\x00\x00\xd0\x00\x00\xff\xff'),
                                 attr_format=16, attr_elem_bytes=2, vertex_stride=8)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES unorm16 resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES unorm16 selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES unorm16 upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES unorm16 lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 3 + black, red * 2 + black * 2, red + black * 3, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_f16_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(b'\x00\xbc\x00\xbc\x00\x00\x00\x3c', b'\x00\x42\x00\xbc\x00\x00\x00\x3c',
                                 b'\x00\xbc\x00\x42\x00\x00\x00\x3c'),
                                 attr_format=7, attr_elem_bytes=2, vertex_stride=8)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES f16 resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES f16 selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES f16 upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES f16 lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_first_vertex_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((3, 3, 0, 1), (-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
                                 index_count=3, position_count=4, first_vertex=1)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES first-vertex resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES first-vertex selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES first-vertex upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES first-vertex lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_line_strip_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.25, 0, 1), (0.25, -0.25, 0, 1),
                                 (0.25, 0.75, 0, 1)),
                                 index_format=2, index_count=4, position_count=3)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES line-strip resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES line-strip selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES line-strip upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES line-strip lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (black * 4, red * 3 + black, black + black + red + black, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_line_loop_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.25, 0, 1), (0.75, -0.25, 0, 1),
                                 (0.75, 0.75, 0, 1), (-0.75, 0.75, 0, 1)),
                                 index_format=2, index_count=8, position_count=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES line-loop resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES line-loop selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES line-loop upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES line-loop lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (black * 4, red * 4, red + black + black + red, red * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_triangle_strip_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (1, -1, 0, 1), (-1, 3, 0, 1), (1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES triangle-strip resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES triangle-strip selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES triangle-strip upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES triangle-strip lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_offset_attribute_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)), vertex_stride=32,
                                 binding_offset=16, pad_position=(9, 9, 9, 9))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES offset-attribute resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES offset-attribute selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES offset-attribute upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES offset-attribute lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_triangle_fan_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((0.125, 0.0625, 0, 1), (-1, -1, 0, 1), (1, -1, 0, 1),
                                 (1, 3, 0, 1), (-1, 3, 0, 1), (-1, -1, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES triangle-fan resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES triangle-fan selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES triangle-fan upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES triangle-fan lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_depth_range_reversed_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0.9, 1), (3, -1, 0.9, 1), (-1, 3, 0.9, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-range-reversed resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-range-reversed selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-range-reversed upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-range-reversed lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command



def verify_public_gles31_vec3_attribute_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0), (3, -1, 0), (-1, 3, 0)), vertex_stride=12,
                                 components=3)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES vec3-attribute resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES vec3-attribute selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES vec3-attribute upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES vec3-attribute lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_vec2_attribute_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1), (3, -1), (-1, 3)), vertex_stride=8,
                                 components=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES vec2-attribute resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES vec2-attribute selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES vec2-attribute upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES vec2-attribute lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_first_vertex_instanced_draw(initial, returned, description, programs, capture_data,
                                                      observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((3, 3, 0, 1), (-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
        index_count=3, position_count=4, first_vertex=1, instances=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES first-vertex-instanced resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES first-vertex-instanced selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES first-vertex-instanced upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES first-vertex-instanced lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_instanced_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)), instances=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES instanced resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES instanced selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES instanced upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES instanced lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_indexed_instanced_draw(initial, returned, description, programs, capture_data,
                                                observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
        index_format=2, index_count=3, instances=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    index_view = description.get('indexView')
    require(index_view is not None and uint(index_view['offset']) == 0 and uint(index_view['bytes']) == 6 and
            vertex('INPUT_INDICES_LIMIT') - vertex('INPUT_INDICES_BASE') == 6 and
            space.physical(vertex('INPUT_INDICES_BASE'), 6) ==
            original_gem(initial, index_view['allocation'])[0],
            'GLES indexed-instanced lost its index buffer')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES indexed-instanced resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES indexed-instanced selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES indexed-instanced upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES indexed-instanced lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_offset_normalized_divisor_draw(initial, returned, description, programs, capture_data,
                                                         observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (1, -1, 0, 1), (-1, 1, 0, 1),
                   (1, -1, 0, 1), (1, 1, 0, 1), (-1, 1, 0, 1)), vertex_stride=32,
        binding_offset=16, pad_position=(9, 9, 9, 9), instances=2,
        instance_data=bytes((0, 255, 0, 255, 9, 9, 9, 9, 255, 0, 0, 255)),
        instance_offset=4, instance_stride=8, instance_divisor=1, instance_format=14)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES offset-normalized-divisor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES offset-normalized-divisor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES offset-normalized-divisor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES offset-normalized-divisor lost its original allocation or texel')
    green = bytes((0, 255, 0, 255))
    red = bytes((255, 0, 0, 255))
    rows = tuple(green * 2 + red * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_divisor_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)), instances=2,
                                 instance_data=struct.pack('<8f', 3, 3, 0, 0, 0, 0, 0, 0))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES divisor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES divisor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES divisor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES divisor lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command






def verify_public_gles31_divisor2_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)), instances=4,
                                 instance_data=struct.pack('<8f', 0, 0, 0, 0, 0, 0, 1, 0), instance_divisor=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES divisor-2 resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES divisor-2 selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES divisor-2 upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES divisor-2 lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command






def verify_public_gles31_offset_normalized_draw(initial, returned, description, programs, capture_data,
                                                observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)), vertex_stride=32,
        binding_offset=16, pad_position=(9, 9, 9, 9),
        instance_data=b'\x80\x00\x00\xff' * 3,
        instance_divisor=0, instance_stride=4, instance_format=14)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES offset-normalized resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES offset-normalized selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES offset-normalized upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES offset-normalized lost its original allocation or texel')
    red = bytes((128, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_mixed_attributes_divisor_draw(initial, returned, description, programs, capture_data,
                                                       observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (1, -1, 0, 1), (-1, 1, 0, 1),
                   (1, -1, 0, 1), (1, 1, 0, 1), (-1, 1, 0, 1)), instances=2,
        instance_data=bytes((0, 255, 0, 255, 255, 0, 0, 255)),
        instance_divisor=1, instance_stride=4, instance_format=14,
        attribute2_data=struct.pack('<24f', *([1.0] * 24)),
        attribute2_stride=16, attribute2_format=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES mixed-attributes-divisor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES mixed-attributes-divisor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES mixed-attributes-divisor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES mixed-attributes-divisor lost its original allocation or texel')
    green = bytes((0, 255, 0, 255))
    red = bytes((255, 0, 0, 255))
    rows = tuple(green * 2 + red * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_normalized_divisor_draw(initial, returned, description, programs, capture_data,
                                                observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (1, -1, 0, 1), (-1, 1, 0, 1),
                   (1, -1, 0, 1), (1, 1, 0, 1), (-1, 1, 0, 1)), instances=2,
        instance_data=bytes((0, 255, 0, 255, 255, 0, 0, 255)),
        instance_divisor=1, instance_stride=4, instance_format=14)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES normalized-divisor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES normalized-divisor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES normalized-divisor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES normalized-divisor lost its original allocation or texel')
    green = bytes((0, 255, 0, 255))
    red = bytes((255, 0, 0, 255))
    rows = tuple(green * 2 + red * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_normalized_attribute_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
                                 instance_data=b'\x80\x00\x00\xff' * 3,
                                 instance_divisor=0, instance_stride=4, instance_format=14)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES normalized-attribute resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES normalized-attribute selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES normalized-attribute upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES normalized-attribute lost its original allocation or texel')
    red = bytes((128, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command






def verify_public_gles31_base_vertex_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((3, 3, 0, 1), (-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
                                 index_format=2, base_vertex=1, index_count=3,
                                 position_count=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES base-vertex resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES base-vertex selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES base-vertex upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES base-vertex lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_index_offset_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
                                 index_format=2, index_count=3, position_count=3,
                                 first_index=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    index_view = description.get('indexView')
    require(index_view is not None and uint(index_view['offset']) == 4 and uint(index_view['bytes']) == 6 and
            vertex('INPUT_INDICES_LIMIT') - vertex('INPUT_INDICES_BASE') == 6 and
            space.physical(vertex('INPUT_INDICES_BASE'), 6) ==
            original_gem(initial, index_view['allocation'])[0] + 4,
            'GLES index-offset lost its index buffer offset')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES index-offset resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES index-offset selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES index-offset upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES index-offset lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_indexed_strip_offset_draw(initial, returned, description, programs, capture_data,
                                                    observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((3, 3, 0, 1), (-1, -1, 0, 1), (1, -1, 0, 1), (-1, 3, 0, 1), (1, 3, 0, 1)),
        index_format=1, base_vertex=1, index_count=4, position_count=5, first_index=0)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_VERTEX_GEOMETRY_TOPOLOGY') == 5,
            'GLES indexed-strip-offset lost its triangle-strip topology')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    index_view = description.get('indexView')
    index_source, index_size = original_gem(initial, index_view['allocation']) if index_view is not None else (0, 0)
    require(index_view is not None and uint(index_view['offset']) == 4 and uint(index_view['bytes']) == 4 and
            vertex('INPUT_INDICES_LIMIT') - vertex('INPUT_INDICES_BASE') == 4 and
            space.physical(vertex('INPUT_INDICES_BASE'), 4) == index_source + 4 and
            index_size >= 8 and initial.read(index_source + 4, 4) == bytes((0, 1, 2, 3)) and
            space.read(vertex('INPUT_INDICES_BASE'), 4) == bytes((0, 1, 2, 3)),
            'GLES indexed-strip-offset lost its index buffer offset or bytes')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES indexed-strip-offset resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES indexed-strip-offset selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES indexed-strip-offset upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES indexed-strip-offset lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_uint_index_offset_draw(initial, returned, description, programs, capture_data,
                                             observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((3, 3, 0, 1), (-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
        index_format=3, base_vertex=1, index_count=3, position_count=4, first_index=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    index_view = description.get('indexView')
    require(index_view is not None and uint(index_view['offset']) == 4 and uint(index_view['bytes']) == 12 and
            vertex('INPUT_INDICES_LIMIT') - vertex('INPUT_INDICES_BASE') == 12 and
            space.physical(vertex('INPUT_INDICES_BASE'), 12) ==
            original_gem(initial, index_view['allocation'])[0] + 4,
            'GLES uint-index-offset lost its index buffer offset')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES uint-index-offset resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES uint-index-offset selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES uint-index-offset upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES uint-index-offset lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_uint_index_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((3, 3, 0, 1), (-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
                                 index_format=3, base_vertex=1, index_count=3,
                                 position_count=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES uint-index resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES uint-index selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES uint-index upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES uint-index lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_ubyte_index_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((3, 3, 0, 1), (-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
                                 index_format=1, base_vertex=1, index_count=3,
                                 position_count=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES ubyte-index resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES ubyte-index selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES ubyte-index upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES ubyte-index lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_invalid_instanced_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
        index_format=1, base_vertex=0, index_count=3, position_count=3)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    index_view = description.get('indexView')
    index_source, index_size = original_gem(initial, index_view['allocation']) if index_view is not None else (0, 0)
    require(index_view is not None and uint(index_view['offset']) == 0 and uint(index_view['bytes']) == 3 and
            vertex('INPUT_INDICES_LIMIT') - vertex('INPUT_INDICES_BASE') == 3 and
            space.physical(vertex('INPUT_INDICES_BASE'), 3) == index_source and
            index_size >= 3 and initial.read(index_source, 3) == bytes((0, 1, 2)) and
            space.read(vertex('INPUT_INDICES_BASE'), 3) == bytes((0, 1, 2)),
            'GLES invalid-instanced lost its index buffer or bytes')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-instanced resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-instanced selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-instanced upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-instanced lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command







def verify_public_gles31_invalid_index_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
        index_format=1, base_vertex=0, index_count=3, position_count=3)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    index_view = description.get('indexView')
    index_source, index_size = original_gem(initial, index_view['allocation']) if index_view is not None else (0, 0)
    require(index_view is not None and uint(index_view['offset']) == 0 and uint(index_view['bytes']) == 3 and
            vertex('INPUT_INDICES_LIMIT') - vertex('INPUT_INDICES_BASE') == 3 and
            space.physical(vertex('INPUT_INDICES_BASE'), 3) == index_source and
            index_size >= 3 and initial.read(index_source, 3) == bytes((0, 1, 2)) and
            space.read(vertex('INPUT_INDICES_BASE'), 3) == bytes((0, 1, 2)),
            'GLES invalid-index-draw lost its index buffer or bytes')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-index-draw resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-index-draw selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-index-draw upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-index-draw lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_restart_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1),
                                 (1, 3, 0, 1), (1, -1, 0, 1)),
                                 index_format=2, index_count=7, position_count=6,
                                 restart=True)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES primitive-restart resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES primitive-restart selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES primitive-restart upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES primitive-restart lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 4, red * 4, red + black + black + red, red + black + black + red)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command






def verify_public_gles31_ubyte_restart_draw(initial, returned, description, programs, capture_data,
                                            observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1),
                   (1, 3, 0, 1), (1, -1, 0, 1)),
        index_format=1, index_count=7, position_count=6, restart=True)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES ubyte-restart resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES ubyte-restart selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES ubyte-restart upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES ubyte-restart lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 4, red * 4, red + black + black + red, red + black + black + red)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_instanced_restart_draw(initial, returned, description, programs, capture_data,
                                            observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1),
                   (1, 3, 0, 1), (1, -1, 0, 1)),
        index_format=1, index_count=7, position_count=6, restart=True, instances=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES instanced-restart resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES instanced-restart selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES instanced-restart upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES instanced-restart lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 4, red * 4, red + black + black + red, red + black + black + red)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_ubyte_restart_offset_draw(initial, returned, description, programs, capture_data,
                                            observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((3, 3, 0, 1), (-1, -1, 0, 1), (0, -1, 0, 1), (-1, 3, 0, 1),
                   (0, -1, 0, 1), (1, 3, 0, 1), (1, -1, 0, 1)),
        index_format=1, base_vertex=1, index_count=7, position_count=7, restart=True)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    index_view = description.get('indexView')
    require(index_view is not None and uint(index_view['offset']) == 4 and uint(index_view['bytes']) == 7 and
            vertex('INPUT_INDICES_LIMIT') - vertex('INPUT_INDICES_BASE') == 7 and
            space.physical(vertex('INPUT_INDICES_BASE'), 7) ==
            original_gem(initial, index_view['allocation'])[0] + 4,
            'GLES ubyte-restart-offset-offset lost its index buffer offset')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES ubyte-restart-offset resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES ubyte-restart-offset selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES ubyte-restart-offset upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES ubyte-restart-offset lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 4, red * 4, red + black + black + red, red + black + black + red)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_combined_input_draw(initial, returned, description, programs, capture_data,
                                             observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((3, 3, 0, 1), (-1, -1, 0, 1), (0, -1, 0, 1), (-1, 3, 0, 1),
                   (0, -1, 0, 1), (1, 3, 0, 1), (1, -1, 0, 1)),
        index_format=1, base_vertex=1, index_count=7, position_count=7, restart=True, instances=2,
        instance_data=bytes((0, 255, 0, 255, 128, 0, 0, 255)),
        instance_divisor=1, instance_stride=4, instance_format=14)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    index_view = description.get('indexView')
    index_bytes = bytes((0, 1, 2, 0xff, 3, 4, 5))
    index_source, index_size = (original_gem(initial, index_view['allocation'])
                                if index_view is not None else (0, 0))
    require(index_view is not None and uint(index_view['offset']) == 4 and uint(index_view['bytes']) == 7 and
            index_size >= 11 and
            initial.read(index_source, 11) == bytes((9, 9, 9, 9)) + index_bytes and
            vertex('INPUT_INDICES_LIMIT') - vertex('INPUT_INDICES_BASE') == 7 and
            space.physical(vertex('INPUT_INDICES_BASE'), 7) == index_source + 4 and
            space.read(vertex('INPUT_INDICES_BASE'), 7) == index_bytes and
            all(end <= index_source or start >= index_source + index_size for start, end in writable),
            'GLES combined-input lost its offset index bytes, poison prefix or guard')
    require(vertex('INPUT_COUNT') == 7 and vertex('INPUT_INDEXFORMAT') == 1 and
            vertex('INPUT_BASEVERTEX') == 1 and vertex('INPUT_RESTART') == 1 and
            vertex('INPUT_INSTANCES') == 2 and vertex('INPUT_FIRSTINDEX') == 0 and
            vertex('INPUT_FIRSTVERTEX') == 0 and vertex('INPUT_BASEINSTANCE') == 0 and
            vertex('INPUT_ATTRIBUTES0_ENABLED') == 1 and vertex('INPUT_ATTRIBUTES0_COMPONENTS') == 4 and
            vertex('INPUT_ATTRIBUTES0_BINDINGINDEX') == 0 and vertex('INPUT_ATTRIBUTES0_FORMAT') == 0 and
            vertex('INPUT_ATTRIBUTES0_OFFSET') == 0 and vertex('INPUT_BINDINGS0_STRIDE') == 16 and
            vertex('INPUT_BINDINGS0_DIVISOR') == 0 and
            vertex('INPUT_BINDINGS0_LIMIT') - vertex('INPUT_BINDINGS0_BASE') == 112 and
            vertex('INPUT_ATTRIBUTES1_ENABLED') == 1 and vertex('INPUT_ATTRIBUTES1_COMPONENTS') == 4 and
            vertex('INPUT_ATTRIBUTES1_BINDINGINDEX') == 1 and vertex('INPUT_ATTRIBUTES1_FORMAT') == 14 and
            vertex('INPUT_ATTRIBUTES1_OFFSET') == 0 and vertex('INPUT_BINDINGS1_STRIDE') == 4 and
            vertex('INPUT_BINDINGS1_DIVISOR') == 1 and
            vertex('INPUT_BINDINGS1_LIMIT') - vertex('INPUT_BINDINGS1_BASE') == 8,
            'GLES combined-input changed a captured draw descriptor')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES combined-input resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES combined-input selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES combined-input upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES combined-input lost its original allocation or texel')
    red = bytes((128, 0, 0, 255))
    black = bytes(4)
    rows = (red * 4, red * 4, red + black + black + red, red + black + black + red)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_uint_restart_draw(initial, returned, description, programs, capture_data,
                                           observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1),
                   (1, 3, 0, 1), (1, -1, 0, 1)),
        index_format=3, index_count=7, position_count=6, restart=True)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES uint-restart resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES uint-restart selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES uint-restart upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES uint-restart lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 4, red * 4, red + black + black + red, red + black + black + red)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_uint_restart_offset_draw(initial, returned, description, programs, capture_data,
                                                  observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((3, 3, 0, 1), (-1, -1, 0, 1), (0, -1, 0, 1), (-1, 3, 0, 1),
                   (0, -1, 0, 1), (1, 3, 0, 1), (1, -1, 0, 1)),
        index_format=3, base_vertex=1, index_count=7, position_count=7, restart=True, first_index=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    index_view = description.get('indexView')
    require(index_view is not None and uint(index_view['offset']) == 4 and uint(index_view['bytes']) == 28 and
            vertex('INPUT_INDICES_LIMIT') - vertex('INPUT_INDICES_BASE') == 28 and
            space.physical(vertex('INPUT_INDICES_BASE'), 28) ==
            original_gem(initial, index_view['allocation'])[0] + 4,
            'GLES uint-restart-offset lost its index buffer offset')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES uint-restart-offset resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES uint-restart-offset selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES uint-restart-offset upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES uint-restart-offset lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (red * 4, red * 4, red + black + black + red, red + black + black + red)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_facing_cull_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (-1, -1, 0, 1),
                                 (0, 3, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1), (1, 3, 0, 1),
                                 (1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES facing-cull resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES facing-cull selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES facing-cull upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES facing-cull lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x >= 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_polygon_offset_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, -0.5, 1), (3, -1, -0.5, 1), (-1, 3, -0.5, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES polygon-offset resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command





def verify_public_gles31_polygon_offset_equal_draw(initial, returned, description, programs, capture_data,
                                                   observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0xbf800000, 0xbf800000),
            'GLES polygon-offset-equal did not program raster v2 offset state')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES polygon-offset-equal resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset-equal selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset-equal upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset-equal lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command




def verify_public_gles31_polygon_offset_subunit_draw(initial, returned, description, programs, capture_data,
                                                   observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0x00000000, 0xbe800000),
            'GLES polygon-offset-subunit did not program raster v2 offset state')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES polygon-offset-subunit resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset-subunit selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset-subunit upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset-subunit lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command




def verify_public_gles31_polygon_offset_units_draw(initial, returned, description, programs, capture_data,
                                                   observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0x00000000, 0xbf800000),
            'GLES polygon-offset-units did not program raster v2 offset state')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES polygon-offset-units resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset-units selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset-units upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset-units lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command




def verify_public_gles31_polygon_offset_stencil_only_bypass_draw(initial, returned, description, programs,
                                                                  capture_data, observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0x00000000, 0x4b800000),
            'GLES polygon-offset-stencil-only-bypass did not program raster v2 offset state')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, 'tests.' + name) for name in
                  ('depthEnable', 'depthFunction', 'depthWrite', 'stencilEnable')) == (0, 0, 0, 1),
            'GLES polygon-offset-stencil-only-bypass did not program the stencil-only test state')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (4, 0, 0xff, 0xff, 0, 0, 0),
                f'GLES polygon-offset-stencil-only-bypass wrong {face} stencil state')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    colors = description['colors']
    require(len(views) == 1 and len(colors) == 1 and
            root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and
            get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 0 and get('FRAME_IMAGE_PIXELS_STENCIL_FORMAT') == 6,
            'wrong GLES polygon-offset-stencil-only-bypass resource table or frame formats')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset-stencil-only-bypass selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset-stencil-only-bypass upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset-stencil-only-bypass lost its original allocation or texel')
    require(tuple(get('FRAME_IMAGE_VIEWS5_' + name) for name in
                  ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
            (4, 4, 16, 1, 1, 1),
            'GLES polygon-offset-stencil-only-bypass lost its protected S8 stencil view')
    stencil_range = public_multisample_writable(space, writable, get('FRAME_IMAGE_VIEWS5_BASE'),
                                                get('FRAME_IMAGE_VIEWS5_LIMIT'))
    require(stencil_range[1] - stencil_range[0] == 52,
            'GLES polygon-offset-stencil-only-bypass changed its protected S8 stencil extent')
    stencil_initial = initial.read(stencil_range[0], 52)
    require(stencil_initial == bytes(52),
            f'GLES polygon-offset-stencil-only-bypass initial S8 bytes: {stencil_initial.hex()}')
    color = 'FRAME_IMAGE_PIXELS_COLORS_COLORS0_'
    target = 'FRAME_IMAGE_VIEWS0_'
    physical, allocation = original_gem(initial, colors[0])
    extent = 3 * 64 + 4 * 4
    require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
            (1, 3, 15, 0) and
            tuple(get(target + name) for name in
                  ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
            (4, 4, 64, 1, 1, 1) and allocation >= extent and
            public_multisample_writable(space, writable, get(target + 'BASE'), get(target + 'LIMIT')) ==
            (physical, physical + extent),
            'wrong original GLES polygon-offset-stencil-only-bypass color attachment')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    allowed = []
    for row in range(4):
        start = physical + row * 64
        allowed.append((start, start + 16))
        require(initial.read(start, 16) == black * 4,
                f'wrong initial GLES polygon-offset-stencil-only-bypass color row {row}')
        if returned is not None:
            actual = returned.read(start, 16)
            require(actual == red * 4,
                    f'wrong GLES polygon-offset-stencil-only-bypass color row {row}: {actual.hex()}')
    allowed.append(stencil_range)
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command


def verify_public_gles31_d32f_polygon_offset_draw(initial, returned, description, programs, capture_data,
                                                   observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0x00000000, 0xbf800000),
            'GLES d32f-polygon-offset did not program raster v2 offset state')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, 'tests.' + name) for name in
                  ('depthEnable', 'depthFunction', 'depthWrite')) == (1, 0, 1),
            'GLES d32f-polygon-offset did not program LESS depth testing with depth writes')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES d32f-polygon-offset resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES d32f-polygon-offset selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES d32f-polygon-offset upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES d32f-polygon-offset lost its original allocation or texel')
    require(tuple(get('FRAME_IMAGE_VIEWS4_' + name) for name in
                  ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
            (4, 4, 64, 1, 1, 1),
            'GLES d32f-polygon-offset lost its protected D32F depth view')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=3)
    if returned is not None:
        depth_physical, depth_limit = public_multisample_writable(
            space, writable, get('FRAME_IMAGE_VIEWS4_BASE'), get('FRAME_IMAGE_VIEWS4_LIMIT'))
        require(depth_limit - depth_physical == 208, 'GLES d32f-polygon-offset changed its depth extent')
        expected_row = struct.pack('<I', 0x3efffffe) * 4
        for row in range(4):
            depth_row = returned.read(depth_physical + row * 64, 16)
            require(depth_row == expected_row,
                    f'GLES d32f-polygon-offset changed depth row {row}: {depth_row.hex()}')
    return command




def verify_public_gles31_polygon_offset_point_bypass_draw(initial, returned, description, programs, capture_data,
                                                          observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((0.25, -0.25, 0, 1),), index_format=2)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0x00000000, 0x4b800000),
            'GLES polygon-offset-point-bypass did not program raster v2 offset state')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, 'tests.' + name) for name in
                  ('depthEnable', 'depthFunction', 'depthWrite')) == (1, 0, 1),
            'GLES polygon-offset-point-bypass did not program LESS depth testing with depth writes')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES polygon-offset-point-bypass resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset-point-bypass selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset-point-bypass upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset-point-bypass lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if 1 <= x <= 3 and y <= 2 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command




def verify_public_gles31_polygon_offset_line_bypass_draw(initial, returned, description, programs, capture_data,
                                                         observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.25, 0, 1), (0.75, -0.25, 0, 1)), index_format=2)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0x00000000, 0x4b800000),
            'GLES polygon-offset-line-bypass did not program raster v2 offset state')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, 'tests.' + name) for name in
                  ('depthEnable', 'depthFunction', 'depthWrite')) == (1, 0, 1),
            'GLES polygon-offset-line-bypass did not program LESS depth testing with depth writes')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES polygon-offset-line-bypass resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset-line-bypass selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset-line-bypass upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset-line-bypass lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if y == 1 and x < 3 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command




def verify_public_gles31_polygon_offset_no_depth_bypass_draw(initial, returned, description, programs, capture_data,
                                                             observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0x00000000, 0x4b800000),
            'GLES polygon-offset-no-depth-bypass did not program raster v2 offset state')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, 'tests.' + name) for name in
                  ('depthEnable', 'depthFunction', 'depthWrite')) == (0, 0, 0),
            'GLES polygon-offset-no-depth-bypass unexpectedly enabled depth testing')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES polygon-offset-no-depth-bypass resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset-no-depth-bypass selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset-no-depth-bypass upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset-no-depth-bypass lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=0)
    return command




def verify_public_gles31_polygon_offset_frag_depth_bypass_draw(initial, returned, description, programs, capture_data,
                                                               observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0x00000000, 0x4b800000),
            'GLES polygon-offset-frag-depth-bypass did not program raster v2 offset state')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('fragment.allowDepthOverride', 'tests.depthEnable', 'tests.depthFunction',
                   'tests.depthWrite')) == (1, 1, 0, 1),
            'GLES polygon-offset-frag-depth-bypass did not program shader depth override and LESS')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES polygon-offset-frag-depth-bypass resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset-frag-depth-bypass selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset-frag-depth-bypass upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset-frag-depth-bypass lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 2 + black * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command




def verify_public_gles31_polygon_offset_positive_draw(initial, returned, description, programs, capture_data,
                                                      observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0x3f800000, 0x3f800000),
            'GLES polygon-offset-positive did not program raster v2 offset state')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES polygon-offset-positive resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset-positive selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset-positive upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset-positive lost its original allocation or texel')
    black = bytes(4)
    rows = tuple(black * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command




def verify_public_gles31_polygon_offset_factor_draw(initial, returned, description, programs, capture_data,
                                                   observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0xbf800000, 0x00000000),
            'GLES polygon-offset-factor did not program raster v2 offset state')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES polygon-offset-factor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset-factor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset-factor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset-factor lost its original allocation or texel')
    black = bytes(4)
    rows = tuple(black * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command






def verify_public_gles31_polygon_offset_slope_draw(initial, returned, description, programs, capture_data,
                                                   observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(
            (-1, -1, 0, 1),
            (1, -1, 0, 1),
            (-1, 1, 0.5, 1),
            (-1, 1, 0.5, 1),
            (1, -1, 0, 1),
            (1, 1, 0.5, 1),
        ))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0xc0800000, 0x00000000),
            'GLES polygon-offset-slope did not program raster v2 offset state')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, 'tests.' + name) for name in
                  ('depthEnable', 'depthFunction', 'depthWrite')) == (1, 0, 1),
            'GLES polygon-offset-slope did not program LESS depth testing')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES polygon-offset-slope resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES polygon-offset-slope selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES polygon-offset-slope upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES polygon-offset-slope lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2,
                                       initial_rows=tuple(black * 4 for _ in range(4)))
    return command




def verify_public_gles31_depth_range_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0.9, 1), (3, -1, 0.9, 1), (-1, 3, 0.9, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-range resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-range selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-range upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-range lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command






def verify_public_gles31_depth_range_clamp_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0.9, 1), (3, -1, 0.9, 1), (-1, 3, 0.9, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-range-clamp resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-range-clamp selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-range-clamp upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-range-clamp lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(tuple(field(draw, dc, 'DRAW_VERTEX_VIEWPORT_' + name) for name in ('NEARDEPTH', 'FARDEPTH')) ==
            (0, 0x3f800000),
            'GLES depth-range-clamp did not clamp the viewport depth range to zero and one')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command








def verify_public_gles31_invalid_depth_state_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0.9, 1), (3, -1, 0.9, 1), (-1, 3, 0.9, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-depth-state resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-depth-state selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-depth-state upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-depth-state lost its original allocation or texel')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite')) == (1, 2, 1),
            'GLES invalid-depth-state did not preserve the GREATER depth function')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command








def verify_public_gles31_depth_greater_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0.9, 1), (3, -1, 0.9, 1), (-1, 3, 0.9, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-greater resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-greater selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-greater upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-greater lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command






def verify_public_gles31_depth_always_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0.9, 1), (3, -1, 0.9, 1), (-1, 3, 0.9, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-always resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-always selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-always upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-always lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command






def verify_public_gles31_depth_never_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0.1, 1), (3, -1, 0.1, 1), (-1, 3, 0.1, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-never resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-never selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-never upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-never lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(black * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command






def verify_public_gles31_depth_equal_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (-1, 3, 0, 1),
                                 (0, -1, 0, 1), (0, 3, 0, 1), (-1, 3, 0, 1),
                                 (0, -1, 0.25, 1), (1, -1, 0.25, 1), (0, 3, 0.25, 1),
                                 (1, -1, 0.25, 1), (1, 3, 0.25, 1), (0, 3, 0.25, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-equal resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-equal selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-equal upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-equal lost its original allocation or texel')
    black = bytes(4)
    green = bytes((0, 255, 0, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite')) == (1, 4, 0),
            'GLES depth-equal did not program the EQUAL depth function or Mesa writes-off mask')
    rows = tuple(green * 2 + black * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command


def verify_public_gles31_depth_stencil_combo_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, -0.25, 1), (-0.5, -1, -0.25, 1), (-1, 1, -0.25, 1),
                   (-0.5, -1, -0.25, 1), (-0.5, 1, -0.25, 1), (-1, 1, -0.25, 1),
                   (-0.5, -1, 0.25, 1), (0, -1, 0.25, 1), (-0.5, 1, 0.25, 1),
                   (0, -1, 0.25, 1), (0, 1, 0.25, 1), (-0.5, 1, 0.25, 1),
                   (0, -1, -0.25, 1), (0.5, -1, -0.25, 1), (0, 1, -0.25, 1),
                   (0.5, -1, -0.25, 1), (0.5, 1, -0.25, 1), (0, 1, -0.25, 1),
                   (0.5, -1, 0.25, 1), (1, -1, 0.25, 1), (0.5, 1, 0.25, 1),
                   (1, -1, 0.25, 1), (1, 1, 0.25, 1), (0.5, 1, 0.25, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-stencil-combo resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-stencil-combo selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-stencil-combo upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-stencil-combo lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite',
                   'tests.stencilEnable')) == (1, 0, 1, 1),
            'GLES depth-stencil-combo did not enable LESS depth and stencil testing')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (4, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES depth-stencil-combo wrong {face} EQUAL/KEEP state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x == 0 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4)
    return command


def verify_public_gles31_blend_depth_stencil_draw(initial, returned, description, programs, capture_data, observed_profile,
                                       *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, -0.25, 1), (-0.5, -1, -0.25, 1), (-1, 1, -0.25, 1),
                   (-0.5, -1, -0.25, 1), (-0.5, 1, -0.25, 1), (-1, 1, -0.25, 1),
                   (-0.5, -1, 0.25, 1), (0, -1, 0.25, 1), (-0.5, 1, 0.25, 1),
                   (0, -1, 0.25, 1), (0, 1, 0.25, 1), (-0.5, 1, 0.25, 1),
                   (0, -1, -0.25, 1), (0.5, -1, -0.25, 1), (0, 1, -0.25, 1),
                   (0.5, -1, -0.25, 1), (0.5, 1, -0.25, 1), (0, 1, -0.25, 1),
                   (0.5, -1, 0.25, 1), (1, -1, 0.25, 1), (0.5, 1, 0.25, 1),
                   (1, -1, 0.25, 1), (1, 1, 0.25, 1), (0.5, 1, 0.25, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-depth-stencil resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-depth-stencil selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-depth-stencil upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-depth-stencil lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask', 'tests.depthEnable',
                   'tests.depthFunction', 'tests.depthWrite', 'tests.stencilEnable')) ==
            (2, 2, 0, 4, 0, 1, 1, 0, 1, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07802223, 0, 0, 0),
            'GLES blend-depth-stencil did not program the expected indexed blend controls')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (4, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES blend-depth-stencil wrong {face} EQUAL/KEEP state')
    rows = tuple(b''.join((blended if x == 0 else clear) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command









def verify_public_gles31_depth_stencil_scissor_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, -0.25, 1), (-0.5, -1, -0.25, 1), (-1, 1, -0.25, 1),
                   (-0.5, -1, -0.25, 1), (-0.5, 1, -0.25, 1), (-1, 1, -0.25, 1),
                   (-0.5, -1, 0.25, 1), (0, -1, 0.25, 1), (-0.5, 1, 0.25, 1),
                   (0, -1, 0.25, 1), (0, 1, 0.25, 1), (-0.5, 1, 0.25, 1),
                   (0, -1, -0.25, 1), (0.5, -1, -0.25, 1), (0, 1, -0.25, 1),
                   (0.5, -1, -0.25, 1), (0.5, 1, -0.25, 1), (0, 1, -0.25, 1),
                   (0.5, -1, 0.25, 1), (1, -1, 0.25, 1), (0.5, 1, 0.25, 1),
                   (1, -1, 0.25, 1), (1, 1, 0.25, 1), (0.5, 1, 0.25, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-stencil-scissor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-stencil-scissor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-stencil-scissor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-stencil-scissor lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (0, 1, 2, 3),
            'GLES depth-stencil-scissor did not program the expected scissor rectangle')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite',
                   'tests.stencilEnable')) == (1, 0, 1, 1),
            'GLES depth-stencil-scissor did not enable LESS depth and stencil testing')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (4, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES depth-stencil-scissor wrong {face} EQUAL/KEEP state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x == 0 and (y == 1 or y == 2) else black)
                          for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4,
                                       initial_rows=tuple(black * 4 for _ in range(4)))
    return command








def verify_public_gles31_blend_stencil_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-stencil resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-stencil selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-stencil upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-stencil lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask', 'tests.depthEnable',
                   'tests.depthWrite', 'tests.stencilEnable')) == (2, 2, 0, 4, 0, 1, 0, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07802223, 0, 0, 0),
            'GLES blend-stencil did not program the expected additive blend and stencil state')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (4, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES blend-stencil wrong {face} EQUAL/KEEP state')
    rows = tuple(blended * 2 + clear * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command








def verify_public_gles31_stencil_two_sided_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (-1, 1, 0, 1),
                   (0, -1, 0, 1), (0, 1, 0, 1), (-1, 1, 0, 1),
                   (0, -1, 0, 1), (0, 1, 0, 1), (1, -1, 0, 1),
                   (1, -1, 0, 1), (0, 1, 0, 1), (1, 1, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES stencil-two-sided resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES stencil-two-sided selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES stencil-two-sided upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES stencil-two-sided lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthWrite', 'tests.stencilEnable')) == (0, 0, 1),
            'GLES stencil-two-sided did not enable stencil-only testing')
    for face, expected in (
            ('front', (4, 1, 0xff, 0x3f, 0, 3, 2)),
            ('back', (7, 0, 0x0f, 0xc0, 1, 4, 5))):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                expected, f'GLES stencil-two-sided wrong {face} state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x < 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4)
    return command








def verify_public_gles31_stencil_ops_wrap_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (-1, 1, 0, 1),
                   (0, -1, 0, 1), (0, 1, 0, 1), (-1, 1, 0, 1),
                   (0, -1, 0, 1), (0, 1, 0, 1), (1, -1, 0, 1),
                   (1, -1, 0, 1), (0, 1, 0, 1), (1, 1, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES stencil-ops-wrap resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES stencil-ops-wrap selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES stencil-ops-wrap upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES stencil-ops-wrap lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthWrite', 'tests.stencilEnable')) == (0, 0, 1),
            'GLES stencil-ops-wrap did not enable stencil-only testing')
    for face, expected in (
            ('front', (4, 1, 0xff, 0x3f, 6, 7, 2)),
            ('back', (7, 0, 0x0f, 0xc0, 1, 3, 0))):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                expected, f'GLES stencil-ops-wrap wrong {face} state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x < 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4,
                                       initial_rows=tuple(black * 4 for _ in range(4)))
    return command


def verify_public_gles31_invalid_stencil_state_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-stencil-state resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-stencil-state selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-stencil-state upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-stencil-state lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthWrite', 'tests.stencilEnable')) == (0, 0, 1),
            'GLES invalid-stencil-state did not enable stencil-only testing')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (4, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES invalid-stencil-state wrong {face} EQUAL/KEEP state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x < 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4)
    return command








def verify_public_gles31_stencil_notequal_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES stencil-notequal resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES stencil-notequal selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES stencil-notequal upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES stencil-notequal lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthWrite', 'tests.stencilEnable')) == (0, 0, 1),
            'GLES stencil-notequal did not enable stencil-only testing')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (5, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES stencil-notequal wrong {face} NOTEQUAL/KEEP state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x >= 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4)
    return command








def verify_public_gles31_stencil_less_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES stencil-less resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES stencil-less selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES stencil-less upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES stencil-less lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthWrite', 'tests.stencilEnable')) == (0, 0, 1),
            'GLES stencil-less did not enable stencil-only testing')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (0, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES stencil-less wrong {face} LESS/KEEP state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x < 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4)
    return command








def verify_public_gles31_stencil_greater_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES stencil-greater resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES stencil-greater selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES stencil-greater upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES stencil-greater lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthWrite', 'tests.stencilEnable')) == (0, 0, 1),
            'GLES stencil-greater did not enable stencil-only testing')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (2, 2, 0xff, 0xff, 0, 0, 0),
                f'GLES stencil-greater wrong {face} GREATER/KEEP state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x < 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4)
    return command








def verify_public_gles31_stencil_gequal_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES stencil-gequal resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES stencil-gequal selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES stencil-gequal upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES stencil-gequal lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthWrite', 'tests.stencilEnable')) == (0, 0, 1),
            'GLES stencil-gequal did not enable stencil-only testing')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (3, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES stencil-gequal wrong {face} GEQUAL/KEEP state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x < 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4)
    return command








def verify_public_gles31_stencil_lequal_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES stencil-lequal resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES stencil-lequal selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES stencil-lequal upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES stencil-lequal lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthWrite', 'tests.stencilEnable')) == (0, 0, 1),
            'GLES stencil-lequal did not enable stencil-only testing')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (1, 2, 0xff, 0xff, 0, 0, 0),
                f'GLES stencil-lequal wrong {face} LEQUAL/KEEP state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x >= 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4)
    return command








def verify_public_gles31_stencil_scissor_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES stencil-scissor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES stencil-scissor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES stencil-scissor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES stencil-scissor lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (1, 1, 3, 3),
            'GLES stencil-scissor did not program the expected scissor rectangle')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthWrite', 'tests.stencilEnable')) == (0, 0, 1),
            'GLES stencil-scissor did not enable stencil-only testing')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (4, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES stencil-scissor wrong {face} EQUAL/KEEP state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x == 1 and (y == 1 or y == 2) else black) for x in range(4))
                 for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4)
    return command








def verify_public_gles31_stencil_test_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES stencil-test resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES stencil-test selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES stencil-test upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES stencil-test lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthWrite', 'tests.stencilEnable')) == (0, 0, 1),
            'GLES stencil-test did not enable stencil-only testing')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (4, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES stencil-test wrong {face} EQUAL/KEEP state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x < 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4)
    return command






def verify_public_gles31_stencil_always_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES stencil-always resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES stencil-always selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES stencil-always upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES stencil-always lost its original allocation or texel')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthWrite', 'tests.stencilEnable')) == (0, 0, 1),
            'GLES stencil-always did not enable stencil-only testing')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (6, 0, 0xff, 0xff, 0, 0, 0),
                f'GLES stencil-always wrong {face} ALWAYS/KEEP state')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=4,
                                       initial_rows=tuple(black * 4 for _ in range(4)))
    return command


def verify_public_gles31_blend_depth_scissor_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, -0.25, 1), (3, -1, -0.25, 1), (-1, 3, -0.25, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-depth-scissor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-depth-scissor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-depth-scissor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-depth-scissor lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (1, 1, 3, 3),
            'GLES blend-depth-scissor-scissor did not program the expected scissor')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask', 'tests.depthEnable',
                   'tests.depthFunction', 'tests.depthWrite')) == (2, 2, 0, 4, 0, 1, 1, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07802223, 0, 0, 0),
            'GLES blend-depth-scissor-scissor did not program the expected blend or LESS depth state')
    rows = tuple(b''.join((blended if (1 <= x <= 2 and 1 <= y <= 2) else clear)
                          for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command




def verify_public_gles31_blend_depth_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (-1, 3, 0, 1),
                   (0, -1, 0, 1), (0, 3, 0, 1), (-1, 3, 0, 1),
                   (0, -1, -0.25, 1), (1, -1, -0.25, 1), (0, 3, -0.25, 1),
                   (1, -1, -0.25, 1), (1, 3, -0.25, 1), (0, 3, -0.25, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-depth resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-depth selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-depth upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-depth lost its original allocation or texel')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask', 'tests.depthEnable',
                   'tests.depthFunction', 'tests.depthWrite')) == (2, 2, 0, 4, 0, 1, 1, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07802223, 0, 0, 0),
            'GLES blend-depth did not program the expected blend or LESS depth state')
    rows = tuple(clear * 2 + blended * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command


def verify_public_gles31_depth_write_mask_draw(initial, returned, description, programs, capture_data,
                                               observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, -0.5, 1), (3, -1, -0.5, 1), (-1, 3, -0.5, 1),
                   (-1, -1, 0.5, 1), (0, -1, 0.5, 1), (-1, 3, 0.5, 1),
                   (0, -1, 0.5, 1), (0, 3, 0.5, 1), (-1, 3, 0.5, 1)),
        instance_data=b''.join(struct.pack('<4f', *v) for v in (
            (0, 0, 0, 0), (0, 0, 0, 0), (0, 0, 0, 0),
            (1, 0, 0, 0), (1, 0, 0, 0), (1, 0, 0, 0),
            (1, 0, 0, 0), (1, 0, 0, 0), (1, 0, 0, 0))),
        instance_divisor=0, instance_stride=16, instance_format=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-write-mask resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-write-mask selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-write-mask upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-write-mask lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    green = bytes((0, 255, 0, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite')) == (1, 0, 0),
            'GLES depth-write-mask did not program LESS with depth writes disabled')
    rows = tuple(green * 2 + red * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command


def d24_plane_positions():
    # One 1/256-pixel unit is 1/32768 in NDC under the 256-pixel viewport.
    xy = ((20687, -5770), (10807, 23062), (-6709, -14555))
    w = (21 / 16, 1, 1)
    first = (-3 * w[0] / 4 + 2**-23, -2**-24, -2**-24)
    delta = (2**-22, 3 * 2**-24, 3 * 2**-24)
    return tuple((x * w[i] / 32768, y * w[i] / 32768, first[i] + plane * delta[i], w[i])
                 for plane in (0, 1) for i, (x, y) in enumerate(xy))


def d24_plane_codes(positions):
    # Evaluate exact barycentrics at the sole scissored pixel center. Only
    # per-vertex window depth is rounded to binary32 before interpolation.
    codes, lower = [], None
    for start in (0, 3):
        triangle = [tuple(map(Fraction, p)) for p in positions[start:start + 3]]
        xy = [(32768*x/w, 32768*y/w) for x, y, z, w in triangle]
        weights = [fetch.edge(xy[i-2], xy[i-1], (128, 128)) for i in range(3)]
        require(weights == [1, 342192423, 534484848], 'changed D24 plane edge distances')
        depths = [Fraction(struct.unpack('<f', struct.pack('<f', (z+w)/(2*w)))[0]) for x, y, z, w in triangle]
        if lower is None:
            lower = depths
        else:
            require(all(b-a == Fraction(3, 1 << 25) for a, b in zip(lower, depths)),
                    'D24 planes must be separated by one common resolution step')
        depth = sum(z*weight for z, weight in zip(depths, weights)) / sum(weights)
        codes.append(round(depth * 0xffffff))
    return tuple(codes)


def verify_public_gles31_d24_depth_quantization_draw(initial, returned, description, programs, capture_data,
                                               observed_profile, *, owner_profile, translated=False):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=d24_plane_positions() if translated else (
            (-1, -1, -0.2500000596046448, 1),
            (3, -1, -0.2500000596046448, 1),
            (-1, 3, -0.2500000596046448, 1),
            (-1, -1, -0.25, 1),
            (3, -1, -0.25, 1),
            (-1, 3, -0.25, 1),
        ),
        instance_data=b''.join(struct.pack('<4f', *v) for v in (
            (0, 0, 1, 1),
            (0, 0, 1, 1),
            (0, 0, 1, 1),
            (1, 0, 0, 1),
            (1, 0, 0, 1),
            (1, 0, 0, 1),
        )),
        instance_divisor=0, instance_stride=16, instance_format=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES d24-depth-quantization resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES d24-depth-quantization selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES d24-depth-quantization upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES d24-depth-quantization lost its original allocation or texel')
    blue = bytes((0, 0, 255, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite')) == (1, 0, 0),
            'GLES d24-depth-quantization did not program LESS with depth writes disabled')
    if translated:
        draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
        dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
        require(tuple(field(draw, dc, 'DRAW_VERTEX_VIEWPORT_' + name) for name in
                      ('X', 'Y', 'EXTENTX', 'EXTENTY')) == (0xffffff80, 0xffffff80, 256, 256) and
                tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                      ('ENABLE', 'MINX', 'MINY', 'MAXX', 'MAXY')) == (1, 0, 0, 1, 1),
                'wrong D24 translated planes viewport or scissor')
        codes = d24_plane_codes(d24_plane_positions())
        require(codes == (0x7fffff, 0x800000), 'D24 reference codes no longer straddle the LESS test')
        rows = (blue + bytes(12), bytes(16), bytes(16), bytes(16))
    else:
        rows = tuple(blue * 4 for _ in range(4))
    require(tuple(get('FRAME_IMAGE_VIEWS4_' + name) for name in
                  ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
            (4, 4, 16, 1, 1, 1), 'wrong masked D24 attachment view')
    first, end = public_multisample_writable(space, writable, get('FRAME_IMAGE_VIEWS4_BASE'),
                                             get('FRAME_IMAGE_VIEWS4_LIMIT'))
    clears = struct.pack('<I', 0x800000 if translated else 0x600000) * 16
    require(end - first == len(clears) and initial.read(first, len(clears)) == clears, 'incorrect D24 clear depth')
    if returned is not None:
        require(returned.read(first, len(clears)) == clears, 'masked D24 draw modified a depth code')
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command


def verify_public_gles31_invalid_attribute_state_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-attribute-state resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-attribute-state selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-attribute-state upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-attribute-state lost its original allocation or texel')
    white = bytes((255, 255, 255, 255))
    rows = tuple(white * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_invalid_attribute_binding_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-attribute-binding resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-attribute-binding selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-attribute-binding upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-attribute-binding lost its original allocation or texel')
    white = bytes((255, 255, 255, 255))
    rows = tuple(white * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command






def verify_public_gles31_invalid_vertex_binding_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-vertex-binding resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-vertex-binding selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-vertex-binding upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-vertex-binding lost its original allocation or texel')
    white = bytes((255, 255, 255, 255))
    rows = tuple(white * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_blend_alpha_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-alpha resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-alpha selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-alpha upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-alpha lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x0780A8A9, 0, 0, 0),
            'GLES blend-alpha did not program the expected indexed blend controls')
    clear = bytes((0, 0, 255, 255))
    blended = bytes((255, 0, 0, 255))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command






def verify_public_gles31_blend_reverse_subtract_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-reverse-subtract resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-reverse-subtract selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-reverse-subtract upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-reverse-subtract lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07842223, 0, 0, 0),
            'GLES blend-reverse-subtract did not program the expected indexed blend controls')
    clear = bytes((192, 96, 48, 255))
    blended = bytes((128, 64, 32, 255))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command




def verify_public_gles31_blend_alpha_subtract_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-alpha-subtract resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-alpha-subtract selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-alpha-subtract upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-alpha-subtract lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07902223, 0, 0, 0),
            'GLES blend-alpha-subtract did not program the expected indexed blend controls')
    clear = bytes((64, 32, 16, 64))
    blended = bytes((192, 96, 48, 128))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command


def verify_public_gles31_blend_reverse_alpha_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-reverse-alpha resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-reverse-alpha selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-reverse-alpha upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-reverse-alpha lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07A02223, 0, 0, 0),
            'GLES blend-reverse-alpha did not program the expected indexed blend controls')
    clear = bytes((64, 32, 16, 192))
    blended = bytes((192, 96, 48, 128))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command






def verify_public_gles31_blend_cull_draw(initial, returned, description, programs, capture_data, observed_profile,
                                         *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (-1, -1, 0, 1),
                   (0, 3, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1), (1, 3, 0, 1),
                   (1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_CULLMODE') == 1 and
            field(draw, dc, 'DRAW_RASTER_FRONTFACECCW') == 1,
            'GLES blend-cull did not program the BACK cull mode with CCW front faces')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-cull resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-cull selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-cull upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-cull lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07802223, 0, 0, 0),
            'GLES blend-cull did not program the expected indexed blend controls')
    red = bytes((255, 0, 0, 255))
    clear = bytes(4)
    rows = tuple(red * 2 + clear * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command




def verify_public_gles31_blend_dst_alpha_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-dst-alpha resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-dst-alpha selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-dst-alpha upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-dst-alpha lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07801011, 0, 0, 0),
            'GLES blend-dst-alpha did not program the expected indexed blend controls')
    clear = bytes((0, 0, 255, 0))
    blended = bytes((0, 0, 0, 0))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command


def verify_public_gles31_blend_src_alpha_fract_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-src-alpha-fract resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-src-alpha-fract selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-src-alpha-fract upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-src-alpha-fract lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07800209, 0, 0, 0),
            'GLES blend-src-alpha-fract did not program the expected indexed blend controls')
    clear = bytes((0, 0, 255, 255))
    blended = bytes((128, 0, 0, 128))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command












def verify_public_gles31_blend_inv_dst_alpha_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-inv-dst-alpha resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-inv-dst-alpha selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-inv-dst-alpha upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-inv-dst-alpha lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07801213, 0, 0, 0),
            'GLES blend-inv-dst-alpha did not program the expected indexed blend controls')
    clear = bytes((0, 0, 255, 255))
    blended = bytes((0, 0, 0, 0))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command


def verify_public_gles31_blend_inv_src_color_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-inv-src-color resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-inv-src-color selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-inv-src-color upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-inv-src-color lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07800607, 0, 0, 0),
            'GLES blend-inv-src-color did not program the expected indexed blend controls')
    clear = bytes((255, 255, 255, 255))
    blended = bytes((0, 0, 0, 0))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command


def verify_public_gles31_blend_inv_dst_color_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-inv-dst-color resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-inv-dst-color selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-inv-dst-color upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-inv-dst-color lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07800E0F, 0, 0, 0),
            'GLES blend-inv-dst-color did not program the expected indexed blend controls')
    clear = bytes((255, 255, 255, 255))
    blended = bytes((0, 0, 0, 0))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command










def verify_public_gles31_blend_src_alpha_saturate_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-src-alpha-saturate resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-src-alpha-saturate selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-src-alpha-saturate upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-src-alpha-saturate lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07801415, 0, 0, 0),
            'GLES blend-src-alpha-saturate did not program the expected indexed blend controls')
    clear = bytes((0, 0, 255, 255))
    blended = bytes((0, 0, 0, 255))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command


def verify_public_gles31_blend_src_color_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-src-color resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-src-color selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-src-color upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-src-color lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07804041, 0, 0, 0),
            'GLES blend-src-color did not program the expected indexed blend controls')
    clear = bytes((255, 0, 0, 255))
    blended = bytes((255, 0, 0, 0))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command








def verify_public_gles31_blend_dst_color_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-dst-color resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-dst-color selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-dst-color upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-dst-color lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07800C0D, 0, 0, 0),
            'GLES blend-dst-color did not program the expected indexed blend controls')
    clear = bytes((255, 255, 0, 0))
    blended = bytes((255, 0, 0, 0))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command






def verify_public_gles31_blend_minmax_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-minmax resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-minmax selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-minmax upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-minmax lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07C62223, 0, 0, 0),
            'GLES blend-minmax did not program the expected indexed blend controls')
    clear = bytes((192, 96, 48, 0))
    blended = bytes((128, 64, 32, 255))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command




def verify_public_gles31_color_mask_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES color-mask resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES color-mask selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES color-mask upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES color-mask lost its original allocation or texel')
    magenta = bytes((255, 0, 255, 0))
    rows = tuple(magenta * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, channel_mask=5)
    return command


def verify_public_gles31_color_mask_zero_draw(initial, returned, description, programs, capture_data, observed_profile,
                                              *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES color-mask-zero resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES color-mask-zero selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES color-mask-zero upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES color-mask-zero lost its original allocation or texel')
    # Mesa removes blending when every color channel is masked, so the captured
    # state stays at baseline blend controls instead of the 0x07802223 ONE/ONE
    # word used when color writes are enabled.
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (1, 1, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0, 0, 0, 0),
            'GLES color-mask-zero did not bypass blending for a zero channel mask')
    clear = bytes((0, 0, 255, 255))
    rows = tuple(clear * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, channel_mask=0,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command


def verify_public_gles31_blend_subtract_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-subtract resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-subtract selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-subtract upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-subtract lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07822223, 0, 0, 0),
            'GLES blend-subtract did not program the expected indexed blend controls')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((128, 64, 32, 255))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command


def verify_public_gles31_blend_inv_constant_alpha_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-inv-constant-alpha resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-inv-constant-alpha selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-inv-constant-alpha upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-inv-constant-alpha lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07801C1D, 0, 0, 0) and
            struct.pack('<4I', *(field(state, sc, f'blend.constant[{i}]') for i in range(4))) ==
            struct.pack('<4f', 0.5, 0.5, 0.5, 0.5),
            'GLES blend-inv-constant-alpha did not program the expected indexed blend controls')
    blended = bytes((64, 32, 16, 127))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command








def verify_public_gles31_blend_inv_constant_color_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-inv-constant-color resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-inv-constant-color selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-inv-constant-color upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-inv-constant-color lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07801819, 0, 0, 0) and
            struct.pack('<4I', *(field(state, sc, f'blend.constant[{i}]') for i in range(4))) ==
            struct.pack('<4f', 0.5, 0.5, 0.5, 0.5),
            'GLES blend-inv-constant-color did not program the expected indexed blend controls')
    blended = bytes((64, 32, 16, 127))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command






def verify_public_gles31_blend_constant_alpha_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-constant-alpha resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-constant-alpha selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-constant-alpha upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-constant-alpha lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07801A1B, 0, 0, 0) and
            struct.pack('<4I', *(field(state, sc, f'blend.constant[{i}]') for i in range(4))) ==
            struct.pack('<4f', 0.25, 0.5, 0.75, 0.5),
            'GLES blend-constant-alpha did not program the expected indexed blend controls')
    blended = bytes((64, 32, 16, 127))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_blend_constant_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-constant resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-constant selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-constant upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-constant lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07801617, 0, 0, 0) and
            struct.pack('<4I', *(field(state, sc, f'blend.constant[{i}]') for i in range(4))) ==
            struct.pack('<4f', 0.25, 0.5, 1.0, 1.0),
            'GLES blend-constant did not program the expected indexed blend controls')
    blended = bytes((64, 128, 255, 255))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_blend_color_clamp_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-color-clamp resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-color-clamp selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-color-clamp upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-color-clamp lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    # Mesa forwards BlendColorUnclamped; the captured raw FP32 words are
    # 0xbe800000, 0x3fc00000, 0xc0000000, 0x40000000. Hardware clamps them
    # to (0, 1, 0, 1) for the normalized RGBA8 target.
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07801617, 0, 0, 0) and
            struct.pack('<4I', *(field(state, sc, f'blend.constant[{i}]') for i in range(4))) ==
            struct.pack('<4f', -0.25, 1.5, -2.0, 2.0),
            'GLES blend-color-clamp did not program the expected indexed blend controls')
    blended = bytes((0, 64, 0, 255))
    clear = bytes(4)
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command


def verify_public_gles31_invalid_blend_state_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
        color_mask=1)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-blend-state resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-blend-state selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-blend-state upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-blend-state lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07802223, 0, 0, 0),
            'GLES invalid-blend-state did not preserve the expected indexed blend controls')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, initial_rows=tuple(clear * 4 for _ in range(4)))
    return command




def verify_gles_additive_state(initial, space, writable, description, get, root):
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES additive-blend resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES additive-blend selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES additive-blend upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES additive-blend lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07802223, 0, 0, 0),
            'GLES additive-blend did not program the expected indexed blend controls')


def shared_edge_clip_positions(clockwise):
    scale = 2.0 ** (-40 if clockwise else 40)
    corners = []
    for x, y in ((-2, -2), (2, -2), (-2, 2), (2, 2)):
        w = 5 if x < 0 else 15
        corners.append(tuple(scale * value for value in (x * w, y * w, (x - y) * (4 * w // 5), w)))
    order = (1, 0, 2, 1, 2, 3) if clockwise else (0, 1, 2, 2, 1, 3)
    return tuple(corners[i] for i in order)


def shared_edge_clip_rows(clockwise):
    """Evaluate the two original triangles at window sample centers, without triangulating a clipped fan."""
    positions = shared_edge_clip_positions(clockwise)
    scale = Fraction(2) ** (-40 if clockwise else 40)

    def pixel(x, y):
        center = (Fraction(2*x-3, 4), Fraction(2*y-3, 4))
        # The bottom-left triangle owns exact ties on its descending diagonal.
        start = 0 if sum(center) <= 0 else 3
        clip = [tuple(map(Fraction, p)) for p in positions[start:start+3]]
        ndc = [(a/w, b/w, z/w) for a, b, z, w in clip]
        area = fetch.edge(*ndc)
        weights = [fetch.edge(ndc[i-2], ndc[i-1], center) / area for i in range(3)]
        require(min(weights) >= 0 and sum(weights) == 1, 'sample outside the selected triangle')
        depth = sum(weights[i] * ndc[i][2] for i in range(3))
        if abs(depth) > 1:
            return bytes(4)
        inverse_w = sum(weights[i] / clip[i][3] for i in range(3))
        smooth = 7 / (scale * inverse_w)
        flat = 4 * clip[-1][3] / scale
        return bytes((round(smooth), round(flat), round((depth + 1) * 50), 64 if area > 0 else 32))

    return tuple(b''.join(pixel(x, y) for x in range(4)) for y in range(4))


def verify_public_gles31_shared_edge_clip_draw(initial, returned, description, programs, capture_data,
                                               observed_profile, *, owner_profile, clockwise=False):
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile,
        positions=shared_edge_clip_positions(clockwise), index_count=6)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_VERTEX_GEOMETRY_TOPOLOGY') == 4 and
            field(draw, dc, 'DRAW_RASTER_FRONTFACECCW') == 1 and field(draw, dc, 'DRAW_RASTER_CULLMODE') == 0 and
            vertex('INPUT_BINDINGS0_DIVISOR') == 0 and 'indexView' not in description and
            vertex('VARYINGMASK') == 0x11 and field(draw, dc, 'DRAW_VERTEX_GEOMETRY_FLATMASK') == 0x10,
            'wrong shared-edge triangle order, facing state or interpolation')
    verify_gles_additive_state(initial, space, writable, description, get, root)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       shared_edge_clip_rows(clockwise))
    return command


def verify_public_gles31_additive_blend_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
        color_mask=1)
    verify_gles_additive_state(initial, space, writable, description, get, root)
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 96, 48, 255))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, initial_rows=tuple(clear * 4 for _ in range(4)))
    return command


def verify_public_gles31_blend_separate_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-separate resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-separate selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-separate upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-separate lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07802023, 0, 0, 0),
            'GLES blend-separate did not program the expected indexed blend controls')
    clear = bytes((64, 32, 16, 0))
    blended = bytes((192, 96, 48, 0))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, initial_rows=tuple(clear * 4 for _ in range(4)))
    return command




def verify_public_gles31_blend_mask_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES blend-mask resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES blend-mask selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES blend-mask upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES blend-mask lost its original allocation or texel')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask')) == (2, 2, 0, 4, 0, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x02802223, 0, 0, 0),
            'GLES blend-mask did not program the expected indexed blend controls')
    clear = bytes((64, 32, 16, 255))
    blended = bytes((192, 32, 48, 255))
    rows = tuple(blended * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, channel_mask=5,
                                       initial_rows=tuple(clear * 4 for _ in range(4)))
    return command


def verify_gl_program_sources(initial, space, writable, description, programs, vertex_pc, fragment_pc):
    require(len(programs) == len(description['programs']) == 2,
            'missing original GLES programs')
    for code, view, pc in zip(programs, description['programs'],
                              (vertex_pc, fragment_pc), strict=True):
        physical, size = original_gem(initial, view['allocation'])
        offset = uint(view['offset'])
        require(0 < len(code) == view['codeBytes'] <= 2048 and len(code) % 4 == 0 and
                view['entry'] == 0 and offset + len(code) <= size and
                initial.read(physical + offset, len(code)) == code and
                initial.read(space.physical(pc, len(code), executable=True), len(code)) == code and
                all(end <= physical or start >= physical + size for start, end in writable),
                'private RX changed an original GLES shader')


def verify_public_gles31_full_input_draw(initial, returned, description, programs, capture_data,
                                         observed_profile, *, owner_profile, index_width):
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile,
        color_mask=15, full_attributes=True)
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    width = index_width
    require(vertex('ATTRIBUTESLOTS') == len(description['bindings']) == 16 and
            vertex('INPUT_COUNT') == 9 and vertex('INPUT_INSTANCES') == 4 and vertex('INPUT_RESTART') == 1 and
            vertex('INPUT_FIRSTVERTEX') == vertex('INPUT_FIRSTINDEX') == 0 and
            vertex('INPUT_INDEXFORMAT') == width.bit_length() and
            vertex('INPUT_BASEVERTEX') == (1 << 32) - (1 << (8 * width - 1)) and
            field(draw, dc, 'DRAW_VERTEX_GEOMETRY_TOPOLOGY') == {1: 4, 2: 5, 4: 6}[width],
            'wrong indexed instanced GLES input range, restart, base vertex or topology')
    require(vertex('VARYINGSLOTS') == field(state, sc, 'fragment.varyingSlots') == 16 and
            vertex('VARYINGMASK') == (1 << 64) - 1 and
            field(draw, dc, 'DRAW_VERTEX_GEOMETRY_FLATMASK') == ((1 << 20) - 1) << 36 and
            field(state, sc, 'fragment.centroidMask') == 0xff << 56 and
            field(state, sc, 'fragment.colorSlots') == 4,
            'wrong GLES full-input interpolation masks or outputs')
    verify_gl_program_sources(initial, space, writable, description, programs,
                              vertex('SHADERPC'), field(state, sc, 'fragment.shaderPc'))

    sources = set()

    def checked_buffer(allocation, prefix, offset, expected):
        start, size = original_gem(initial, allocation)
        base, length = vertex(prefix + 'BASE'), len(expected) - offset
        require(start not in sources and size >= len(expected) and
                vertex(prefix + 'LIMIT') == base + length and space.physical(base, length) == start + offset and
                all(end <= start or begin >= start + size for begin, end in writable),
                f'wrong GLES full-input {prefix} allocation, range or permission')
        sources.add(start)
        data = initial.read(start, len(expected))
        require(data == expected, f'wrong GLES full-input {prefix} bytes or padding')
        return data

    view = description.get('indexView')
    offset = 64 - width
    require(view is not None and uint(view['offset']) == offset and uint(view['bytes']) == 9 * width,
            'wrong GLES full-input element view')
    indices = checked_buffer(view['allocation'], 'INPUT_INDICES_', offset,
                             b'\xd3' * offset + fetch.index_stream(width))[offset:]
    buffers = []
    for slot, allocation in enumerate(description['bindings']):
        attr = f'INPUT_ATTRIBUTES{slot}_'
        buf = f'INPUT_BINDINGS{slot}_'
        origin, relative, stride = fetch.layout(slot)
        require(vertex(attr + 'ENABLED') == 1 and vertex(attr + 'BINDINGINDEX') == slot and
                vertex(attr + 'FORMAT') == fetch.FORMATS[width][slot] and
                vertex(attr + 'COMPONENTS') == fetch.COMPONENTS[slot] and vertex(attr + 'OFFSET') == relative and
                vertex(buf + 'STRIDE') == stride and vertex(buf + 'DIVISOR') == fetch.DIVISORS[slot],
                f'wrong GLES full-input attribute or binding {slot}')
        buffers.append(checked_buffer(allocation, buf, origin, fetch.binding_bytes(width, slot)))
    return verify_gles_four_color_images(initial, returned, description, command, space, job, get, vertex,
                                         writable, root, fetch.images(width, indices, buffers))


def verify_public_gles31_four_attachments_draw(initial, returned, description, programs, capture_data,
                                                observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        color_mask=15,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    expected = (bytes((255, 0, 0, 255)), bytes((0, 255, 0, 255)),
                bytes((0, 0, 255, 255)), bytes((64, 128, 192, 255)))
    return verify_gles_four_color_images(initial, returned, description, command, space, job, get, vertex,
                                         writable, root, tuple(pixel * 16 for pixel in expected))


def verify_gles_four_color_images(initial, returned, description, command, space, job, get, vertex,
                                   writable, root, expected):
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    colors = description['colors']
    require(len(views) == 1 and len(colors) == 4,
            'wrong GLES four-attachment resource count')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES four-attachment resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES four-attachment selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES four-attachment upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES four-attachment lost its original allocation or texel')
    extent = 3 * 64 + 4 * 4
    allowed = []
    destinations = set()
    for slot in range(4):
        color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        target = f'FRAME_IMAGE_VIEWS{slot}_'
        physical, allocation = original_gem(initial, colors[slot])
        require(physical not in destinations, 'aliased GLES four-attachment outputs')
        destinations.add(physical)
        require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
                (1, 3, 15, 0) and get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 0 and
                tuple(get(target + name) for name in
                      ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 4, 64, 1, 1, 1) and allocation >= extent and
                public_multisample_writable(space, writable, get(target + 'BASE'), get(target + 'LIMIT')) ==
                (physical, physical + extent), f'wrong original GLES four-attachment slot {slot}')
        for row in range(4):
            start = physical + row * 64
            allowed.append((start, start + 16))
            require(initial.read(start, 16) == bytes(16),
                    f'wrong initial GLES four-attachment slot {slot} row {row}')
            if returned is not None:
                actual = returned.read(start, 16)
                wanted = expected[slot][16 * row:16 * (row + 1)]
                require(actual == wanted, f'wrong GLES four-attachment slot {slot} row {row}: '
                                         f'{actual.hex()} expected {wanted.hex()}')
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command


def verify_public_gles31_four_attachments_blend_depth_draw(initial, returned, description, programs, capture_data,
                                                           observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        color_mask=15,
        positions=((-1, -1, -0.25, 1), (0, -1, -0.25, 1), (-1, 1, -0.25, 1),
                   (0, -1, -0.25, 1), (0, 1, -0.25, 1), (-1, 1, -0.25, 1),
                   (0, -1, 0.25, 1), (1, -1, 0.25, 1), (0, 1, 0.25, 1),
                   (1, -1, 0.25, 1), (1, 1, 0.25, 1), (0, 1, 0.25, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    colors = description['colors']
    require(len(views) == 1 and len(colors) == 4,
            'wrong GLES four-attachment-blend-depth resource count')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES four-attachment-blend-depth resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES four-attachment-blend-depth selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES four-attachment-blend-depth upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES four-attachment-blend-depth lost its original allocation or texel')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask', 'tests.depthEnable',
                   'tests.depthFunction', 'tests.depthWrite', 'tests.stencilEnable')) ==
            (2, 2, 0, 4, 0, 15, 1, 0, 1, 0) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x06802223, 0x06802223, 0x06802223, 0x06802223),
            'GLES four-attachment-blend-depth did not program indexed additive blend and LESS depth')
    expected = (bytes((192, 32, 48, 255)), bytes((64, 32, 80, 255)),
                bytes((96, 32, 144, 255)), bytes((255, 32, 16, 255)))
    clear = bytes((64, 32, 16, 255))
    extent = 3 * 64 + 4 * 4
    allowed = []
    for slot in range(4):
        color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        target = f'FRAME_IMAGE_VIEWS{slot}_'
        physical, allocation = original_gem(initial, colors[slot])
        require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
                (1, 3, 13, 0) and get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 4 and
                tuple(get(target + name) for name in
                      ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 4, 64, 1, 1, 1) and allocation >= extent and
                public_multisample_writable(space, writable, get(target + 'BASE'), get(target + 'LIMIT')) ==
                (physical, physical + extent),
                f'wrong original GLES four-attachment-blend-depth slot {slot}')
        for row in range(4):
            start = physical + row * 64
            allowed.append((start, start + 16))
            require(initial.read(start, 16) == clear * 4,
                    f'wrong initial GLES four-attachment-blend-depth slot {slot} row {row}')
            if returned is not None:
                require(returned.read(start, 16) == expected[slot] * 2 + clear * 2,
                        f'wrong GLES four-attachment-blend-depth slot {slot} row {row}')
    require(tuple(get('FRAME_IMAGE_VIEWS4_' + name) for name in
                  ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
            (4, 4, 16, 1, 1, 1),
            'GLES four-attachment-blend-depth lost its protected depth-stencil view')
    depth_range = public_multisample_writable(space, writable, get('FRAME_IMAGE_VIEWS4_BASE'),
                                               get('FRAME_IMAGE_VIEWS4_LIMIT'))
    require(depth_range[1] - depth_range[0] == 64,
            'GLES four-attachment-blend-depth changed its protected depth-stencil extent')
    allowed.append(depth_range)
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command




def verify_public_gles31_four_attachments_blend_depth_stencil_draw(initial, returned, description, programs, capture_data,
                                                           observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        color_mask=15,
        positions=((-1, -1, -0.25, 1), (0, -1, -0.25, 1), (-1, 1, -0.25, 1),
                   (0, -1, -0.25, 1), (0, 1, -0.25, 1), (-1, 1, -0.25, 1),
                   (0, -1, 0.25, 1), (1, -1, 0.25, 1), (0, 1, 0.25, 1),
                   (1, -1, 0.25, 1), (1, 1, 0.25, 1), (0, 1, 0.25, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    colors = description['colors']
    require(len(views) == 1 and len(colors) == 4,
            'wrong GLES four-attachment-blend-depth-stencil resource count')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES four-attachment-blend-depth-stencil resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES four-attachment-blend-depth-stencil selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES four-attachment-blend-depth-stencil upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES four-attachment-blend-depth-stencil lost its original allocation or texel')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask', 'tests.depthEnable',
                   'tests.depthFunction', 'tests.depthWrite', 'tests.stencilEnable')) ==
            (2, 2, 0, 4, 0, 15, 1, 0, 1, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x06802223, 0x06802223, 0x06802223, 0x06802223),
            'GLES four-attachment-blend-depth-stencil did not program indexed additive blend and LESS depth')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (4, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES four-attachment-blend-depth-stencil wrong {face} stencil state')
    expected = (bytes((192, 32, 48, 255)), bytes((64, 32, 80, 255)),
                bytes((96, 32, 144, 255)), bytes((255, 32, 16, 255)))
    clear = bytes((64, 32, 16, 255))
    extent = 3 * 64 + 4 * 4
    allowed = []
    for slot in range(4):
        color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        target = f'FRAME_IMAGE_VIEWS{slot}_'
        physical, allocation = original_gem(initial, colors[slot])
        require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
                (1, 3, 13, 0) and get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 4 and
                tuple(get(target + name) for name in
                      ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 4, 64, 1, 1, 1) and allocation >= extent and
                public_multisample_writable(space, writable, get(target + 'BASE'), get(target + 'LIMIT')) ==
                (physical, physical + extent),
                f'wrong original GLES four-attachment-blend-depth-stencil slot {slot}')
        for row in range(4):
            start = physical + row * 64
            allowed.append((start, start + 16))
            require(initial.read(start, 16) == clear * 4,
                    f'wrong initial GLES four-attachment-blend-depth-stencil slot {slot} row {row}')
            if returned is not None:
                require(returned.read(start, 16) == expected[slot] * 2 + clear * 2,
                        f'wrong GLES four-attachment-blend-depth-stencil slot {slot} row {row}')
    require(tuple(get('FRAME_IMAGE_VIEWS4_' + name) for name in
                  ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
            (4, 4, 16, 1, 1, 1),
            'GLES four-attachment-blend-depth-stencil lost its protected depth-stencil view')
    depth_range = public_multisample_writable(space, writable, get('FRAME_IMAGE_VIEWS4_BASE'),
                                               get('FRAME_IMAGE_VIEWS4_LIMIT'))
    require(depth_range[1] - depth_range[0] == 64,
            'GLES four-attachment-blend-depth-stencil changed its protected depth-stencil extent')
    allowed.append(depth_range)
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command



def verify_public_gles31_four_attachments_blend_depth_scissor_draw(initial, returned, description, programs, capture_data,
                                                           observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        color_mask=15,
        positions=((-1, -1, -0.25, 1), (0, -1, -0.25, 1), (-1, 1, -0.25, 1),
                   (0, -1, -0.25, 1), (0, 1, -0.25, 1), (-1, 1, -0.25, 1),
                   (0, -1, 0.25, 1), (1, -1, 0.25, 1), (0, 1, 0.25, 1),
                   (1, -1, 0.25, 1), (1, 1, 0.25, 1), (0, 1, 0.25, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    colors = description['colors']
    require(len(views) == 1 and len(colors) == 4,
            'wrong GLES four-attachment-blend-depth-scissor resource count')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES four-attachment-blend-depth-scissor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES four-attachment-blend-depth-scissor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES four-attachment-blend-depth-scissor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES four-attachment-blend-depth-scissor lost its original allocation or texel')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask', 'tests.depthEnable',
                   'tests.depthFunction', 'tests.depthWrite', 'tests.stencilEnable')) ==
            (2, 2, 0, 4, 0, 15, 1, 0, 1, 0) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x06802223, 0x06802223, 0x06802223, 0x06802223),
            'GLES four-attachment-blend-depth-scissor did not program indexed additive blend and LESS depth')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (0, 0, 1, 4),
            'GLES four-attachment-blend-depth-scissor did not program the expected scissor')
    expected = (bytes((192, 32, 48, 255)), bytes((64, 32, 80, 255)),
                bytes((96, 32, 144, 255)), bytes((255, 32, 16, 255)))
    clear = bytes((64, 32, 16, 255))
    extent = 3 * 64 + 4 * 4
    allowed = []
    for slot in range(4):
        color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        target = f'FRAME_IMAGE_VIEWS{slot}_'
        physical, allocation = original_gem(initial, colors[slot])
        require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
                (1, 3, 13, 0) and get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 4 and
                tuple(get(target + name) for name in
                      ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 4, 64, 1, 1, 1) and allocation >= extent and
                public_multisample_writable(space, writable, get(target + 'BASE'), get(target + 'LIMIT')) ==
                (physical, physical + extent),
                f'wrong original GLES four-attachment-blend-depth-scissor slot {slot}')
        for row in range(4):
            start = physical + row * 64
            allowed.append((start, start + 16))
            require(initial.read(start, 16) == clear * 4,
                    f'wrong initial GLES four-attachment-blend-depth-scissor slot {slot} row {row}')
            if returned is not None:
                require(returned.read(start, 16) == expected[slot] + clear * 3,
                        f'wrong GLES four-attachment-blend-depth-scissor slot {slot} row {row}')
    require(tuple(get('FRAME_IMAGE_VIEWS4_' + name) for name in
                  ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
            (4, 4, 16, 1, 1, 1),
            'GLES four-attachment-blend-depth-scissor lost its protected depth-stencil view')
    depth_range = public_multisample_writable(space, writable, get('FRAME_IMAGE_VIEWS4_BASE'),
                                               get('FRAME_IMAGE_VIEWS4_LIMIT'))
    require(depth_range[1] - depth_range[0] == 64,
            'GLES four-attachment-blend-depth-scissor changed its protected depth-stencil extent')
    allowed.append(depth_range)
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command



def verify_public_gles31_four_attachments_independent_blend_draw(initial, returned, description, programs, capture_data,
                                                           observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        color_mask=15,
        positions=((-1, -1, -0.25, 1), (0, -1, -0.25, 1), (-1, 1, -0.25, 1),
                   (0, -1, -0.25, 1), (0, 1, -0.25, 1), (-1, 1, -0.25, 1),
                   (0, -1, 0.25, 1), (1, -1, 0.25, 1), (0, 1, 0.25, 1),
                   (1, -1, 0.25, 1), (1, 1, 0.25, 1), (0, 1, 0.25, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    colors = description['colors']
    require(len(views) == 1 and len(colors) == 4,
            'wrong GLES four-attachment-independent-blend resource count')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES four-attachment-independent-blend resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES four-attachment-independent-blend selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES four-attachment-independent-blend upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES four-attachment-independent-blend lost its original allocation or texel')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask', 'tests.depthEnable',
                   'tests.depthFunction', 'tests.depthWrite', 'tests.stencilEnable')) ==
            (2, 2, 0, 4, 0, 15, 1, 0, 1, 0) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07800223, 0x06822023, 0x07842223, 0x03800000),
            f'GLES four-attachment-independent-blend did not program the expected indexed blend controls: '
            f'{tuple(hex(field(state, sc, f"blend.buffers[{i}]")) for i in range(4))}')
    expected = (bytes((192, 96, 48, 255)), bytes((128, 32, 48, 255)),
                bytes((48, 32, 8, 255)), bytes((192, 128, 0, 255)))
    clear = bytes((64, 32, 16, 255))
    extent = 3 * 64 + 4 * 4
    allowed = []
    for slot in range(4):
        color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        target = f'FRAME_IMAGE_VIEWS{slot}_'
        physical, allocation = original_gem(initial, colors[slot])
        require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
                (1, 3, (15, 13, 15, 7)[slot], 0) and get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 4 and
                tuple(get(target + name) for name in
                      ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 4, 64, 1, 1, 1) and allocation >= extent and
                public_multisample_writable(space, writable, get(target + 'BASE'), get(target + 'LIMIT')) ==
                (physical, physical + extent),
                f'wrong original GLES four-attachment-independent-blend slot {slot}')
        for row in range(4):
            start = physical + row * 64
            allowed.append((start, start + 16))
            require(initial.read(start, 16) == clear * 4,
                    f'wrong initial GLES four-attachment-independent-blend slot {slot} row {row}')
            if returned is not None:
                require(returned.read(start, 16) == expected[slot] * 2 + clear * 2,
                        f'wrong GLES four-attachment-independent-blend slot {slot} row {row}')
    require(tuple(get('FRAME_IMAGE_VIEWS4_' + name) for name in
                  ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
            (4, 4, 16, 1, 1, 1),
            'GLES four-attachment-independent-blend lost its protected depth-stencil view')
    depth_range = public_multisample_writable(space, writable, get('FRAME_IMAGE_VIEWS4_BASE'),
                                               get('FRAME_IMAGE_VIEWS4_LIMIT'))
    require(depth_range[1] - depth_range[0] == 64,
            'GLES four-attachment-independent-blend changed its protected depth-stencil extent')
    allowed.append(depth_range)
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command


def verify_public_gles31_four_attachments_independent_blend_depth_stencil_draw(
        initial, returned, description, programs, capture_data, observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        color_mask=15,
        positions=((-1, -1, -0.25, 1), (-0.5, -1, -0.25, 1), (-1, 1, -0.25, 1),
                   (-0.5, -1, -0.25, 1), (-0.5, 1, -0.25, 1), (-1, 1, -0.25, 1),
                   (-0.5, -1, 0.25, 1), (0, -1, 0.25, 1), (-0.5, 1, 0.25, 1),
                   (0, -1, 0.25, 1), (0, 1, 0.25, 1), (-0.5, 1, 0.25, 1),
                   (0, -1, -0.25, 1), (0.5, -1, -0.25, 1), (0, 1, -0.25, 1),
                   (0.5, -1, -0.25, 1), (0.5, 1, -0.25, 1), (0, 1, -0.25, 1),
                   (0.5, -1, 0.25, 1), (1, -1, 0.25, 1), (0.5, 1, 0.25, 1),
                   (1, -1, 0.25, 1), (1, 1, 0.25, 1), (0.5, 1, 0.25, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    colors = description['colors']
    require(len(views) == 1 and len(colors) == 4,
            'wrong GLES four-attachment-independent-blend-depth-stencil resource count')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES four-attachment-independent-blend-depth-stencil resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES four-attachment-independent-blend-depth-stencil selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES four-attachment-independent-blend-depth-stencil upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES four-attachment-independent-blend-depth-stencil lost its original allocation or texel')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'fragment.version',
                   'fragment.sampleMode', 'fragment.colorMask', 'tests.depthEnable',
                   'tests.depthFunction', 'tests.depthWrite', 'tests.stencilEnable')) ==
            (2, 2, 0, 4, 0, 15, 1, 0, 1, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07800223, 0x06822023, 0x07842223, 0x03800000),
            'GLES four-attachment-independent-blend-depth-stencil did not program indexed blend, depth and stencil state')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (4, 1, 0xff, 0xff, 0, 0, 0),
                f'GLES four-attachment-independent-blend-depth-stencil wrong {face} stencil state')
    expected = (bytes((192, 96, 48, 255)), bytes((128, 32, 48, 255)),
                bytes((48, 32, 8, 255)), bytes((192, 128, 0, 255)))
    clear = bytes((64, 32, 16, 255))
    extent = 3 * 64 + 4 * 4
    allowed = []
    for slot in range(4):
        color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        target = f'FRAME_IMAGE_VIEWS{slot}_'
        physical, allocation = original_gem(initial, colors[slot])
        require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
                (1, 3, (15, 13, 15, 7)[slot], 0) and get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 4 and
                tuple(get(target + name) for name in
                      ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 4, 64, 1, 1, 1) and allocation >= extent and
                public_multisample_writable(space, writable, get(target + 'BASE'), get(target + 'LIMIT')) ==
                (physical, physical + extent),
                f'wrong original GLES four-attachment-independent-blend-depth-stencil slot {slot}')
        for row in range(4):
            start = physical + row * 64
            allowed.append((start, start + 16))
            require(initial.read(start, 16) == clear * 4,
                    f'wrong initial GLES four-attachment-independent-blend-depth-stencil slot {slot} row {row}')
            if returned is not None:
                require(returned.read(start, 16) == expected[slot] + clear * 3,
                        f'wrong GLES four-attachment-independent-blend-depth-stencil slot {slot} row {row}')
    require(tuple(get('FRAME_IMAGE_VIEWS4_' + name) for name in
                  ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
            (4, 4, 16, 1, 1, 1),
            'GLES four-attachment-independent-blend-depth-stencil lost its protected depth-stencil view')
    depth_range = public_multisample_writable(space, writable, get('FRAME_IMAGE_VIEWS4_BASE'),
                                               get('FRAME_IMAGE_VIEWS4_LIMIT'))
    require(depth_range[1] - depth_range[0] == 64,
            'GLES four-attachment-independent-blend-depth-stencil changed its protected depth-stencil extent')
    allowed.append(depth_range)
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command


def full_combo_default_word(index):
    return 1 + (5 * index + 3 * (index // 4)) % 31


def full_combo_varying_numerator(index, component):
    if index < 15:
        return 4 * index + component + 1
    return ((component + 1) % 4) + 1


def full_combo_expected_pixel(slot):
    result = bytearray(4)
    for component in range(4):
        numerator = sum(full_combo_varying_numerator(index, component)
                        for index in range(4 * slot, 4 * slot + 4))
        if slot == 0 and component == 0:
            numerator += sum(8 * block for block in range(1, 12))
            numerator += full_combo_default_word(0) + full_combo_default_word(1023)
        require(0 <= numerator < 1024 and (255 * numerator) % 1024 != 512,
                'invalid full-resource-combo expected color')
        byte = (255 * numerator + 512) // 1024
        if slot == 0 and component == 0:
            byte += 64
        require(byte <= 255, 'invalid full-resource-combo expected byte')
        result[component] = byte
    return bytes(result)


def full_combo_attribute_bytes(index):
    if index == 15:
        return struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    values = [full_combo_varying_numerator(index, component) / 1024 for component in range(4)]
    return struct.pack('<12f', *(value for _ in range(3) for value in values))


def full_combo_texel(slot):
    return bytes((64 if slot == 15 else 0, 8 * slot, 16 * slot, 255))


def full_combo_ubo_blocks():
    blocks = [struct.pack('<4i', 15, 1, 2, 3)]
    for block in range(1, 12):
        blocks.append(struct.pack('<4f', *((8 * block + component) / 1024
                                           for component in range(4))))
    return blocks


def full_combo_default_bytes():
    return struct.pack('<1024f', *(full_combo_default_word(index) / 1024
                                   for index in range(1024)))


def dual_stage_pixel(slot, *, split=False):
    # Each group of four constant varyings supplies the base RGBA numerator.
    # Vertex contributions reach target 0 through v[0], fragment ones go to 1.
    totals = [sum(full_combo_varying_numerator(i, c) for i in range(4 * slot, 4 * slot + 4))
              for c in range(4)]
    if slot < 2:
        totals[0] += 4 * (gl_default_uniform_word(slot, 0) + gl_default_uniform_word(slot, 1023) +
                          sum(gl_uniform_block_word(slot, block, 4095) for block in range(12)))
    rgba = [(255 * total + 512) // 1024 for total in totals]
    if slot < 2:
        # The two sampled columns have red bytes 1..16 and 17..32. Stage
        # reversal swaps the low and high halves selected for each texel.
        if split and slot:
            rgba[2] += 8 * 4
            rgba[3] += 8 * 4
        rgba[2] += sum(range(9, 17) if slot else range(1, 9))
        rgba[3] += sum(range(17, 25) if slot else range(25, 33))
    return bytes(rgba)


DUAL_STAGE_CLEAR = bytes((32, 64, 72, 9))


def dual_stage_indexed_pixel(slot, *, split=False):
    r, g, b, a = dual_stage_pixel(slot, split=split)
    dr, dg, db, da = DUAL_STAGE_CLEAR
    if slot == 0:
        value = (r + dr, g + dg, b + db, a)
    elif slot == 1:
        value = (r - dr, dg, b - db, da)
    elif slot == 2:
        value = (dr - r, dg - g, db - b, a + da)
    else:
        value = (r, g, b, da)
    return bytes(max(0, min(255, channel)) for channel in value)


def dual_stage_sample_row(slot, row, samples):
    # Scissor keeps rows 1 and 2. Inverted half coverage at 4x keeps samples
    # 2 and 3. Depth and stencil then admit only column zero for color.
    if slot == 4:
        clear = (0x01ffffff, 0x01400000, 0x02ffffff, 0x02400000)
        # Pass inverts stencil and writes depth. Depth failure zeros stencil.
        # Stencil failure increments it before the depth comparison.
        tested = (0xfe800000, 0x00400000, 0x03ffffff, 0x03400000)
        before = [struct.pack('<I', word) for word in clear]
        after = [struct.pack('<I', word) for word in tested]
    else:
        before = [DUAL_STAGE_CLEAR] * 4
        after = [dual_stage_indexed_pixel(slot, split=samples == 4), *before[1:]]
    return b''.join(after[x] if row in (1, 2) and (samples == 1 or sample >= 2) else before[x]
                    for x in range(4) for sample in range(samples))


def verify_dual_stage_tests(initial, returned, space, writable, get, state, sc, draw, dc, samples):
    require(tuple(field(state, sc, name) for name in
                  ('version', 'blend.version', 'blend.enable', 'tests.depthEnable', 'tests.depthFunction',
                   'tests.depthWrite', 'tests.stencilEnable')) == (2, 2, 0, 1, 0, 1, 1) and
            tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) ==
            (0x07800223, 0x06822023, 0x07842223, 0x03800000),
            'wrong dual-stage indexed blend or depth state')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (0, 1, 4, 3),
            'dual-stage scissor must admit only the two middle rows')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (4, 1, 0xff, 0xff, 3, 1, 5), f'wrong dual-stage {face} stencil state')
    require(field(state, sc, 'rasterMask') == (0x1c if samples == 4 else 0) and
            get('FRAME_IMAGE_PIXELS_DEPTH_LOADOP') == 0, 'wrong dual-stage coverage or depth load')
    pitch = 16 * samples
    require(tuple(get('FRAME_IMAGE_VIEWS4_' + name) for name in
                  ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
            (4, 4, pitch, 1, 1, 1), 'wrong dual-stage D24S8 view')
    start, end = public_multisample_writable(space, writable, get('FRAME_IMAGE_VIEWS4_BASE'),
                                             get('FRAME_IMAGE_VIEWS4_LIMIT'))
    clear = dual_stage_sample_row(4, 0, samples)
    require(end - start == 4 * pitch and initial.read(start, 4 * pitch) == clear * 4, 'wrong dual-stage D24S8 clears')
    if returned is not None:
        for row in range(4):
            require(returned.read(start + row * pitch, pitch) == dual_stage_sample_row(4, row, samples),
                    f'wrong dual-stage D24S8 writeback in row {row}')
    return start, end


def combo_uniform_load(words, index):
    # Scalar checked loads take a selector and a byte offset. The emitter
    # materializes each with ADDI, preceded by LUI for the two end offsets.
    require(index >= 2, 'missing operands for a checked uniform load')
    load = words[index]
    selector_reg, offset_reg = load >> 15 & 31, load >> 20 & 31
    add = words[index - 1]
    require(selector_reg and offset_reg and selector_reg != offset_reg and
            add & 0x7fff == (offset_reg << 7 | 0x13), 'missing uniform offset ADDI')
    offset = (add >> 20) - ((add >> 31) << 12)
    if add >> 15 & 31:
        require(index >= 3 and (add >> 15 & 31) == offset_reg and
                words[index - 2] & 0xfff == (offset_reg << 7 | 0x37), 'missing uniform offset LUI')
        offset += words[index - 2] & 0xfffff000
        index -= 1
    selector = words[index - 2]
    require(selector & 0xfffff == (selector_reg << 7 | 0x13), 'missing uniform block selector')
    return selector >> 20, offset


def verify_dual_stage_program(code):
    words = [w for w, in struct.iter_unpack('<I', code)]
    loads = [combo_uniform_load(words, i) for i, word in enumerate(words) if word & 0xfe00707f == 0x0e00000b]
    require(sorted(loads) == [(block, 16380) for block in range(12)] + [(31, 0), (31, 4092)],
            'expected all twelve final block words and the first and last default words')
    units = []
    pairs = []
    for i, word in enumerate(words):
        if word & 0xfe00007f == 0x0e00002b:  # vtex.params
            pairs.append(word >> 12 & 7)
        elif word & 0xfe00007f == 0x1200002b:  # vtex.samplef
            require(pairs == (list(range(8)) if len(units) in (0, 8) else []),
                    'wrong texture parameter sequence for a group of eight samples')
            pairs.clear()
            # The unit comes from vmv.v.i immediately before the red sample.
            unit_reg = word >> 15 & 31
            require(i and not word & 0x7000 and
                    words[i - 1] & 0xfff07fff == (0x5e003057 | unit_reg << 7),
                    'missing direct texture unit or wrong sample component')
            units.append(words[i - 1] >> 15 & 31)
    require(units == list(range(16)) and not pairs, 'expected samples from all sixteen stage-local slots')


def verify_combo_texture_table(initial, space, writable, source_gems, views, stage, root_va, root, dual_stage, *, split=False):
    ident = GALLIUM_SAMPLE_IDENTITY
    width = 2 if dual_stage else 1
    extent = width * 4
    require(len(views) == (32 if split else 16), 'missing original GLES full-resource-combo textures')
    bindings_va = root_va + 128
    images_va = bindings_va + 16 * 64
    samplers_va = images_va + 16 * 128
    require(root[:8] == (0x47585201, 128, 1, *ident, stage, 16) and
            root[8:18] == (bindings_va, images_va, 0, images_va, samplers_va, 0,
                           samplers_va, 0, samplers_va + 16 * 64, 0) and
            not any(root[18:]), 'wrong GLES full-resource-combo texture table')
    texture_sources = set()
    for slot in range(16):
        index = 15 - slot if dual_stage and stage == 1 else slot
        offset = 16 if split and stage == 1 else 0
        view = views[index + offset]
        red = index + 1 + offset // 4
        green = index + 128 + offset
        expected = (bytes((red, green, 224, 255, red + 16, green, 225, 255))
                    if dual_stage else full_combo_texel(index))
        binding = struct.unpack('<16I', space.read(bindings_va + slot * 64, 64))
        sampler = struct.unpack('<16I', space.read(samplers_va + slot * 64, 64))
        image = struct.unpack('<32I', space.read(images_va + slot * 128, 128))
        require(binding[:11] == (0x47584201, 64, 1, *ident, stage, slot, slot, slot, 0) and
                not any(binding[11:]) and
                sampler[:12] == (0x47585301, 64, 1, *ident, slot, 0, 0, 1, 1, 0) and
                sampler[14:16] == (0, 0) and
                image[:15] == (0x47584901, 128, 1, *ident, slot, 0, 3, 0, 0, width, 1, 1, 1),
                'wrong GLES full-resource-combo texture view record')
        base = image[15]
        level = struct.unpack('<32I', space.read(image[19], 128))
        source, size = original_gem(initial, view['allocation'])
        require(image[16:18] == (base + extent, 0) and
                level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + extent, 0,
                               base, width, 1, 1, 1, extent, 0) and
                level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
                view['bytes'] == extent and uint(view['offset']) + extent <= size and
                space.physical(base, extent) == source + view['offset'] and
                source not in texture_sources and source not in source_gems and
                all(end <= source or start >= source + size for start, end in writable) and
                space.read(base, extent) == expected,
                'GLES full-resource-combo lost an original texture allocation or texel')
        texture_sources.add(source)
    return texture_sources


def verify_fragment_combo_uniforms(initial, space, writable, description, vertex, state, sc,
                                    source_gems, texture_sources, programs):
    ident = GALLIUM_SAMPLE_IDENTITY
    require(any(word >> 26 == 62 for word, in struct.iter_unpack('<I', programs[1])) and
            any(word & 0xfe00007f in ((4 << 26) | (1 << 25) | 0x2b, (4 << 26) | 0x2b)
                for word, in struct.iter_unpack('<I', programs[1])),
            'GLES full-resource-combo fragment program lost its sampler array selector or sample')

    require(vertex('UNIFORMS_VERSION') == 0 and vertex('UNIFORMS_ADDRESS') == 0 and
            field(state, sc, 'fragment.uniforms.version') == 1,
            'GLES full-resource-combo bound unexpected stage-uniform roots')
    fragment_uniform_va = field(state, sc, 'fragment.uniforms.address')
    require(fragment_uniform_va >= 64, 'missing fragment uniform root')
    segment_base = fragment_uniform_va - 64
    require(struct.unpack('<16I', space.read(segment_base, 64)) ==
            (0x47555201, 64, 1, *ident, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
            'inactive vertex uniform root was modified')
    blocks_views = description['uniformBlocks']
    defaults = description['defaults']
    require(len(blocks_views) == 2 and all(len(stage) == 12 for stage in blocks_views) and
            all(view is None for view in blocks_views[0]) and
            len(defaults) == 2 and defaults[0] is None and defaults[1] is not None,
            'GLES full-resource-combo did not bind twelve fragment blocks and fragment defaults')
    table_va = segment_base + 128
    table_end = table_va + 24 * 64
    default_va = table_end + 64
    low = sum(block << (5 * block) for block in range(6))
    high = sum(block << (5 * (block - 6)) for block in range(6, 12))
    require(struct.unpack('<16I', space.read(fragment_uniform_va, 64)) ==
            (0x47555201, 64, 1, *ident, 1, 0xfff, low, high, table_va,
             table_end & 0xffffffff, table_end >> 32, default_va, 1, 0),
            'GLES full-resource-combo fragment GUR1 root differs')
    require(space.read(table_va + 12 * 64, 12 * 64) == bytes(12 * 64),
            'GLES full-resource-combo unused block table entries are nonzero')
    expected_blocks = full_combo_ubo_blocks()
    ubo_allocation = None
    ubo_source = None
    seen_offsets = set()
    private_bases = set()
    for slot in range(12):
        view = blocks_views[1][slot]
        require(view is not None, f'missing GLES full-resource-combo fragment block {slot}')
        source, allocation = original_gem(initial, view['allocation'])
        if ubo_allocation is None:
            ubo_allocation, ubo_source = (source, allocation), source
        require((source, allocation) == ubo_allocation,
                'GLES full-resource-combo block descriptors alias different GEMs')
        offset, size = uint(view['offset']), uint(view['bytes'])
        require(size == 16 and offset % 64 == 0 and offset // 64 < 12 and
                offset not in seen_offsets and offset + size <= allocation and
                source not in texture_sources and source not in source_gems and
                all(end <= source or start >= source + allocation for start, end in writable),
                f'wrong GLES full-resource-combo block descriptor {slot}')
        block = offset // 64
        expected = expected_blocks[block]
        require(initial.read(source + offset, size) == expected,
                f'wrong original GLES full-resource-combo block bytes at offset {offset}')
        seen_offsets.add(offset)
        private = gl_uniform_snapshot(space, table_va + slot * 64, slot, 1, size)
        require(initial.read(private, size) == expected and private not in private_bases and
                all(end <= private or start >= private + size for start, end in writable),
                f'wrong private GLES full-resource-combo block snapshot {slot}')
        private_bases.add(private)
    require(seen_offsets == {64 * block for block in range(12)} and len(private_bases) == 12,
            'GLES full-resource-combo fragment blocks lost their distinct ranges')

    default_view = defaults[1]
    source, allocation = original_gem(initial, default_view['allocation'])
    expected_defaults = full_combo_default_bytes()
    require(uint(default_view['offset']) == 0 and uint(default_view['bytes']) == 4096 and
            allocation >= 4096 and (source, allocation) != ubo_allocation and
            source not in texture_sources and source not in source_gems and
            all(end <= source or start >= source + allocation for start, end in writable) and
            initial.read(source, 4096) == expected_defaults,
            'GLES full-resource-combo fragment default upload differs')
    private = gl_uniform_snapshot(space, default_va, 31, 1, 4096)
    require(initial.read(private, 4096) == expected_defaults and private not in private_bases and
            all(end <= private or start >= private + 4096 for start, end in writable),
            'GLES full-resource-combo private default snapshot differs')
    return {ubo_source, source}


def verify_public_gles31_full_resource_combo_draw(initial, returned, description, programs, capture_data,
                                                   observed_profile, *, owner_profile, dual_stage=False, indexed=False,
                                                   split=False, samples=1):
    require(samples == 1 or (samples == 4 and dual_stage and indexed and split),
            'unexpected multisample resource combination')
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        color_mask=15,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
        full_attributes=True, samples=samples)
    state = space.read(get('FRAME_STATES_BASE'), 512)
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    require(vertex('ATTRIBUTESLOTS') == 16 and vertex('INPUT_COUNT') == 3 and
            vertex('INPUT_FIRSTVERTEX') == vertex('INPUT_INDEXFORMAT') == 0 and
            vertex('INPUT_BASEVERTEX') == vertex('INPUT_FIRSTINDEX') == 0 and
            vertex('INPUT_INSTANCES') == 1 and vertex('INPUT_RESTART') == 0 and
            'indexView' not in description,
            'GLES full-resource-combo changed its direct triangle input range')
    require(vertex('VARYINGSLOTS') == field(state, sc, 'fragment.varyingSlots') == 16 and
            vertex('VARYINGMASK') == (1 << 64) - 1 and
            field(draw, dc, 'DRAW_VERTEX_GEOMETRY_FLATMASK') == 0 and
            field(state, sc, 'fragment.centroidMask') == 0 and
            field(state, sc, 'fragment.colorSlots') == 4 and
            field(state, sc, 'fragment.colorMask') == 15,
            'GLES full-resource-combo varyings or color outputs changed')
    bindings = description['bindings']
    require(len(bindings) == 16, 'missing original GLES full-resource-combo vertex bindings')
    source_gems = set()
    for index in range(16):
        attr = f'INPUT_ATTRIBUTES{index}_'
        buf = f'INPUT_BINDINGS{index}_'
        require(vertex(attr + 'ENABLED') == 1 and vertex(attr + 'BINDINGINDEX') == index and
                vertex(attr + 'COMPONENTS') == 4 and vertex(attr + 'FORMAT') == 0 and
                vertex(attr + 'OFFSET') == 0 and vertex(buf + 'STRIDE') == 16 and
                vertex(buf + 'DIVISOR') == 0,
                f'GLES full-resource-combo attribute {index} changed its descriptor')
        physical, size = original_gem(initial, bindings[index])
        expected = full_combo_attribute_bytes(index)
        base = vertex(buf + 'BASE')
        require(physical not in source_gems and size >= len(expected) and
                initial.read(physical, len(expected)) == expected and
                vertex(buf + 'LIMIT') == base + len(expected) and
                space.physical(base, len(expected)) == physical and
                all(end <= physical or start >= physical + size for start, end in writable),
                f'GLES full-resource-combo attribute {index} changed its source bytes, range, or permission')
        source_gems.add(physical)
    verify_gl_program_sources(initial, space, writable, description, programs,
                              vertex('SHADERPC'), field(state, sc, 'fragment.shaderPc'))

    views = description['textures']
    texture_sources = verify_combo_texture_table(initial, space, writable, source_gems, views, 1,
                                                 root_va, root, dual_stage, split=split)
    if dual_stage:
        vertex_va = vertex('RESOURCES_ADDRESS')
        require(vertex('RESOURCES_VERSION') == 1 and vertex_va != root_va and
                vertex('UNIFORMS_VERSION') == field(state, sc, 'fragment.uniforms.version') == 1,
                'missing separate vertex and fragment texture or uniform tables')
        vertex_root = struct.unpack('<32I', space.read(vertex_va, 128))
        vertex_sources = verify_combo_texture_table(initial, space, writable, source_gems, views, 0,
                                                    vertex_va, vertex_root, True, split=split)
        if split:
            require(vertex_sources.isdisjoint(texture_sources), 'vertex and fragment textures alias')
            texture_sources.update(vertex_sources)
        else:
            require(vertex_sources == texture_sources,
                    'vertex and fragment did not share the same sixteen original texture allocations')
        for code in programs:
            verify_dual_stage_program(code)
        roots = (vertex('UNIFORMS_ADDRESS'), field(state, sc, 'fragment.uniforms.address'))
        uniform_sources = verify_gl_uniform_blocks(initial, space, description, programs, roots, writable,
                                                   full_defaults=True, other_sources=source_gems | texture_sources)
    else:
        uniform_sources = verify_fragment_combo_uniforms(initial, space, writable, description, vertex,
                                                         state, sc, source_gems, texture_sources, programs)

    colors = description['colors']
    require(len(colors) == (5 if samples == 4 else 4), 'missing original GLES full-resource-combo attachments')
    clear = DUAL_STAGE_CLEAR if indexed else bytes(4)
    masks = (15, 13, 15, 7) if indexed else (15,) * 4
    row_bytes = 16 * samples
    extent = 3 * 64 + row_bytes
    allowed = []
    color_sources = set()
    if indexed:
        depth = verify_dual_stage_tests(initial, returned, space, writable, get, state, sc, draw, dc, samples)
        if samples == 4:
            start, size = original_gem(initial, colors[4])
            require(depth[0] == start and depth[1] <= start + size, 'wrong original multisample D24S8 GEM')
        allowed.append(depth)
        color_sources.add(depth[0])
    for slot in range(4):
        color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        target = f'FRAME_IMAGE_VIEWS{slot}_'
        physical, allocation = original_gem(initial, colors[slot])
        require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
                (1, 3, masks[slot], 0) and get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == (4 if indexed else 0) and
                tuple(get(target + name) for name in
                      ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 4, 64, 1, 1, 1) and allocation >= extent and physical not in color_sources and
                physical not in source_gems and physical not in texture_sources and
                physical not in uniform_sources and
                public_multisample_writable(space, writable, get(target + 'BASE'), get(target + 'LIMIT')) ==
                (physical, physical + extent), f'wrong original GLES full-resource-combo slot {slot}')
        color_sources.add(physical)
        for row in range(4):
            start = physical + row * 64
            allowed.append((start, start + row_bytes))
            require(initial.read(start, row_bytes) == clear * (4 * samples),
                    f'wrong initial GLES full-resource-combo slot {slot} row {row}')
            if returned is not None:
                if indexed:
                    pixels = dual_stage_sample_row(slot, row, samples)
                else:
                    pixels = (dual_stage_pixel(slot, split=split) if dual_stage else full_combo_expected_pixel(slot)) * 4
                require(returned.read(start, row_bytes) == pixels,
                        f'wrong GLES full-resource-combo slot {slot} row {row}: '
                        f'{returned.read(start, row_bytes).hex()} expected {pixels.hex()}')
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command


def verify_public_gles31_viewport_scissor_clip_draw(initial, returned, description, programs, capture_data,
                                                    observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-3, -3, 0, 1), (3, -3, 0, 1), (-3, 3, 0, 1),
                   (3, -3, 0, 1), (3, 3, 0, 1), (-3, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES viewport-scissor-clip resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES viewport-scissor-clip selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES viewport-scissor-clip upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES viewport-scissor-clip lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (0, 0, 3, 3) and
            tuple(field(draw, dc, 'DRAW_VERTEX_VIEWPORT_' + name) for name in
                  ('X', 'Y', 'EXTENTX', 'EXTENTY')) == (1, 1, 2, 2),
            'GLES viewport-scissor-clip did not program the expected viewport or scissor')
    black = bytes(4)
    green = bytes((0, 255, 0, 255))
    rows = tuple(b''.join((green if (1 <= x <= 2 and 1 <= y <= 2) else black) for x in range(4))
                 for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_invalid_viewport_scissor_draw(initial, returned, description, programs, capture_data,
                                                    observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-viewport-scissor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-viewport-scissor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-viewport-scissor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-viewport-scissor lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (1, 1, 3, 3) and
            tuple(field(draw, dc, 'DRAW_VERTEX_VIEWPORT_' + name) for name in
                  ('X', 'Y', 'EXTENTX', 'EXTENTY')) == (0, 0, 4, 4),
            'GLES invalid-viewport-scissor did not preserve the expected viewport or scissor')
    black = bytes(4)
    red = bytes((255, 0, 0, 255))
    rows = tuple(b''.join((red if (1 <= x <= 2 and 1 <= y <= 2) else black) for x in range(4))
                 for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_clip_state_combo_draw(initial, returned, description, programs, capture_data,
                                                    observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-3, -3, 0, 1), (3, -3, 0, 1), (-3, 3, 0, 1),
                   (3, -3, 0, 1), (3, 3, 0, 1), (-3, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES clip-state-combo resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES clip-state-combo selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES clip-state-combo upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES clip-state-combo lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (0, 0, 3, 3) and
            tuple(field(draw, dc, 'DRAW_VERTEX_VIEWPORT_' + name) for name in
                  ('X', 'Y', 'EXTENTX', 'EXTENTY')) == (1, 1, 2, 2) and
            field(draw, dc, 'DRAW_RASTER_CULLMODE') == 1 and
            field(draw, dc, 'DRAW_RASTER_FRONTFACECCW') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                  ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
            (2, 1, 0x00000000, 0xbf800000),
            'GLES clip-state-combo did not program viewport, scissor, cull or polygon-offset state')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite')) == (1, 0, 1),
            'GLES clip-state-combo did not program LESS depth testing')
    black = bytes(4)
    green = bytes((0, 255, 0, 255))
    rows = tuple(b''.join((green if (1 <= x <= 2 and 1 <= y <= 2) else black) for x in range(4))
                 for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command


def verify_public_gles31_four_attachments_scissor_draw(initial, returned, description, programs, capture_data,
                                                        observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        color_mask=15,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    colors = description['colors']
    require(len(views) == 1 and len(colors) == 4,
            'wrong GLES four-attachment-scissor resource count')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES four-attachment-scissor resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES four-attachment-scissor selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES four-attachment-scissor upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES four-attachment-scissor lost its original allocation or texel')
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == 1 and
            tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in
                  ('MINX', 'MINY', 'MAXX', 'MAXY')) == (1, 1, 3, 3),
            'GLES four-attachment-scissor did not program the expected scissor')
    expected = (bytes((255, 0, 0, 255)), bytes((0, 255, 0, 255)),
                bytes((0, 0, 255, 255)), bytes((64, 128, 192, 255)))
    black = bytes(4)
    extent = 3 * 64 + 4 * 4
    allowed = []
    for slot in range(4):
        color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        target = f'FRAME_IMAGE_VIEWS{slot}_'
        physical, allocation = original_gem(initial, colors[slot])
        require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
                (1, 3, 15, 0) and get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 0 and
                tuple(get(target + name) for name in
                      ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 4, 64, 1, 1, 1) and allocation >= extent and
                public_multisample_writable(space, writable, get(target + 'BASE'), get(target + 'LIMIT')) ==
                (physical, physical + extent), f'wrong original GLES four-attachment-scissor slot {slot}')
        for row in range(4):
            start = physical + row * 64
            allowed.append((start, start + 16))
            require(initial.read(start, 16) == bytes(16),
                    f'wrong initial GLES four-attachment-scissor slot {slot} row {row}')
            if returned is not None:
                expected_row = (black + expected[slot] * 2 + black
                                if row in (1, 2) else black * 4)
                require(returned.read(start, 16) == expected_row,
                        f'wrong GLES four-attachment-scissor slot {slot} row {row}')
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command




def verify_public_gles31_clip_draw(initial, returned, description, programs, capture_data, observed_profile,
                                   *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, -2, 1), (1, -1, -2, 1), (-1, 1, 2, 1),
                   (1, -1, -2, 1), (1, 1, 2, 1), (-1, 1, 2, 1),
                   (-1, -1, -2, 1), (3, -1, -2, 1), (-1, 3, -2, 1),
                   (-1, -1, 2, 1), (3, -1, 2, 1), (-1, 3, 2, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES clip resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES clip selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES clip upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES clip lost its original allocation or texel')
    black = bytes(4)
    green = bytes((0, 255, 0, 255))
    rows = (black * 4, green * 4, green * 4, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_clip_boundary_draw(initial, returned, description, programs, capture_data, observed_profile,
                                        *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=(
            (-1, -1, -1, 1),
            (0, -1, -1, 1),
            (-1, 3, -1, 1),
            (0, -1, -1, 1),
            (0, 3, -1, 1),
            (-1, 3, -1, 1),
            (0, -1, 1, 1),
            (1, -1, 1, 1),
            (0, 3, 1, 1),
            (1, -1, 1, 1),
            (1, 3, 1, 1),
            (0, 3, 1, 1),
            (-1, -1, -1.0009765625, 1),
            (3, -1, -1.0009765625, 1),
            (-1, 3, -1.0009765625, 1),
            (-1, -1, 1.0009765625, 1),
            (3, -1, 1.0009765625, 1),
            (-1, 3, 1.0009765625, 1),
        ),
        instance_data=struct.pack('<72f', *([0, 1, 0, 1] * 12 + [1, 0, 0, 1] * 6)),
        instance_divisor=0, instance_stride=16, instance_format=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES clip-boundary resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES clip-boundary selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES clip-boundary upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES clip-boundary lost its original allocation or texel')
    green = bytes((0, 255, 0, 255))
    rows = tuple(green * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_line_clip_draw(initial, returned, description, programs, capture_data, observed_profile,
                                        *, owner_profile, guard=False):
    far = 2.0**100
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-far, 0.75, -2, 1), (far, 0.75, 4/far, 1),
                   (-far, -0.75, -4/far, 1), (far, -0.75, 2, 1),
                   (-far, -far, 0, 1), (far, far, 0, 1),
                   (far, -0.25, 0, 1), (-far, -0.25, 0, 1),
                   (0.5, far*2, 0, 2), (0.125, -far/2, 0, 0.5),
                   (far, -far, 0, 1), (far, far, 0, 1)) if guard else ((-1, -0.25, -2, 1), (1, -0.25, 0, 1),
                   (-1, 0.75, 0, 1), (1, 0.75, 2, 1),
                   (-1, -0.25, -2, 1), (1, -0.25, -2, 1),
                   (-1, 0.25, 2, 1), (1, 0.25, 2, 1)), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES line-clip resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES line-clip selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES line-clip upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES line-clip lost its original allocation or texel')
    black = bytes(4)
    green = bytes((0, 255, 0, 255))
    if guard:
        draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
        dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
        require(field(draw, dc, 'DRAW_VERTEX_GEOMETRY_TOPOLOGY') == 1 and vertex('INPUT_COUNT') == 12 and
                field(draw, dc, 'DRAW_RASTER_LINEWIDTH') == 0x3f800000 and vertex('VARYINGMASK') == 1 and
                field(draw, dc, 'DRAW_VERTEX_GEOMETRY_FLATMASK') == 0, 'wrong guard line or interpolation state')
        # X/W is linear in screen space. The shader recovers it from smooth
        # clip X and reciprocal W, even where the lines meet.
        ramp = [round(Fraction((2*x + 1) * 255, 8)) for x in range(4)]
        # With X endpoints ±F, the near-plane intercept is -2F/(F+2).
        # Its mirror reaches the far plane past the rightmost sample.
        require(2 * Fraction(int(far), int(far) + 2) > 1, 'guard intersections moved into the viewport')
        depths = ((64, 128, 64, 128), (64, 64, 64, 64), (None, None, 64, None), (0, 0, 64, 64))
        rows = tuple(b''.join(bytes((ramp[x], 255, value, 255)) if value is not None else black
                              for x, value in enumerate(row)) for row in depths)
    else:
        rows = (black * 4, black + green * 2 + black, black * 4, green + black * 3)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_line_clip_varying_draw(initial, returned, description, programs, capture_data, observed_profile,
                                        *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -0.25, -2, 1), (1, -0.25, 0, 1),
                   (-1, 0.75, 0, 1), (1, 0.75, 2, 1),
                   (-1, -0.25, -2, 1), (1, -0.25, -2, 1),
                   (-1, 0.25, 2, 1), (1, 0.25, 2, 1)), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES line-clip-varying resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES line-clip-varying selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES line-clip-varying upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES line-clip-varying lost its original allocation or texel')
    black = bytes(4)
    rows = (black * 4,
            black + bytes((102, 102, 0, 255, 153, 102, 0, 255)) + black,
            black * 4,
            bytes((51, 204, 0, 255)) + black * 3)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_invalid_clip_state_draw(initial, returned, description, programs, capture_data, observed_profile,
                                        *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -0.25, -2, 1), (1, -0.25, 0, 1),
                   (-1, 0.75, 0, 1), (1, 0.75, 2, 1),
                   (-1, -0.25, -2, 1), (1, -0.25, -2, 1),
                   (-1, 0.25, 2, 1), (1, 0.25, 2, 1)), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-clip-state resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-clip-state selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-clip-state upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-clip-state lost its original allocation or texel')
    black = bytes(4)
    rows = (black * 4,
            black + bytes((102, 102, 0, 255, 153, 102, 0, 255)) + black,
            black * 4,
            bytes((51, 204, 0, 255)) + black * 3)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_side_clip_draw(initial, returned, description, programs, capture_data, observed_profile,
                                        *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-3, -3, 0, 1), (3, -3, 0, 1), (-3, 3, 0, 1),
                   (3, -3, 0, 1), (3, 3, 0, 1), (-3, 3, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES side-clip resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES side-clip selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES side-clip upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES side-clip lost its original allocation or texel')
    rows = tuple(b''.join(bytes((51 + 51 * x, 51 + 51 * y, 0, 255)) for x in range(4))
                 for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_point_clip_draw(initial, returned, description, programs, capture_data, observed_profile,
                                         *, owner_profile, guard=False):
    far = 2.0**100
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((0.25, -0.25, 0, 1), (-1.25, 0.75, 0, 1), (far, -far, 0, 1)) if guard else
                  ((0.25, -0.25, 0, 1), (-0.75, 0.75, -2, 1), (0.75, 0.75, 2, 1)), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES point-clip resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES point-clip selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES point-clip upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES point-clip lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    if guard:
        draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
        dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
        require(field(draw, dc, 'DRAW_VERTEX_GEOMETRY_TOPOLOGY') == 0 and vertex('INPUT_COUNT') == 3,
                'wrong guard point count or topology')
    centers = ((2.5, 1.5), (-0.5, 3.5)) if guard else ((2.5, 1.5),)

    def pixel(x, y):
        return red if any(abs(x + 0.5 - cx) < 1.5 and abs(y + 0.5 - cy) < 1.5 for cx, cy in centers) else black

    rows = tuple(b''.join(pixel(x, y) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_perspective_clip_draw(initial, returned, description, programs, capture_data,
                                               observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-2, -2, 0, 1), (6, -6, 0, 3), (-2, 2, 0, 1),
                   (6, -6, 0, 3), (6, 6, 0, 3), (-2, 2, 0, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES perspective-clip resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES perspective-clip selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES perspective-clip upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES perspective-clip lost its original allocation or texel')
    gradient = b''.join(bytes((v, 0, 0, 255)) for v in (32, 96, 159, 223))
    rows = tuple(gradient for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_perspective_extreme_clip_draw(initial, returned, description, programs, capture_data,
                                               observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-131072, -131072, 0, 65536), (393216, -393216, 0, 196608),
                   (-131072, 131072, 0, 65536), (393216, -393216, 0, 196608),
                   (393216, 393216, 0, 196608), (-131072, 131072, 0, 65536)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES perspective-extreme-clip resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES perspective-extreme-clip selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES perspective-extreme-clip upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES perspective-extreme-clip lost its original allocation or texel')
    gradient = b''.join(bytes((v, 0, 0, 255)) for v in (32, 96, 159, 223))
    rows = tuple(gradient for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_flat_varying_draw(initial, returned, description, programs, capture_data,
                                           observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1)),
        instance_data=b''.join(struct.pack('<4f', *value)
                               for value in ((0, 0, 0, 0), (0.5, 0, 0, 0), (1, 0, 0, 0))),
        instance_divisor=0, instance_stride=16, instance_format=0)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_VERTEX_GEOMETRY_FLATMASK') == 1,
            'GLES flat-varying draw did not mark the varying flat')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES flat-varying resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES flat-varying selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES flat-varying upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES flat-varying lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_flat_multi_draw(initial, returned, description, programs, capture_data,
                                           observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (-1, -1, 0, 1),
                   (0, 3, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1), (1, 3, 0, 1),
                   (1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (1, 3, 0, 1)),
        instance_data=b''.join(struct.pack('<4f', *value) for value in (
            (0, 0, 0, 0), (0.5, 0, 0, 0), (0.25, 0, 0, 0),
            (0.75, 0, 0, 0), (1, 0, 0, 0), (0.25, 0, 0, 0),
            (0, 0, 0, 0), (0.25, 0, 0, 0), (1, 0, 0, 0),
            (0.5, 0, 0, 0), (0.75, 0, 0, 0), (1, 0, 0, 0))),
        instance_divisor=0, instance_stride=16, instance_format=0)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_VERTEX_GEOMETRY_FLATMASK') == 1,
            'GLES flat-multi draw did not mark the varying flat')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES flat-multi resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES flat-multi selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES flat-multi upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES flat-multi lost its original allocation or texel')
    left = bytes((64, 0, 0, 255))
    right = bytes((255, 0, 0, 255))
    rows = tuple(left * 2 + right * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_flat_clip_draw(initial, returned, description, programs, capture_data,
                                           observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, -2, 1), (1, -1, -2, 1), (-1, 1, 2, 1),
                   (1, -1, -2, 1), (1, 1, 2, 1), (-1, 1, 2, 1)),
        instance_data=b''.join(struct.pack('<4f', *value) for value in (
            (0, 0, 0, 0), (0.25, 0, 0, 0), (1, 0, 0, 0),
            (0.25, 0, 0, 0), (0.5, 0, 0, 0), (1, 0, 0, 0))),
        instance_divisor=0, instance_stride=16, instance_format=0)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_VERTEX_GEOMETRY_FLATMASK') == 1,
            'GLES flat-clip draw did not mark the varying flat')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES flat-clip resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES flat-clip selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES flat-clip upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES flat-clip lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = (black * 4, red * 4, red * 4, black * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_cull_back_draw(initial, returned, description, programs, capture_data, observed_profile,
                                         *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (-1, -1, 0, 1),
                   (0, 3, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1), (1, 3, 0, 1),
                   (1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_CULLMODE') == 1 and
            field(draw, dc, 'DRAW_RASTER_FRONTFACECCW') == 1,
            'GLES cull-back did not program the BACK cull mode with CCW front faces')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES cull-back resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES cull-back selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES cull-back upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES cull-back lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x < 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command


def verify_public_gles31_cull_front_back_draw(initial, returned, description, programs, capture_data,
                                              observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (-1, -1, 0, 1),
                   (0, 3, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1), (1, 3, 0, 1),
                   (1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_CULLMODE') == 3 and
            field(draw, dc, 'DRAW_RASTER_FRONTFACECCW') == 1,
            'GLES cull-front-back did not program the FRONT_AND_BACK cull mode with CCW front faces')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES cull-front-back resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES cull-front-back selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES cull-front-back upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES cull-front-back lost its original allocation or texel')
    black = bytes(4)
    rows = tuple(black * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4,
                                       initial_rows=tuple(black * 4 for _ in range(4)))
    return command


def verify_public_gles31_invalid_cull_state_draw(initial, returned, description, programs, capture_data, observed_profile,
                                         *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (-1, -1, 0, 1),
                   (0, 3, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1), (1, 3, 0, 1),
                   (1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_CULLMODE') == 2 and
            field(draw, dc, 'DRAW_RASTER_FRONTFACECCW') == 0,
            'GLES invalid-cull-state did not preserve the FRONT cull mode with CW front faces')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-cull-state resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-cull-state selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-cull-state upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-cull-state lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x < 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_cull_front_cw_draw(initial, returned, description, programs, capture_data, observed_profile,
                                         *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (-1, -1, 0, 1),
                   (0, 3, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1), (1, 3, 0, 1),
                   (1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_CULLMODE') == 2 and
            field(draw, dc, 'DRAW_RASTER_FRONTFACECCW') == 0,
            'GLES cull-front-cw did not program the FRONT cull mode with CW front faces')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES cull-front-cw resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES cull-front-cw selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES cull-front-cw upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES cull-front-cw lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x < 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_perspective_extreme_varying_draw(initial, returned, description, programs, capture_data,
                                               observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-131072, -131072, 0, 65536), (393216, -393216, 0, 196608),
                   (-131072, 131072, 0, 65536), (393216, -393216, 0, 196608),
                   (393216, 393216, 0, 196608), (-131072, 131072, 0, 65536)),
        instance_data=b''.join(struct.pack('<4f', *value)
                               for value in ((0.0, 0.0, 0.0, 1.0),
                                             (184.0 / 255.0, 0.0, 0.0, 1.0),
                                             (0.0, 108.0 / 255.0, 0.0, 1.0),
                                             (184.0 / 255.0, 0.0, 0.0, 1.0),
                                             (184.0 / 255.0, 108.0 / 255.0, 0.0, 1.0),
                                             (0.0, 108.0 / 255.0, 0.0, 1.0))),
        instance_divisor=0, instance_stride=16, instance_format=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES perspective-extreme-varying resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES perspective-extreme-varying selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES perspective-extreme-varying upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES perspective-extreme-varying lost its original allocation or texel')
    green = ((43, 48, 54, 62), (60, 67, 76, 71), (77, 86, 83, 79), (94, 92, 90, 87))
    rows = tuple(b''.join(bytes(((24, 38, 55, 78)[x], green[y][x], 0, 255))
                          for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_clip_varying_draw(initial, returned, description, programs, capture_data, observed_profile,
                                           *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, -2, 1), (1, -1, -2, 1), (-1, 1, 2, 1),
                   (1, -1, -2, 1), (1, 1, 2, 1), (-1, 1, 2, 1),
                   (-1, -1, -2, 1), (3, -1, -2, 1), (-1, 3, -2, 1),
                   (-1, -1, 2, 1), (3, -1, 2, 1), (-1, 3, 2, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES clip-varying resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES clip-varying selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES clip-varying upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES clip-varying lost its original allocation or texel')
    black = bytes(4)
    rows = tuple(b''.join(bytes((51 + 51 * x, 51 + 51 * y, 0, 255))
                          for x in range(4)) if y in (1, 2) else black * 4
                 for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_scissor_clear_empty_draw(initial, returned, description, programs, capture_data,
                                            observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 2, 1), (3, -1, 2, 1), (-1, 3, 2, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES scissor-clear-empty resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES scissor-clear-empty selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES scissor-clear-empty upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES scissor-clear-empty lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if 1 <= x <= 2 and 1 <= y <= 2 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, initial_rows=rows)
    return command






def verify_public_gles31_scissor_outside_clear_draw(initial, returned, description, programs, capture_data,
                                              observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 2, 1), (3, -1, 2, 1), (-1, 3, 2, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES scissor-outside-clear resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES scissor-outside-clear selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES scissor-outside-clear upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES scissor-outside-clear lost its original allocation or texel')
    black = bytes(4)
    rows = tuple(black * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, initial_rows=rows)
    return command




def verify_public_gles31_scissor_clear_draw(initial, returned, description, programs, capture_data,
                                            observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 2, 1), (3, -1, 2, 1), (-1, 3, 2, 1)))
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES scissor-clear resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES scissor-clear selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES scissor-clear upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES scissor-clear lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if 1 <= x <= 2 and 1 <= y <= 2 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, initial_rows=rows)
    return command




def verify_public_gles31_cull_front_draw(initial, returned, description, programs, capture_data, observed_profile,
                                         *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (-1, -1, 0, 1),
                   (0, 3, 0, 1), (-1, 3, 0, 1), (0, -1, 0, 1), (1, 3, 0, 1),
                   (1, -1, 0, 1), (0, -1, 0, 1), (0, 3, 0, 1), (1, 3, 0, 1)))
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_CULLMODE') == 2,
            'GLES cull-front did not program the FRONT cull mode')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES cull-front resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES cull-front selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES cull-front upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES cull-front lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x >= 2 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_depth_gequal_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0.75, 1), (3, -1, 0.75, 1), (-1, 3, 0.75, 1),
                                 (-1, -1, 0.25, 1), (0, -1, 0.25, 1), (-1, 1, 0.25, 1),
                                 (0, -1, 0.25, 1), (0, 1, 0.25, 1), (-1, 1, 0.25, 1),
                                 (0, -1, 0.9, 1), (1, -1, 0.9, 1), (0, 1, 0.9, 1),
                                 (1, -1, 0.9, 1), (1, 1, 0.9, 1), (0, 1, 0.9, 1)),
                                 instance_data=b''.join(struct.pack('<4f', *v) for v in (
                                     (0, 0, 0, 0), (0, 0, 0, 0), (0, 0, 0, 0),
                                     (1, 0, 0, 0), (1, 0, 0, 0), (1, 0, 0, 0),
                                     (1, 0, 0, 0), (1, 0, 0, 0), (1, 0, 0, 0),
                                     (2, 0, 0, 0), (2, 0, 0, 0), (2, 0, 0, 0),
                                     (2, 0, 0, 0), (2, 0, 0, 0), (2, 0, 0, 0))),
                                 instance_divisor=0, instance_stride=16, instance_format=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-gequal resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-gequal selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-gequal upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-gequal lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    blue = bytes((0, 0, 255, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite')) == (1, 3, 1),
            'GLES depth-gequal did not program the GEQUAL depth function')
    rows = tuple(red * 2 + blue * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command






def verify_public_gles31_depth_lequal_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-1, -1, 0, 1), (3, -1, 0, 1), (-1, 3, 0, 1),
                                 (-1, -1, 0, 1), (0, -1, 0, 1), (-1, 1, 0, 1),
                                 (0, -1, 0, 1), (0, 1, 0, 1), (-1, 1, 0, 1),
                                 (0, -1, 0.25, 1), (1, -1, 0.25, 1), (0, 1, 0.25, 1),
                                 (1, -1, 0.25, 1), (1, 1, 0.25, 1), (0, 1, 0.25, 1)),
                                 instance_data=b''.join(struct.pack('<4f', *v) for v in (
                                     (0, 0, 0, 0), (0, 0, 0, 0), (0, 0, 0, 0),
                                     (1, 0, 0, 0), (1, 0, 0, 0), (1, 0, 0, 0),
                                     (1, 0, 0, 0), (1, 0, 0, 0), (1, 0, 0, 0),
                                     (2, 0, 0, 0), (2, 0, 0, 0), (2, 0, 0, 0),
                                     (2, 0, 0, 0), (2, 0, 0, 0), (2, 0, 0, 0))),
                                 instance_divisor=0, instance_stride=16, instance_format=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-lequal resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-lequal selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-lequal upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-lequal lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    blue = bytes((0, 0, 255, 255))
    green = bytes((0, 255, 0, 255))
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite')) == (1, 1, 1),
            'GLES depth-lequal did not program the LEQUAL depth function')
    rows = tuple(green * 2 + red * 2 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4, depth_format=2)
    return command






def d24_notequal_columns():
    # Work in window depth. The two inner columns share a D24 code
    # despite having different binary32 values.
    half = Fraction(1, 2)
    clear = round(half * 0xffffff)
    positions, pixels, words = [], bytearray(), []
    for x, delta in enumerate((4, 2, 0, -1)):
        z = half + Fraction(delta, 1 << 25)
        left, right = x / 2 - 1, (x + 1) / 2 - 1
        positions.extend((u, v, 2 * z - 1, 1) for u, v in (
            (left, -1), (right, -1), (left, 1), (right, -1), (right, 1), (left, 1)))
        code = round(z * 0xffffff)
        pixels.extend((255, 0, 0, 255) if code != clear else bytes(4))
        words.append(code)
    return positions, bytes(pixels), struct.pack('<4I', *words)


def verify_public_gles31_depth_notequal_draw(initial, returned, description, programs, capture_data, observed_profile,
                                             *, owner_profile):
    positions, colors, codes = d24_notequal_columns()
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, positions=positions)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES depth-notequal resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES depth-notequal selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES depth-notequal upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES depth-notequal lost its original allocation or texel')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(tuple(field(state, sc, name) for name in
                  ('tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite')) == (1, 5, 1),
            'GLES depth-notequal did not program the NOTEQUAL depth function')
    require(tuple(get('FRAME_IMAGE_VIEWS4_' + key) for key in
                  ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
            (4, 4, 16, 1, 1, 1), 'wrong NOTEQUAL depth view')
    first, end = public_multisample_writable(space, writable, get('FRAME_IMAGE_VIEWS4_BASE'),
                                             get('FRAME_IMAGE_VIEWS4_LIMIT'))
    require(end - first == 64 and initial.read(first, 64) == struct.pack('<I', 0x800000) * 16,
            'wrong NOTEQUAL clear depth')
    if returned is not None:
        require(returned.read(first, 64) == codes * 4, 'wrong NOTEQUAL D24 writeback')
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       colors * 4, depth_format=2)
    return command


def verify_public_gles31_wide_line_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.25, 0, 1), (0.75, -0.25, 0, 1)), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES wide-line resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES wide-line selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES wide-line upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES wide-line lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if y <= 2 and x < 3 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_invalid_line_width_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.25, 0, 1), (0.75, -0.25, 0, 1)), index_format=2)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    require(field(draw, dc, 'DRAW_RASTER_LINEWIDTH') == 0x40400000,
            'GLES invalid-line-width did not retain line width 3.0 after rejected values')
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES invalid-line-width resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES invalid-line-width selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES invalid-line-width upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES invalid-line-width lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if y <= 2 and x < 3 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_wide_line_max_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.25, 0, 1), (0.75, -0.25, 0, 1)), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES wide-line-max resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES wide-line-max selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES wide-line-max upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES wide-line-max lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x < 3 else black) for x in range(4)) for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_point_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((0.25, -0.25, 0, 1),), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES point resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES point selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES point upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES point lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if 1 <= x <= 3 and y <= 2 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_point_subpixel_boundary_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((0.0, -0.5, 0, 1),), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES point-subpixel-boundary resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES point-subpixel-boundary selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES point-subpixel-boundary upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES point-subpixel-boundary lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x == 1 and y == 0 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_point_size_clamp_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((0.25, -0.25, 0, 1),), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES point-size-clamp resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES point-size-clamp selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES point-size-clamp upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES point-size-clamp lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x == 2 and y == 1 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_zero_point_size_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((0.25, -0.25, 0, 1),), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES zero-point-size resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES zero-point-size selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES zero-point-size upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES zero-point-size lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x == 2 and y == 1 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command



def verify_public_gles31_point_sizes_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((-0.75, -0.75, 0, 1), (0.25, -0.25, 0, 1)), index_format=2,
        instance_data=b''.join(struct.pack('<4f', *value) for value in ((1, 0, 0, 0), (3, 0, 0, 0))),
        instance_divisor=0, instance_stride=16, instance_format=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES point-sizes resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES point-sizes selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES point-sizes upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES point-sizes lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if (x == 0 and y == 0) or (1 <= x <= 3 and y <= 2) else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command




def verify_public_gles31_nan_point_size_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((0.25, -0.25, 0, 1),), index_format=2,
        instance_data=struct.pack('<4f', float('nan'), 0.0, 0.0, 0.0),
        instance_divisor=0, instance_stride=16, instance_format=0)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES nan-point-size resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES nan-point-size selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES nan-point-size upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES nan-point-size lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(b''.join((red if x == 2 and y == 1 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_point_max_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((0.25, -0.25, 0, 1),), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES point-max resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES point-max selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES point-max upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES point-max lost its original allocation or texel')
    red = bytes((255, 0, 0, 255))
    black = bytes(4)
    rows = tuple(red * 4 for _ in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_pointcoord_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile):
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=4, width=4,
        positions=((0.25, -0.25, 0, 1),), index_format=2)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES pointcoord resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 0) and not any(binding[12:]),
            'GLES pointcoord selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 0, 3, 0, 0, 1, 1, 1, 1),
            'GLES pointcoord upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 4, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + 4, 0,
                           base, 1, 1, 1, 1, 4, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 4 and view['offset'] + 4 <= size and
            space.physical(base, 4) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, 4) == bytes((255, 255, 255, 255)),
            'GLES pointcoord lost its original allocation or texel')
    gradient = tuple(bytes((v, 0, 0, 255)) for v in (0, 21, 64, 106))
    black = bytes(4)
    rows = tuple(b''.join((gradient[x] if 1 <= x <= 3 and y <= 2 else black) for x in range(4)) for y in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       rows, height=4, width=4)
    return command





def verify_public_gles31_cube_array_draw(initial, returned, description, programs, capture_data, observed_profile,
                                         *, owner_profile):
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=1, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES cube array resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 4) and not any(binding[12:]),
            'GLES cube array selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 4, 3, 0, 0, 2, 2, 1, 4),
            'GLES cube array upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    require(image[16:18] == (base + 3016, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 4, 0, base, base + 3016, 0,
                           base, 2, 2, 1, 4, 64, 0) and
            level[21] == 128 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 3016 and view['offset'] + 3016 <= size and
            space.physical(base, 3016) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            all(space.read(base + plane * 128, 8) == bytes((20 + 10 * plane, 0, 0, 255)) * 2
                for plane in range(24)),
            'GLES cube array lost its original allocation or layer texels')
    expected = b''.join(bytes((20 + 60 * layer, 0, 0, 255)) for layer in range(4))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       expected, height=1, width=4)
    return command


def verify_public_gles31_cube_draw(initial, returned, description, programs, capture_data, observed_profile,
                                   *, owner_profile):
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=1, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES cube resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 2) and not any(binding[12:]),
            'GLES cube selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 2, 3, 0, 0, 2, 2, 1, 1),
            'GLES cube upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    faces = bytearray()
    for face in range(6):
        plane = bytearray(128)
        plane[0:8] = bytes((30 + 40 * face, 0, 0, 255)) * 2
        plane[64:72] = plane[0:8]
        faces.extend(plane)
    require(image[16:18] == (base + 712, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 2, 0, base, base + 712, 0,
                           base, 2, 2, 1, 1, 64, 0) and
            level[21] == 128 and level[24] == 4 and level[30:32] == (0, 0) and
            view['bytes'] == 712 and view['offset'] + 712 <= size and
            space.physical(base, 712) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            all(space.read(base + face * 128 + row * 64, 8) == bytes((30 + 40 * face, 0, 0, 255)) * 2
                for face in range(6) for row in range(2)),
            'GLES cube lost its original allocation or face texels')
    # Direction (x*0.5, 0.25, 1) selects +Z for pixels 0,1 and +X for 2,3.
    expected = b''.join(bytes((red, 0, 0, 255)) for red in (190, 190, 30, 30))
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       expected, height=1, width=4)
    return command


def verify_public_gles31_multisample_draw(initial, returned, description, programs, capture_data, observed_profile,
                                          *, owner_profile, copied=False):
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=1, width=4)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, 1) and len(views) == 1,
            'wrong GLES multisample resource table')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:12] == (0x47584201, 64, 1, *ident, 1, 0, 0, 0, 0, 6) and not any(binding[12:]),
            'GLES multisample selected a different protected texture')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *ident, 0, 6, 3, 0, 0, 4, 2, 1, 1),
            'GLES multisample upload lost the native format or extent')
    base = image[15]
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    level = struct.unpack('<32I', space.read(image[19], 128))
    if copied:
        green, red, blue = bytes((0, 255, 0, 255)), bytes((255, 0, 0, 255)), bytes((0, 0, 255, 255))
        expected = green + red + blue + red
        samples = green * 4 + red * 4 + blue * 4 + red * 4 + green * 16
    else:
        expected = samples = b''.join(bytes((21 + 11 * sample, 0, 0, 255)) for sample in range(4))
    require(image[16:18] == (base + 128, 0) and
            level[:19] == (0x47584c01, 128, 1, *ident, 0, 6, 0, base, base + 128, 0,
                           base, 4, 2, 1, 1, 64, 0) and
            level[21] == 0 and level[24] == 4 and level[30:32] == (4, 0) and
            view['bytes'] == 128 and view['offset'] + 128 <= size and
            space.physical(base, 128) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable) and
            space.read(base, len(samples)) == samples,
            'GLES multisample lost its original allocation or expected samples')
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       expected, height=1, width=4)
    return command


# Native storage ID, bytes per texel and red endpoint in the original
# little-endian GEM. Depth uploads use GL packing at the API boundary.
GLES_UPLOAD_FORMATS = {
    'normalized': ((0, 1, 255), (1, 2, 255), (2, 3, 255), (3, 4, 255),
                   (4, 2, 0xf800), (5, 2, 0xf000), (6, 2, 0xf800), (7, 4, 1023), (8, 4, 255),
                   (36, 1, 127), (37, 2, 127), (38, 3, 127), (39, 4, 127), (46, 3, 255)),
    'float': tuple((28 + 2 * (channels - 1) + i, channels * width, value)
                   for channels in range(1, 5) for i, (width, value) in
                   enumerate(((2, 0x3c00), (4, 0x3f800000)))) + ((47, 4, 0x3c0), (48, 4, 0x80000100)),
    'signed': tuple((first + 2 * i, channels * width, (1 << (8 * width)) - 1)
                    for first, channels in ((9, 1), (15, 2), (21, 4), (40, 3))
                    for i, width in enumerate((1, 2, 4))),
    'unsigned': tuple((first + 2 * i, channels * width, 1)
                      for first, channels in ((10, 1), (16, 2), (22, 4), (41, 3))
                      for i, width in enumerate((1, 2, 4))) + ((27, 4, 1),),
    'depth': ((49, 2, 0xffff), (50, 4, 0xffffff), (51, 4, 0x3f800000),
              (52, 4, 0xffffff), (53, 8, 0x3f800000)),
}


def gles_upload_row(fmt, size, red, slot):
    stencil = {52: 0x5a000000, 53: 0x5a00000000}.get(fmt, 0)
    return b''.join((stencil | (red if (slot + 1) >> x & 1 else 0)).to_bytes(size, 'little') for x in range(4))


def gles_upload_storage(fmt, size, red, slot):
    # The RGBX8 upload leaves X zero. Its missing alpha is supplied by
    # the view. The SNORM and sRGB conversions store one in the backing.
    if fmt in (2, 38, 46):
        alpha = {2: 0, 38: 127, 46: 255}[fmt]
        data = b''.join(bytes((red if (slot + 1) >> x & 1 else 0, 0, 0, alpha)) for x in range(4))
        return {2: 3, 38: 39, 46: 8}[fmt], 4, data
    if fmt == 5:
        return 3, 4, gles_upload_row(3, 4, 255, slot)
    return fmt, size, gles_upload_row(fmt, size, red, slot)


def verify_public_gles31_uploads(initial, returned, description, programs, capture_data, observed_profile,
                                  *, owner_profile, group):
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=1)
    formats = GLES_UPLOAD_FORMATS[group]
    count = len(formats)
    ident = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(len(views) == count and root[:8] == (0x47585201, 128, 1, *ident, 1, count),
            'wrong number of original uncompressed texture bindings')
    outputs = [(word >> 26, word >> 12 & 7) for word, in struct.iter_unpack('<I', programs[1])
               if word & 127 == 0x2b and word >> 26 in (4, 5, 6, 28, 29)]
    expected = [(4, channel) for fmt, _, _ in formats
                for channel in ((0, 3) if fmt in (2, 38, 46) else (0,))]
    require(outputs == expected, f'wrong {group} checked sample instructions {outputs}')
    kind = {'signed': 2, 'unsigned': 1}.get(group, 0)
    # Mesa's st_convert_sampler forces integer textures to nearest mip
    # selection even on this single-level view.
    minimum = 2 if kind else 0
    sources = set()
    pixels = bytearray(16)
    mismatches = []
    for slot, ((fmt, size, red), view) in enumerate(zip(formats, views, strict=True)):
        storage, size, data = gles_upload_storage(fmt, size, red, slot)
        binding = struct.unpack('<16I', space.read(root[8] + 64 * slot, 64))
        sampler = struct.unpack('<16I', space.read(root[14] + 64 * slot, 64))
        image = struct.unpack('<32I', space.read(root[11] + 128 * slot, 128))
        require(binding[:11] == (0x47584201, 64, 1, *ident, 1, slot, slot, slot, kind) and not any(binding[11:]),
                f'wrong original texture slot or numeric class for format {fmt}')
        require(sampler[:12] == (0x47585301, 64, 1, *ident, slot, minimum, 0, 1, 1, 0) and not any(sampler[14:]),
                f'wrong nearest sampler for format {fmt}, got {sampler[6:12]}')
        require(image[:15] == (0x47584901, 128, 1, *ident, slot, 0, storage, 0, 0, 4, 1, 1, 1),
                f'wrong storage for format {fmt}, got {image[8]}')
        if fmt == 2:
            require(image[23:28] == (1, 0, 1, 2, 5), 'RGBX8 did not force the missing alpha to one')
        base, extent = image[15], 4 * size
        pitch = extent if storage == 3 else 64
        level = struct.unpack('<32I', space.read(image[19], 128))
        require(image[16:18] == (base + extent, 0) and
                level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + extent, 0, base, 4, 1, 1, 1, pitch, 0)
                and level[24] == size, f'invalid upload view for format {fmt}')
        source, allocation = original_gem(initial, view['allocation'])
        require(view['bytes'] == extent and view['offset'] == 0 and extent <= allocation and
                space.physical(base, extent) == source and source not in sources and
                all(b <= source or a >= source + allocation for a, b in writable),
                f'format {fmt} lost its read-only input')
        sources.add(source)
        actual = space.read(base, extent)
        if actual != data:
            mismatches.append(f'format {fmt}: expected {data.hex()}, got {actual.hex()}')
        channel, bit = divmod(slot, 4)
        for x in range(4):
            if (slot + 1) & (1 << x):
                pixels[4 * x + channel] |= 17 << bit
    require(not mismatches, f'changed upload rows {mismatches}')
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       bytes(pixels), height=1)
    return command


def verify_public_gles_astc_draw(initial, returned, description, programs, capture_data, observed_profile,
                                *, owner_profile, matrix=False, srgb=False, etc2=False, block_modes=False):
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile,
        height=3 if block_modes else 1, width=8 if block_modes else 4)
    ident = GALLIUM_SAMPLE_IDENTITY
    footprints = ((4, 4), (5, 4), (5, 5), (6, 5), (6, 6), (8, 5), (8, 6),
                  (8, 8), (10, 5), (10, 6), (10, 8), (10, 10), (12, 10), (12, 12))
    if etc2 or block_modes:
        from native_joint_geometry_mesa_oracle import compressed_format_texel
    if etc2:
        footprints = ((4, 4),) * 10
    elif not matrix:
        footprints = footprints[:1]
    views = description['textures']
    count = len(footprints)
    if matrix or etc2:
        samples = [word for word, in struct.iter_unpack('<I', programs[1])
                   if word & 0xfe00007f == (4 << 26) | (1 << 25) | 0x2b]
        require(len(samples) == count, 'public compressed shader must sample each uploaded texture')
    require(root[:8] == (0x47585201, 128, 1, *ident, 1, count) and len(views) == count,
            'wrong GLES ASTC resource table')
    expected = [0.0] * 16
    sources = set()
    for slot, ((block_width, height), view) in enumerate(zip(footprints, views, strict=True)):
        binding = struct.unpack('<16I', space.read(root[8] + slot * 64, 64))
        require(binding[:10] == (0x47584201, 64, 1, *ident, 1, slot, slot, slot) and not any(binding[10:]),
                'GLES ASTC selected a different protected texture')
        image = struct.unpack('<32I', space.read(root[11] + slot * 128, 128))
        fmt = 54 + slot if etc2 else 65 + 2 * slot + srgb
        width = 152 if block_modes else 2 * block_width
        require(image[:15] == (0x47584901, 128, 1, *ident, slot, 0, fmt, 0, 0, width, height, 1, 1),
                'GLES upload lost the native ASTC format or extent')
        base = image[15]
        if etc2:
            blocks = bytearray()
            for block in range(2):
                _, _, data, rgba = compressed_format_texel(fmt, block)
                blocks.extend(data)
                value = rgba[3 if 2 <= slot <= 5 else 1 if slot >= 8 else 0]
                if slot in (7, 9):
                    value = 0.5 * value + 0.5
                weight = 68 if slot == 9 else 17 << (slot % 4)
                for pixel in range(2 * block, 2 * block + 2):
                    expected[4 * pixel + slot // 4] += value * weight
        elif block_modes:
            blocks = bytearray()
            expected = []
            for index in range(24):
                _, _, data, rgba = compressed_format_texel(fmt, index)
                blocks.extend(data)
                expected.extend(round(channel * 255) for channel in rgba)
            blocks.extend(bytes(16))
            blocks.extend(bytes.fromhex('fcffffffffffffff2020a0a00000ffff'))
            for index in (24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35):
                _, _, data, _ = compressed_format_texel(fmt, index)
                blocks.extend(data)
            blocks.extend(bytes(608 - len(blocks)))
            expected.extend((255, 0, 255, 255) * 14)
        elif matrix:
            blocks = bytearray()
            for block in range(2):
                red = (128 if srgb else 255) if slot % 2 == block else 0
                blocks.extend(bytes.fromhex('fcfdffffffffffff') + bytes((red, red, slot, slot, 0, 0, 255, 255)))
                if red:
                    for pixel in range(2 * block, 2 * block + 2):
                        expected[4 * pixel + slot // 4] += 17 << (slot % 4)
        else:
            blocks = bytes.fromhex('fcfdffffffffffff2020a0a00000ffff fcfdffffffffffff808040400000ffff')
            expected[:] = bytes((32, 160, 0, 255)) * 2 + bytes((128, 64, 0, 255)) * 2
        source, size = original_gem(initial, view['allocation'])
        level = struct.unpack('<32I', space.read(image[19], 128))
        require(image[16:18] == (base + len(blocks), 0) and
                level[:19] == (0x47584c01, 128, 1, *ident, 0, 0, 0, base, base + len(blocks), 0,
                               base, width, height, 1, 1, ((width // block_width) * 16 + 63) & ~63, 0) and
                level[24] == 16 and
                view['bytes'] == len(blocks) and view['offset'] + len(blocks) <= size and
                space.physical(base, len(blocks)) == source + view['offset'] and source not in sources and
                all(end <= source or start >= source + size for start, end in writable) and
                space.read(base, len(blocks)) == blocks,
                'GLES ASTC lost its original compressed blocks or read-only allocation')
        sources.add(source)
    if srgb and not block_modes:
        linear_red = ((128 / 255 + 0.055) / 1.055) ** 2.4
        expected = bytes(round(channel * linear_red) for channel in expected)
    if block_modes:
        # Pixel (x,y) samples block x+8y+13; blocks 26/27 are unsupported
        # CEM 2 blocks, 28/29 unsupported CEM 3 blocks, 30/31 unsupported
        # CEM 7 blocks, 32/33 unsupported CEM 11 blocks, 34/35 unsupported
        # CEM 14 blocks and 36 an unsupported CEM 15 block (all -> magenta).
        order = list(range(13, 37))
        expected = [channel for index in order
                    for channel in (expected[4 * index:4 * index + 4] if index is not None else (255, 0, 255, 255))]
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       bytes(round(channel) for channel in expected),
                                       height=3 if block_modes else 1, width=8 if block_modes else 4)
    return command


def verify_public_attachmentless_draw(initial, returned, description, programs, capture_data, observed_profile,
                                     *, owner_profile, layers=1, samples=1):
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data, observed_profile, 1,
                                                             owner_profile=owner_profile, samples=samples, layers=layers)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    require(description['colors'] == [] and not any(get(
        f'FRAME_IMAGE_PIXELS_COLORS_COLORS{i}_ENABLED') for i in range(4)) and
        not get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') and not get('FRAME_IMAGE_PIXELS_STENCIL_FORMAT'),
        'attachmentless Mesa draw acquired a framebuffer attachment')
    for i in range(6):
        require(not get(f'FRAME_IMAGE_RESOLVES{i}_ENABLE') and not any(
            get(f'FRAME_IMAGE_VIEWS{i}_{flag}') for flag in ('READABLE', 'WRITABLE', 'STORE')),
            'attachmentless Mesa draw acquired an image or resolve view')
    require(field(state, sc, 'fragment.sampleMode') == samples.bit_length() - 1 and
            not any(field(state, sc, name) for name in
                    ('fragment.colorMask', 'tests.depthEnable', 'tests.stencilEnable')),
            'attachmentless Mesa draw changed fragment export, sample or test state')
    vertices = b''.join(struct.pack('<4f', x, y, 0, 1) for x, y in ((-1, -1), (3, -1), (-1, 3)))
    public_gl_draw_inputs(initial, space, writable, description, programs, vertex,
                          field(state, sc, 'fragment.shaderPc'), vertices, vertex_offset=0)
    query = description['visibility']
    address = query['physical']
    require(initial.read(address, 4096) == b'\xa5' * 4096, 'visibility result page was not guarded')
    if returned is not None:
        words = struct.unpack('<16I', returned.read(address, 64))
        require(words == (0x47514f02, 64, query['context'], query['cookie'], 0, 0, 0, query['root'], *([0] * 8)),
                'active visibility record changed before the draw retired')
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable,
                              [(address, address + 64)])
    return command


def verify_public_gl_texture_gather(initial, returned, description, programs, capture_data, observed_profile,
                                     *, owner_profile):
    # Desktop GLSL gl_FragColor broadcasts to all four draw buffers.
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=1, color_mask=15)
    identity = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(root[:8] == (0x47585201, 128, 1, *identity, 1, 1) and len(views) == 1,
            'wrong public gather resource table')
    image = struct.unpack('<32I', space.read(root[11], 128))
    require(image[:15] == (0x47584901, 128, 1, *identity, 0, 0, 3, 0, 0, 2, 2, 1, 1),
            'wrong public gather texture or format')
    level = struct.unpack('<32I', space.read(image[19], 128))
    base, pitch = image[15], level[17]
    extent = pitch + 8
    view = views[0]
    source, size = original_gem(initial, view['allocation'])
    require(pitch in (8, 64) and image[16] == base + extent and
            view['bytes'] == extent and view['offset'] + extent <= size and
            space.physical(base, extent) == source + view['offset'] and
            all(end <= source or start >= source + size for start, end in writable),
            'public gather did not retain the original read-only texture')
    rows = (bytes((16, 0, 0, 255, 64, 0, 0, 255)), bytes((128, 0, 0, 255, 224, 0, 0, 255)))
    require(all(space.read(base + row * pitch, 8) == data for row, data in enumerate(rows)),
            'public gather original texels changed')
    gathers = [word for word, in struct.iter_unpack('<I', programs[1])
               if word & 0xfe00007f == (28 << 26) | (1 << 25) | 0x2b]
    require(len(gathers) == 8, 'public draw must emit four taps for each of the two gathers')
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       bytes((128, 224, 64, 64)) * 4, height=1)
    return command


def verify_public_gl_multisample_texture_fetch(initial, returned, description, programs, capture_data,
                                               observed_profile, *, owner_profile):
    command, space, job, get, vertex, writable, _, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=1, color_mask=15)
    identity = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    require(len(views) == 2 and root[:8] == (0x47585201, 128, 1, *identity, 1, 2),
            'wrong public multisample texture resource table')
    for slot, (view, layout) in enumerate(zip(views, ((2, 1, 0), (4, 2, 128)), strict=True)):
        samples, layers, layer_pitch = layout
        target = 6 + slot
        image = struct.unpack('<32I', space.read(root[11] + slot * 128, 128))
        base = image[15]
        extent = (layers - 1) * layer_pitch + 64 + 16 * samples
        level = struct.unpack('<32I', space.read(image[19], 128))
        require(image[:17] == (0x47584901, 128, 1, *identity, slot, target, 3, 0, 0,
                              4, 2, 1, layers, base, base + extent) and
                level[13:25] == (4, 2, 1, layers, 64, 0, 0, 0, layer_pitch, 0, 0, 4) and
                level[30:32] == (samples, 0), 'wrong protected interleaved multisample layout')
        physical, allocation = original_gem(initial, view['allocation'])
        require(view['bytes'] == extent and view['offset'] + extent <= allocation and
                space.physical(base, extent) == physical + view['offset'] and
                all(end <= physical or start >= physical + allocation for start, end in writable),
                'multisample fetch lost its original read-only allocation')
        for layer in range(layers):
            expected = b''.join(bytes((10 + 38 * slot + 13 * layer + 11 * sample, 0, 0, 255))
                                for sample in range(samples))
            require(space.read(base + layer * layer_pitch, len(expected)) == expected,
                    'multisample source texels changed')
    fetches = [word for word, in struct.iter_unpack('<I', programs[1])
               if word & 0xfe00007f == (29 << 26) | (1 << 25) | 0x2b]
    require(len(fetches) == 16 and all(len(set(fetches[i:i + 4])) == 4 for i in range(0, 16, 4)),
            'each public sample lookup must emit four native component fetches')
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       bytes((21, 10, 94, 70)) * 4, height=1)
    return command


def verify_public_gl_combined_textures(initial, returned, description, programs, capture_data, observed_profile,
                                       *, owner_profile, es31=False, bounded=False):
    policy = 0x80 if bounded else 0
    command, space, job, get, vertex, writable, root_va, root = public_gles_textured_job(
        initial, description, programs, capture_data, observed_profile, owner_profile, height=1,
        color_mask=1 if es31 else 15)
    identity = GALLIUM_SAMPLE_IDENTITY
    views = description['textures']
    originals = [original_gem(initial, view['allocation']) for view in views]
    bindings = root_va + 128
    images = bindings + 3 * 64
    samplers = images + 3 * 128
    require(len(views) == 3 and len({address for address, _ in originals}) == 3 and
            root[:8] == (0x47585201 | policy, 128, 1 | policy, *identity, 1, 3) and
            root[8:18] == (bindings, images, 0, images, samplers, 0, samplers, 0, samplers + 3 * 128, 0) and
            not any(root[18:]), 'wrong combined texture binding table')

    def verify_buffer_root(stage, table):
        binding = struct.unpack('<16I', space.read(table[8], 64))
        require(binding == (0x47584201, 64, 1, *identity, stage, 0, 0, 0, 0, 5, 0, 0, 0, 0),
                'wrong direct public buffer binding')
        image = struct.unpack('<32I', space.read(table[11], 128))
        base = image[15]
        texels, offset = 65536, 4092
        extent = texels * 12
        limit = base + extent
        level = struct.unpack('<32I', space.read(image[19], 128))
        require(image[:15] == (0x47584901, 128, 1, *identity, 0, 5, 33, 0, 0, 1, 1, 1, 1) and
                image[16:18] == (limit, 0) and image[28:31] == (texels, extent, 0) and
                level[:17] == (0x47584c01, 128, 1, *identity, 0, 5, 0, base, limit, 0, base, 1, 1, 1, 1) and
                not any(level[17:24]) and level[24:28] == (12, texels, extent, 0) and not any(level[28:]),
                'wrong public RGB32F buffer range')
        physical, allocation = originals[0]
        if bounded:
            guard = struct.pack('<3f', .5, .5, .5)
            require(initial.read(physical + offset - 12, 12) == guard and
                    initial.read(physical + offset + extent, 12) == guard,
                    'missing nonzero guard texels around the bounded view')
        view = views[0]
        require((view['offset'], view['bytes']) == (offset, extent) and offset + extent <= allocation and
                space.physical(base, extent) == physical + offset and
                all(end <= physical or start >= physical + allocation for start, end in writable) and
                space.read(base, 12) == struct.pack('<3f', .125, 0, 0) and
                space.read(limit - 12, 12) == struct.pack('<3f', .375, .125, 0),
                'public buffer target lost its original read-only range or endpoint texels')

    if es31:
        vertex_va = vertex('RESOURCES_ADDRESS')
        require(vertex('RESOURCES_VERSION') == 1 and vertex_va != root_va,
                'missing separate vertex buffer root')
        vertex_table = struct.unpack('<32I', space.read(vertex_va, 128))
        require(vertex_table[:8] == (0x47585201 | policy, 128, 1 | policy, *identity, 0, 1) and
                vertex_table[8:18] == (vertex_va + 128, vertex_va + 192, 0, vertex_va + 192,
                                       vertex_va + 320, 0, 0, 0, 0, 0) and not any(vertex_table[18:]),
                'wrong public buffer-only vertex table')
        verify_buffer_root(0, vertex_table)
        verify_buffer_root(1, root)
        require(space.read(samplers, 128) == bytes(128), 'public buffer acquired a sampler record')
        vertex_functions = {word >> 26 for word, in struct.iter_unpack('<I', programs[0])
                            if word & 0x0200007f == 0x0200002b}
        require({5, 6} <= vertex_functions, 'original public vertex code lost a buffer query or fetch')
    shapes = ((4, 1, 1, 42), (7, 4, 2, 2), (0, 2, 2, 1))
    for slot, (target, width, height, layers) in enumerate(shapes):
        if es31 and slot == 0:
            continue
        binding = struct.unpack('<16I', space.read(bindings + slot * 64, 64))
        require(binding == (0x47584201, 64, 1, *identity, 1, slot, slot, 2 * slot, 0, target, 0, 0, 0, 0),
                'wrong combined public texture binding')
        image = struct.unpack('<32I', space.read(images + slot * 128, 128))
        level = struct.unpack('<32I', space.read(image[19], 128))
        base, pitch = image[15], level[17]
        require(image[:15] == (0x47584901, 128, 1, *identity, slot, target, 3, 0, 0, width, height, 1, layers) and
                level[13:17] == (width, height, 1, layers) and level[24] == 4,
                'wrong combined public texture shape')
        if target == 4:
            require(pitch == level[21] == 64, 'wrong cube-array face stride')
            extent = 251 * 64 + 4
            texels = [(face * 64, bytes((0, 179 if face == 251 else face & 127, 0, 255))) for face in range(252)]
        elif target == 7:
            require(pitch == 64 and level[21] == 128 and level[30:32] == (4, 0),
                    'wrong public interleaved multisample layout')
            extent = 256
            texels = [(layer * 128 + sample * 4, bytes((48 + 13 * layer + 11 * sample, 0, 0, 255)))
                      for layer in range(2) for sample in range(4)]
        else:
            require(pitch in (8, 64), 'wrong gather row pitch')
            extent = pitch + 8
            texels = [(0, bytes((16, 0, 0, 255, 64, 0, 0, 255))),
                      (pitch, bytes((128, 0, 0, 255, 224, 0, 0, 255)))]
            sampler = struct.unpack('<32I', space.read(samplers + slot * 128, 128))
            require(sampler[:8] == (0x47585302, 128, 1, *identity, 2 * slot, 0) and sampler[9:11] == (3, 1) and
                    sampler[16:24] == (0x3f800000, 0, 0, 0x3f800000, 0, 0, 0, 0),
                    'public gather lost its clamp-to-border sampler')
        view = views[slot]
        physical, allocation = originals[slot]
        require(view['offset'] == 0 and view['bytes'] == extent and extent <= allocation and
                image[16:18] == (base + extent, 0) and space.physical(base, extent) == physical and
                all(end <= physical or start >= physical + allocation for start, end in writable) and
                all(space.read(base + offset, len(data)) == data for offset, data in texels),
                'combined public texture lost its original read-only GEM or uploaded texels')
    functions = {word >> 26 for word, in struct.iter_unpack('<I', programs[1]) if word & 0x0200007f == 0x0200002b}
    require(({5, 6, 28, 29} if es31 else {4, 28, 29}) <= functions,
            'original public program lost a texture operation')
    red = (64, 128, 32, 32) if bounded else (64, 128, 64, 128)
    expected = b''.join(bytes((value, 94, 255, 128)) for value in red) if es31 else (
        bytes((179, 94, 255, 128)) * 4)
    verify_public_gles_textured_pixels(initial, returned, description, command, space, job, get, vertex, writable,
                                       expected, height=1)
    return command


def verify_public_multisample_draw(initial, returned, description, programs, capture_data, observed_profile,
                                   *, stencil=False, center=False, textured=False, polygon_offset=False,
                                   sample_test=None, samples=4, dither=None,
                                   owner_profile=SAMPLE_RASTER_MASK_PROFILE):
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data, observed_profile, 1,
                                                             owner_profile=owner_profile, samples=samples)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    if polygon_offset:
        require(tuple(field(state, sc, name) for name in
                      ('fragment.sampleMode', 'fragment.colorMask', 'rasterMask',
                       'tests.version', 'tests.depthEnable', 'tests.depthFunction',
                       'tests.depthWrite', 'tests.stencilEnable')) ==
                (samples.bit_length() - 1, 15, 0, 1, 1, 0, 0, 0),
                'OpenGL ES polygon-offset multisample test state changed')
        require(tuple(field(draw, dc, 'DRAW_RASTER_' + name) for name in
                      ('VERSION', 'POLYGONOFFSETENABLE', 'POLYGONOFFSETFACTOR', 'POLYGONOFFSETUNITS')) ==
                (2, 1, 0xbf800000, 0xbf800000),
                'OpenGL ES polygon-offset multisample did not program raster v2 offset state')
    else:
        version = 4 if sample_test == 'minimum-zero' else 6
        expected_state = ((version, samples.bit_length() - 1, 15, 0, 1, 1, 0, 1, 0) if sample_test else
                          (4, 2, 15, 0, 1, 1, 0, 1, 0) if textured else
                          (4, samples.bit_length() - 1, 15, 1, 1, 1, 6, 1, 1) if center else
                          (4, 2, 15, 0x1e, 4 if dither else 2, 1, 0, 1, int(stencil)))
        require(tuple(field(state, sc, name) for name in (
            'fragment.version', 'fragment.sampleMode', 'fragment.colorMask', 'rasterMask',
            'tests.version', 'tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite', 'tests.stencilEnable')) ==
            expected_state, 'OpenGL coverage, fragment rate or test state changed')
    if textured:
        verify_public_gl_texture_inputs(initial, space, writable, state, sc, description.get('textures'))
    if sample_test in ('rate', 'interpolation'):
        require(field(state, sc, 'fragment.uniforms.version') == 1, 'OpenGL gl_NumSamples has no uniform root')
        verify_public_gl_sample_count(initial, space, description,
                                      field(state, sc, 'fragment.uniforms.address'), writable, samples)
    points = ((-1, -1), (3, -1), (-1, 3))
    if sample_test == 'interpolation':
        verify_mixed_interpolation_program(state, sc, programs[1])
        points = ((-11 / 16, -1), (1, -1), (-11 / 16, 1))
    if stencil:
        for face, values in (('front', (4, 0xda, 0x0b, 0x0f, 2, 6, 5)),
                             ('back', (5, 0xb1, 0x07, 0xf0, 5, 1, 2))):
            require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                          ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                    values, f'wrong OpenGL {face} stencil state')
        points = ((-1, -1), (1, -1), (-1, 0), (1, -1), (1, 0), (-1, 0),
                  (-1, 0), (-1, 1), (1, 0), (1, 0), (-1, 1), (1, 1))
    if center:
        left, right = -11 / 16, 5 / 16
        points = ((left, -1), (right, -1), (left, 1), (right, -1), (right, 1), (left, 1))
        for face in ('front', 'back'):
            require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                          ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                    (6, 0, 0xff, 0xff, 0, 0, 3), f'wrong OpenGL center {face} stencil state')
    vertices = b''.join(struct.pack('<4f', x, y, x / 2 if center else 0, 1) for x, y in points)
    public_gl_draw_inputs(initial, space, writable, description, programs, vertex,
                          field(state, sc, 'fragment.shaderPc'), vertices)

    allowed = []
    shades = tuple(bytes(color) for color in ((255, 0, 0, 191), (0, 255, 0, 64), (0, 0, 255, 128),
                                             (255, 255, 255, 255))) + (struct.pack('<I', 0x5a800000),)
    polygon_shades = tuple(bytes(color) for color in ((255, 0, 0, 255), (0, 255, 0, 255),
                                                      (0, 0, 255, 255), (255, 255, 255, 255))) + (
        struct.pack('<I', 0x5a800000),)
    polygon_clear = (bytes(4),) * 4 + (struct.pack('<I', 0x5a800000),)
    for slot, allocation, shade in zip(range(5), description['colors'], shades, strict=True):
        if slot == 4:
            require(get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 4, 'wrong GL D24S8 depth target')
            clear = struct.pack('<I', 0x5affffff)
        else:
            color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
            require(get(color + 'ENABLED') == 1 and get(color + 'FORMAT') == 3 and get(color + 'CHANNELMASK') == 15,
                    f'wrong GL RGBA8 multisample target {slot}')
            clear = bytes(4)
        view = f'FRAME_IMAGE_VIEWS{slot}_'
        base = get(view + 'BASE')
        physical, size = original_gem(initial, allocation)
        span = public_multisample_writable(space, writable, base, get(view + 'LIMIT'))
        stencil_slot = stencil and slot == 4
        row_bytes = 16 * samples
        pitch = row_bytes if samples == 1 and slot == 4 else 64
        extent = 3 * pitch + row_bytes
        require(span == (physical, physical + extent) and size >= (extent if sample_test else 256) and
                tuple(get(view + name) for name in ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'STORE')) ==
                (4, 4, pitch, 1, 1), f'wrong original GL multisample image at slot {slot}')
        if polygon_offset:
            before = polygon_clear[slot] * (16 * samples)
            expected = polygon_shades[slot] * (16 * samples)
        else:
            before = public_multisample_stencil(False) if stencil_slot else clear * (16 * samples)
            expected = (b''.join(public_gl_textured_pixel(slot, x, y) * samples for y in range(4) for x in range(4))
                        if textured else
                        b''.join(public_center_pixel(slot, x, y) * samples for y in range(4) for x in range(4))
                        if center else public_multisample_stencil(True) if stencil_slot else
                        public_gl_sample_test_image(slot, samples, sample_test) if sample_test else
                        public_dither_image(slot, dither) if dither is not None else
                        public_multisample_pixels(clear, shade, stencil))
        for y in range(4):
            start = physical + y * pitch
            row = slice(y * row_bytes, (y + 1) * row_bytes)
            allowed.append((start, start + row_bytes))
            require(initial.read(start, row_bytes) == before[row], f'wrong GL clear at slot {slot}, row {y}')
            if returned is not None:
                require(returned.read(start, row_bytes) == expected[row],
                        f'GL multisample slot {slot}, row {y} disagreed with coverage and late tests')

    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command


TYPED_MRT_GROUPS = (
    (0, 1, 2, 3), (4, 5, 6, 7), (8, 9, 10, 27),
    (11, 12, 13, 14), (15, 16, 17, 18), (19, 20, 21, 22), (23, 24, 25, 26),
    (28, 29, 30, 31), (34, 35, 22, 3), (2, 3, 21, 34),
)
GALLIUM_RGB_TARGETS = (2, 32, 33, 35)


def typed_mrt_texel(fmt):
    """Return the original shader type and independently packed attachment bits."""
    size = COLOR_RESOLVE_BYTES[fmt]
    if 9 <= fmt <= 26:
        signed = fmt % 2 == 1
        channels = (1, 2, 4)[(fmt - 9) // 6]
        values = (-7, 13, -23, 63) if signed else (5, 17, 38, 3)
        return (2 if signed else 1), b''.join(
            v.to_bytes(size // channels, 'little', signed=signed) for v in values[:channels])
    if fmt == 27:
        return 1, struct.pack('<I', 5 | 17 << 10 | 38 << 20 | 3 << 30)
    if fmt >= 28:
        return 0, struct.pack('<4e' if fmt % 2 == 0 else '<4f', -0.5, 0.25, 1.5, 1.0)[:size]
    # Linear (1, 1/4, 3/4, 1). Packed 16-bit formats place red in the high bits.
    if fmt < 4:
        return 0, bytes((255, 64, 191, 255))[:size]
    if fmt == 8:
        return 0, bytes((255, 137, 225, 255))
    packed = (31 << 11 | 16 << 5 | 23, 0xf4bf, 31 << 11 | 8 << 6 | 23 << 1 | 1,
              1023 | 256 << 10 | 767 << 20 | 3 << 30)
    return 0, packed[fmt - 4].to_bytes(size, 'little')


def verify_typed_mrt(initial, returned, description, programs, capture_data, observed_profile,
                     *, owner_profile, group):
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data, observed_profile, 1,
        owner_profile=owner_profile, samples=1)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    require(tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name)
                  for name in ('ENABLE', 'MINX', 'MINY', 'MAXX', 'MAXY')) == (1, 1, 1, 4, 3),
            'wrong typed MRT scissor')
    require(tuple(field(state, sc, name) for name in
                  ('fragment.sampleMode', 'fragment.colorMask', 'blend.enable', 'tests.depthEnable',
                   'tests.stencilEnable')) == (0, 15, 0, 0, 0) and get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 0,
            'unexpected sample, color, blend or depth/stencil state for typed MRT')
    vertices = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    indexed = group == 'rgb'
    public_gl_draw_inputs(initial, space, writable, description, programs, vertex,
                          field(state, sc, 'fragment.shaderPc'), vertices,
                          index_format=2 if indexed else 0, base_vertex=0xffffffff if indexed else 0)
    if indexed:
        view = description['indexView']
        indices, length = original_gem(initial, view['allocation'])
        base = vertex('INPUT_INDICES_BASE')
        require((uint(view['offset']), uint(view['bytes'])) == (2, 6) and length >= 8 and
                vertex('INPUT_INDICES_LIMIT') == base + 6 and space.physical(base, 6) == indices + 2 and
                initial.read(indices, 8) == struct.pack('<4H', 0xbeef, 1, 2, 3) and
                all(b <= indices or a >= indices + length for a, b in writable),
                'Gallium RGB draw lost the original read-only indices')
    allowed, images = [], []
    formats = GALLIUM_RGB_TARGETS if group == 'rgb' else TYPED_MRT_GROUPS[group]
    if group == 9:
        require(field(state, sc, 'blend.version') == 2, 'missing typed MRT indexed blend controls')
    for slot, (allocation, fmt) in enumerate(zip(description['colors'], formats, strict=True)):
        kind, texel = typed_mrt_texel(fmt)
        clear = bytes(len(texel))
        if group == 9:
            # The same DST_ALPHA blend must see one on RGBX, zero on
            # transparent RGBA8, bypass RGBA8I, and mix in FP16 on RGBA16F.
            controls = field(state, sc, f'blend.buffers[{slot}]')
            factors = (1, 0) if fmt == 2 else (8, 9)
            expected = 0 if kind else 1 | factors[0] << 1 | factors[1] << 5
            require(controls & 0x1ff == expected, f'wrong typed MRT blend enable or RGB factors at slot {slot}')
            if fmt == 3:
                texel = clear
            elif fmt == 34:
                clear = struct.pack('<4e', 0, 0, 0, 0.5)
                texel = struct.pack('<4e', -0.25, 0.125, 0.75, 0.75)
        # GL_RGB8 is a Mesa RGBX8 renderbuffer. Preserve the fourth byte
        # independently of its initial contents and suppress alpha stores.
        storage, mask = (3, 7) if fmt == 2 and group != 'rgb' else (fmt, 15)
        size_bytes = COLOR_RESOLVE_BYTES[storage]
        color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
                (1, storage, mask, 0) and field(state, sc, f'fragment.colorTypes[{slot}]') == kind,
                f'wrong typed MRT slot {slot} format, shader type, write mask or load')
        physical, size = original_gem(initial, allocation)
        require(all(physical + size <= a or physical >= b for a, b in images), 'typed MRT colors overlap')
        images.append((physical, physical + size))
        row_bytes = 4 * size_bytes
        pitch = (row_bytes + 63) & ~63
        extent = 3 * pitch + row_bytes
        view = f'FRAME_IMAGE_VIEWS{slot}_'
        require(size >= extent and tuple(get(view + name) for name in
                ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 4, pitch, 1, 1, 1) and
                public_multisample_writable(space, writable, get(view + 'BASE'), get(view + 'LIMIT')) ==
                (physical, physical + extent), f'wrong typed MRT view at slot {slot}')
        for y in range(4):
            start = physical + y * pitch
            for x in range(4):
                address = start + x * size_bytes
                require(initial.read(address, len(texel)) == clear,
                        f'wrong clear at slot {slot}, pixel {x},{y}')
                if not x or y not in (1, 2):
                    continue
                allowed.append((address, address + len(texel)))
                if returned is not None:
                    actual = returned.read(address, len(texel))
                    require(actual == texel,
                            f'typed MRT format {fmt}, pixel {x},{y}: {actual.hex()} expected {texel.hex()}')
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command


def verify_public_indexed_blend_draw(initial, returned, description, programs, capture_data, observed_profile,
                                     *, owner_profile, samples, depth_bits, original_colors=None):
    second = original_colors is not None
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data, observed_profile, 1,
        owner_profile=owner_profile, samples=samples, epoch=2 if second else 1)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    state_fields = (
        'version', 'blend.version', 'blend.enable', 'fragment.version', 'fragment.sampleMode', 'fragment.colorMask',
        'rasterMask', 'tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite', 'tests.stencilEnable')
    state_values = tuple(field(state, sc, name) for name in state_fields)
    require(state_values == (2, 2, 0, 1, samples.bit_length() - 1, 15, 0, 1, 6, 1, 1),
            f'wrong OpenGL indexed blend or test state: {dict(zip(state_fields, state_values))}')
    for face in ('front', 'back'):
        require(tuple(field(state, sc, f'tests.{face}.{name}') for name in
                      ('function', 'reference', 'readMask', 'writeMask', 'fail', 'depthFail', 'depthPass')) ==
                (6, 37, 0xff, 0xff, 0, 0, 2), f'wrong OpenGL {face} stencil replacement')
    masks = (15, 5, 10, 13) if second else (15, 5, 10, 11)
    controls = (0x07800000, 0x0295db97, 0x05462223, 0x06800000) if second else (
        0x078002a9, 0x0295db97, 0x05000000, 0x05800000)
    constant = (0.75, 0.25, 0.125, 1.0) if second else (0.25, 0.5, 0.75, 0.5)
    require(tuple(field(state, sc, f'blend.buffers[{i}]') for i in range(4)) == controls and
            struct.pack('<4I', *(field(state, sc, f'blend.constant[{i}]') for i in range(4))) ==
            struct.pack('<4f', *constant), 'wrong OpenGL per-buffer controls or shared blend color')
    vertices = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    public_gl_draw_inputs(initial, space, writable, description, programs, vertex,
                          field(state, sc, 'fragment.shaderPc'), vertices, vertex_offset=0)

    colors = description['colors']
    require(len(colors) == 5 and (not second or colors == original_colors),
            'OpenGL indexed blending lost an original color or depth/stencil GEM')
    require(get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == (5 if depth_bits == 32 else 4) and
            get('FRAME_IMAGE_PIXELS_DEPTH_LOADOP') == 0,
            'wrong OpenGL indexed blending depth/stencil format')
    for slot, mask in enumerate(masks):
        color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        require(tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
                (1, 3, mask, 0), f'wrong OpenGL indexed blending color state at slot {slot}')

    # RGBA8 results after applying each draw's independent factors, equations and masks.
    # In draw two slot 2 keeps destination green and alpha via MIN/MAX even though the shader changes both.
    clear = (bytes((32, 64, 96, 128)),) * 4
    first = tuple(map(bytes, ((80, 64, 144, 128), (8, 64, 0, 128), (32, 191, 96, 255), (191, 32, 96, 255))))
    final = tuple(map(bytes, ((128, 64, 191, 128), (0, 64, 0, 128), (32, 191, 96, 255), (191, 32, 128, 255))))
    # The producer seeds originals with 0xa5. The clear and draw preserve the three unused bytes in D32FS8.
    depth_clear, depth_drawn = ((struct.pack('<fI', 1, 0xa5a5a500), struct.pack('<fI', 0.5, 0xa5a5a525))
                                if depth_bits == 32 else
                                (struct.pack('<I', 0x00ffffff), struct.pack('<I', 0x25800000)))
    old_pixels = first + (depth_drawn,) if second else clear + (depth_clear,)
    new_pixels = (final if second else first) + (depth_drawn,)
    allowed = []
    for slot, (allocation, old, new) in enumerate(zip(colors, old_pixels, new_pixels, strict=True)):
        physical, size = original_gem(initial, allocation)
        row_bytes = 4 * samples * len(new)
        pitch = row_bytes if depth_bits == 24 and samples == 1 and slot == 4 else (row_bytes + 63) & ~63
        extent = 3 * pitch + row_bytes
        view = f'FRAME_IMAGE_VIEWS{slot}_'
        require(size >= extent and
                tuple(get(view + name) for name in
                      ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 4, pitch, 1, 1, 1) and
                public_multisample_writable(space, writable, get(view + 'BASE'), get(view + 'LIMIT')) ==
                (physical, physical + extent), f'wrong original OpenGL indexed blending view at slot {slot}')
        for row in range(4):
            start = physical + row * pitch
            allowed.append((start, start + row_bytes))
            before = initial.read(start, row_bytes)
            require(before == old * (4 * samples),
                    f'indexed blend draw {1 + second}, slot {slot}, row {row} input: {before.hex()}')
            if returned is not None:
                after = returned.read(start, row_bytes)
                require(after == new * (4 * samples),
                        f'indexed blend draw {1 + second}, slot {slot}, row {row} result: {after.hex()}')

    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command


def verify_public_advanced_blend_draw(initial, returned, description, programs, capture_data, observed_profile,
                                      *, owner_profile, srgb=False, original_colors=None):
    second = original_colors is not None
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data, observed_profile, 1,
        owner_profile=owner_profile, samples=1, epoch=2 if second else 1)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    mask = 13 if second else 15
    controls = (mask << 23) | (1 << 27) | 1
    state_fields = ('version', 'blend.version', 'blend.enable', 'blend.buffers[0]', 'blend.buffers[1]',
                    'blend.buffers[2]', 'blend.buffers[3]', 'fragment.version', 'fragment.colorMask',
                    'fragment.sampleMode', 'rasterMask', 'tests.depthEnable', 'tests.stencilEnable')
    state_values = tuple(field(state, sc, name) for name in state_fields)
    require(state_values == (3, 3, 0, controls, 0, 0, 0, 4, 1, 0, 0, 0, 0),
            f'wrong GLES advanced Multiply state: {dict(zip(state_fields, state_values))}')
    vertices = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    public_gl_draw_inputs(initial, space, writable, description, programs, vertex,
                          field(state, sc, 'fragment.shaderPc'), vertices, vertex_offset=0)
    colors = description['colors']
    color = 'FRAME_IMAGE_PIXELS_COLORS_COLORS0_'
    color_format = 8 if srgb else 35
    require(len(colors) == 1 and (not second or colors == original_colors) and
            tuple(get(color + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) ==
            (1, color_format, mask, 0) and
            get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == 0, 'wrong original GLES advanced blending attachment')
    physical, size = original_gem(initial, colors[0])
    row_bytes = 16 if srgb else 64
    extent = 3 * 64 + row_bytes
    view = 'FRAME_IMAGE_VIEWS0_'
    require(size >= extent and
            tuple(get(view + name) for name in ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE',
                                                'STORE')) == (4, 4, 64, 1, 1, 1) and
            public_multisample_writable(space, writable, get(view + 'BASE'), get(view + 'LIMIT')) ==
            (physical, physical + extent), 'wrong original advanced blend writable image')

    # GLES Multiply uses premultiplied s*d + s*(1-da) + d*(1-sa), with source-over alpha.
    # sRGB decodes the stored RGB bytes before each draw and re-encodes the result. Alpha is linear.
    if srgb:
        clear, first, final = map(bytes, ((99, 137, 71, 159), (152, 125, 105, 207), (171, 125, 109, 231)))
    else:
        clear = struct.pack('<4f', 0.125, 0.25, 0.0625, 0.5)
        first = struct.pack('<4f', 0.375, 0.21875, 0.171875, 0.75)
        final = struct.pack('<4f', 0.5, 0.21875, 0.19140625, 0.875)
    old, new = (first, final) if second else (clear, first)
    allowed = []
    for row in range(4):
        start = physical + row * 64
        allowed.append((start, start + row_bytes))
        actual = initial.read(start, row_bytes)
        require(actual == old * 4, f'wrong GLES advanced Multiply input at row {row}: {actual.hex()}')
        if returned is not None:
            actual = returned.read(start, row_bytes)
            require(actual == new * 4, f'wrong GLES advanced Multiply result at row {row}: {actual.hex()}')
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command


def depth_texture_values(data, depth_bits):
    word = '<I' if depth_bits == 24 else '<H'
    mask = (1 << depth_bits) - 1
    return tuple(value & mask for (value,) in struct.iter_unpack(word, data))


def verify_depth_texture_view(initial, space, writable, view, original_depth, root_va, identity,
                              *, depth_rows, depth_bits, shadow_compare, legacy_clamp):
    source_rows = 1 if depth_rows == 1 else 8
    block_bytes = 4 if depth_bits == 24 else 2
    image_format = 50 if depth_bits == 24 else 49
    row_bytes = 4 * block_bytes
    mip_offset = 64 * source_rows
    base_level = 0 if legacy_clamp else 1
    texel_offset = 0 if legacy_clamp else mip_offset
    sampler_bytes = 128 if legacy_clamp else 64
    require(view == {'allocation': original_depth, 'offset': texel_offset,
                     'bytes': mip_offset - texel_offset + 64 * (depth_rows - 1) + row_bytes},
            'fragment shader did not bind the original rendered depth mip')
    root = struct.unpack('<32I', space.read(root_va, 128))
    require(root[:8] == (0x47585201, 128, 1, *identity, 1, 1) and
            root[8:18] == (root_va + 128, root_va + 192, 0, root_va + 192, root_va + 320, 0,
                           root_va + 320, 0, root_va + 320 + sampler_bytes, 0) and not any(root[18:]),
            'wrong depth texture root or private table bounds')
    binding = struct.unpack('<16I', space.read(root[8], 64))
    require(binding[:10] == (0x47584201, 64, 1, *identity, 1, 0, 0, 0) and not any(binding[10:]),
            'wrong protected fragment depth binding')
    image = struct.unpack('<32I', space.read(root[11], 128))
    sampler = struct.unpack(f'<{sampler_bytes // 4}I', space.read(root[14], sampler_bytes))
    sampler_magic = 0x47585302 if legacy_clamp else 0x47585301
    min_filter, wrap_s = (3, 3) if legacy_clamp else (1, 1)
    compare_function = {'lequal': 3, 'gequal': 6, 'none': 0}[shadow_compare]
    require(image[:15] == (0x47584901, 128, 1, *identity, 0, 0, image_format, base_level, 1, 8, source_rows, 1, 1) and
            image[19] == root[16] and image[21:23] == (0, 0) and image[20] >= image[19] + 256 and
            sampler[:12] == (sampler_magic, sampler_bytes, 1, *identity, 0, min_filter, 1, wrap_s, 1, 0) and
            sampler[14:16] == (int(shadow_compare != 'none'), compare_function),
            'wrong depth mip range or linear sampler')
    if legacy_clamp:
        require(sampler[16] == 0x3f800000 and not any(sampler[20:]),
                'GL_CLAMP lost its floating depth border color')
    base = image[15]
    mip = base + mip_offset - texel_offset
    level = struct.unpack('<32I', space.read(image[19] + 128, 128))
    start, size = original_gem(initial, original_depth)
    limit = base + view['bytes']
    require(view['offset'] + view['bytes'] <= size and image[16:18] == (limit, 0) and
            level[:9] == (0x47584c01, 128, 1, *identity, 1, 0, 1) and
            level[9:19] == (base, limit, 0, mip, 4, depth_rows, 1, 1, 64, 0) and
            level[24] == block_bytes and space.physical(base, view['bytes']) == start + view['offset'] and
            all(b <= start or a >= start + size for a, b in writable),
            'wrong read-only mapping or layout for the original depth mip')
    if legacy_clamp:
        level_zero = struct.unpack('<32I', space.read(image[19], 128))
        base_depth = 0x555555 if depth_bits == 24 else 0x2468
        require(level_zero[:19] == (0x47584c01, 128, 1, *identity, 0, 0, 0,
                                    base, limit, 0, base, 8, source_rows, 1, 1, 64, 0) and
                level_zero[24] == block_bytes, 'GL_CLAMP changed the original base mip layout')
        for row in range(source_rows):
            require(depth_texture_values(space.read(base + row * 64, 8 * block_bytes), depth_bits)
                    == (base_depth,) * 8, 'GL_CLAMP changed the original base mip contents')
    maximum = (1 << depth_bits) - 1
    for row in range(depth_rows):
        require(depth_texture_values(space.read(mip + row * 64, row_bytes), depth_bits) ==
                (0, 0, maximum, maximum),
                'sampled input did not contain the device-written depth values')


def verify_gl_depth_texture_draw(initial, returned, description, programs, capture_data, observed_profile,
                                 *, owner_profile, original_depth=None, depth_rows=4, depth_bits=16,
                                 shadow_compare='lequal', legacy_clamp=False, gles=False):
    sampling = original_depth is not None
    epoch = 2 if sampling else 1
    height = 4 if sampling else depth_rows
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data, observed_profile, 1,
        owner_profile=owner_profile, samples=1, epoch=epoch, draw_height=height)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    # ESSL declares only location zero. Legacy gl_FragColor broadcasts to
    # all four locations. The enabled attachment still has RGBA mask 15.
    outputs = 1 if gles else 15
    state_values = tuple(field(state, sc, name) for name in (
        'fragment.version', 'fragment.sampleMode', 'fragment.colorMask', 'rasterMask',
        'fragment.allowDepthOverride', 'tests.depthEnable', 'tests.depthFunction', 'tests.depthWrite',
        'tests.stencilEnable', 'fragment.resources.version'))
    require(state_values == ((4, 0, outputs, 0, 0, 0, 0, 0, 0, 1) if sampling else
                             (4, 0, outputs, 0, 1, 1, 6, 1, 0, 0)),
            f'wrong fragment state for depth rendering or sampling {state_values}')
    require(field(draw, dc, 'DRAW_RASTER_SCISSORENABLE') == int(not sampling),
            'wrong scissor enable for the depth producer or sampling draw')
    if not sampling:
        require(tuple(field(draw, dc, 'DRAW_RASTER_SCISSOR' + name) for name in ('MINX', 'MINY', 'MAXX', 'MAXY')) ==
                (0, 0, 2, depth_rows), 'wrong scissor for drawing the depth step')
    vertices = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    public_gl_draw_inputs(initial, space, writable, description, programs, vertex,
                          field(state, sc, 'fragment.shaderPc'), vertices)
    attachment_format = 2 if depth_bits == 24 else 1
    require(get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT') == 3 and
            get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_ENABLED') == 1 and
            get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_CHANNELMASK') == 15 and
            get('FRAME_IMAGE_PIXELS_DEPTH_FORMAT') == (0 if sampling else attachment_format),
            'wrong RGBA8 color or depth attachment format')
    if sampling:
        verify_depth_texture_view(initial, space, writable, description['depthTexture'], original_depth,
                                  field(state, sc, 'fragment.resources.address'), (1, epoch, epoch),
                                  depth_rows=depth_rows, depth_bits=depth_bits, shadow_compare=shadow_compare,
                                  legacy_clamp=legacy_clamp)

    colors = description['colors']
    require(len(colors) == (1 if sampling else 2), 'wrong number of original depth draw attachments')
    if legacy_clamp:
        gray_row = (128, 0, 0, 255) if shadow_compare == 'lequal' else (128, 255, 255, 0)
    else:
        gray_row = (255, 128, 0, 0) if shadow_compare == 'gequal' else (0, 128, 255, 255)
    color_row = (b''.join(bytes((gray, gray, gray, 255)) for gray in gray_row)
                 if sampling else b'\xff' * 8 + bytes(8))
    images = [(0, colors[0], 0, 16, bytes(16), color_row)]
    if not sampling:
        source_rows = 1 if depth_rows == 1 else 8
        block_bytes = 4 if depth_bits == 24 else 2
        maximum = (1 << depth_bits) - 1
        base_depth = 0x555555 if depth_bits == 24 else 0x2468
        images.append((4, colors[1], 64 * source_rows, 4 * block_bytes,
                       (maximum,) * 4, (0, 0, maximum, maximum)))
        start, _ = original_gem(initial, colors[1])
        require(all(depth_texture_values(initial.read(start + row * 64, 8 * block_bytes), depth_bits) ==
                    (base_depth,) * 8
                    for row in range(source_rows)),
                'depth mip clear overwrote the original base level')
    allowed = []
    for slot, allocation, offset, row_bytes, clear, expected in images:
        view = f'FRAME_IMAGE_VIEWS{slot}_'
        start, size = original_gem(initial, allocation)
        start += offset
        extent = 64 * (height - 1) + row_bytes
        require(offset + extent <= size and
                tuple(get(view + name) for name in ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'STORE')) ==
                (4, height, 64, 1, 1) and public_multisample_writable(space, writable, get(view + 'BASE'),
                    get(view + 'LIMIT')) == (start, start + extent),
                'wrong depth producer or sampling attachment view')
        for y in range(height):
            row = start + 64 * y
            allowed.append((row, row + row_bytes))
            actual = initial.read(row, row_bytes)
            if slot == 4:
                actual = depth_texture_values(actual, depth_bits)
            require(actual == clear, f'wrong clear in slot {slot}, row {y}: expected {clear!r}, got {actual!r}')
            if returned is not None:
                actual = returned.read(row, row_bytes)
                if slot == 4:
                    actual = depth_texture_values(actual, depth_bits)
                require(actual == expected, f'wrong depth draw slot {slot}, row {y}: '
                        f'expected {expected!r}, got {actual!r}')
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command


def verify_public_multisample_resolve(initial, returned, description, capture_data, observed_profile, source_allocation,
                                      *, stencil=False, center=False, textured=False, polygon_offset=False,
                                      sample_test=None, samples=4, dual_stage=False, dither=None,
                                      owner_profile=SAMPLE_RASTER_MASK_PROFILE, same_rect=False):
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data, observed_profile, 0,
                                                             owner_profile=owner_profile, samples=samples, epoch=2)
    require(description['source'] == source_allocation and get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT') == 3 and
            get('FRAME_IMAGE_PIXELS_COLORS_COLORS0_LOADOP') == 0 and
            all(get(f'FRAME_IMAGE_RESOLVES{i}_ENABLE') == (i == 0) for i in range(6)),
            'GL blit did not resolve the original drawn RGBA8 attachment')
    source, _ = original_gem(initial, description['source'])
    destination, destination_size = original_gem(initial, description['destination'])
    require(all(b <= source or a >= source + description['source']['bytes'] for a, b in writable),
            'original GL multisample resolve input was writable')
    row_bytes = 16 * samples
    destination_view = destination + (0 if same_rect else 68)
    for view, offset, length, write in (('FRAME_IMAGE_VIEWS0_', source, 128 + row_bytes, False),
                                        ('FRAME_IMAGE_RESOLVES0_DESTINATION_', destination_view, 144, True)):
        base, limit = get(view + 'BASE'), get(view + 'LIMIT')
        require(tuple(get(view + name) for name in
                      ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE', 'WRITABLE', 'STORE')) ==
                (4, 3, 64, int(not write), int(write), int(write)) and limit - base == length and
                space.physical(base, length, writable=write) == offset, 'wrong clipped GL resolve image view')
        if write:
            public_multisample_writable(space, writable, base, limit)
    expected_source = (b''.join(dual_stage_sample_row(1, y, samples) for y in range(4)) if dual_stage else
                       public_dither_image(0, dither) if dither is not None else
                       (bytes((255, 0, 0, 255)) * (16 * samples)) if polygon_offset else
                       public_gl_sample_test_image(0, samples, sample_test) if sample_test else
                       b''.join(public_gl_textured_pixel(0, x, y) * samples for y in range(4) for x in range(4))
                       if textured else
                       b''.join(public_center_pixel(0, x, y) * samples for y in range(4) for x in range(4))
                       if center else public_multisample_pixels(bytes(4), bytes((255, 0, 0, 191)), stencil))
    require(all(initial.read(source + y * 64, row_bytes) == expected_source[y * row_bytes:(y + 1) * row_bytes]
                for y in range(4)) and destination_size >= 5 * 64 + 24,
            'GL resolve did not see the original device color samples')
    for row in range(6):
        require(initial.read(destination + row * 64, 24) == bytes((0, 255, 0, 255)) * 6,
                'wrong original GL resolve destination clear')
    directory = public_multisample_writable(space, writable,
        get('FRAME_BINS_BINS_DIRECTORYBASE'), get('FRAME_BINS_BINS_DIRECTORYLIMIT'))
    completion_va = struct.unpack_from('<I', job, 48 * 4)[0]
    completion = public_multisample_writable(space, writable, completion_va, completion_va + 16384)
    pixels = [(destination_view + row * 64, destination_view + row * 64 + 16) for row in range(3)]
    if returned is not None:
        first = 3 if stencil else 1
        for y, (start, end) in enumerate(pixels):
            if polygon_offset:
                expected = bytes((255, 0, 0, 255)) * 4
            elif sample_test or dual_stage or dither is not None:
                row = expected_source[y * row_bytes:(y + 1) * row_bytes]
                expected = b''.join(resolve_rgba8_pixel(row[x:x + 4 * samples], samples)
                                    for x in range(0, row_bytes, 4 * samples))
            else:
                expected = (b''.join(public_gl_textured_pixel(0, x, y) for x in range(4)) if textured else
                            b''.join(public_center_pixel(0, x, y) for x in range(4)) if center else
                            bytes(4 * first) + bytes((128, 0, 0, 96)) * (4 - first))
            require(returned.read(start, end - start) == expected, 'wrong resolved GL colors')
        verify_sample_completion(returned.read(completion[0], 16384),
            {'commandId': command, 'status': 0, 'issuedDraws': 0, 'completedDraws': 0,
             'frame.images.images.tiles': 1, 'frame.images.images.status': 0,
             'frame.images.images.faultValid': 0, 'frame.images.images.resolvedBytes': 48})
        verify_guards(initial, returned, [*pixels, directory, completion])
    return command


def gl_instanced_row():
    return b''.join(bytes((17 + 29 * x, 51 + 11 * x, 31 + 17 * x, 255)) for x in range(4))


def verify_gl_instance_input(initial, space, description, vertex, writable, instancing, *, indirect_draw=False):
    indexed = instancing != 'arrays'
    base_vertex = 0xffffffff if indexed and indirect_draw else 0
    require(vertex('ATTRIBUTESLOTS') == 1 and vertex('INPUT_COUNT') == 6 and
            vertex('INPUT_INSTANCES') == 4 and vertex('INPUT_FIRSTINDEX') == 0 and
            vertex('INPUT_FIRSTVERTEX') == (0 if indexed else 1) and
            vertex('INPUT_INDEXFORMAT') == (2 if indexed else 0) and
            vertex('INPUT_BASEVERTEX') == base_vertex and
            vertex('INPUT_BASEINSTANCE') == vertex('INPUT_RESTART') == 0,
            'original GLES instanced draw changed its vertex range or instance count')
    if not indexed:
        require('indexView' not in description and
                vertex('INPUT_INDICES_BASE') == vertex('INPUT_INDICES_LIMIT') == 0,
                'non-indexed GLES instancing unexpectedly used an index view')
        return None
    view = description['indexView']
    source, allocation_size = original_gem(initial, view['allocation'])
    offset, size = uint(view['offset']), uint(view['bytes'])
    indices = struct.pack('<6H', *(index + indirect_draw for index in (4, 5, 6, 1, 2, 3)))
    base = vertex('INPUT_INDICES_BASE')
    require(size == len(indices) and offset % 2 == 0 and offset + size <= allocation_size and
            (instancing != 'elements' or offset == 4) and
            vertex('INPUT_INDICES_LIMIT') == base + size and space.physical(base, size) == source + offset and
            initial.read(source + offset, size) == indices and
            all(b <= source or a >= source + allocation_size for a, b in writable),
            'GLES indexed instancing changed the 16-bit index bytes, extent, or permissions')
    return source


def verify_gl_vertex_capacity(initial, returned, description, programs, capture_data, observed_profile,
                              *, owner_profile, color_count=1, varying_capacity=False, default_uniform_capacity=False,
                              uniform_block_capacity=False, instancing=None, mixed_framebuffer=False,
                              indirect_draw=False):
    command, registers, writable = capture(capture_data, observed_profile, owner_profile=owner_profile)
    require(registers[0x14c] == registers[0x150], 'GL draw changed its address space')
    space = AddressSpace(initial, description, registers[0x14c])
    job = space.read(registers[0xf4], 512)
    draw_va, draw_count = struct.unpack_from('<2I', job, 16 * 4)
    require(struct.unpack_from('<3I', job) == (0x474e4a02, 512, 2) and draw_count == 1 and
            struct.unpack_from('<3I', job, 24 * 4) == GALLIUM_SAMPLE_IDENTITY, 'wrong GLES draw job')
    frame = space.read(struct.unpack_from('<I', job, 21 * 4)[0], 2048)
    draw = space.read(draw_va, 2048)
    fc = fields(ROOT / 'driver/opengpu_native_layered_abi.h', 'OPENGPU_NATIVE_LAYERED_FRAME_')
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))

    def get(name):
        return field(frame, fc, name)

    def vertex(name):
        return field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    require(struct.unpack_from('<3I', frame) == (0x474e4603, 2048, 3) and
            get('LAYERED_LAYERS') == get('FRAME_BINS_BINS_TILECOUNT') == 1 and
            get('FRAME_IMAGE_PIXELS_COLORS_SAMPLEMODE') == 0, 'wrong GLES single-sample frame')
    if mixed_framebuffer:
        require(color_count == 4 and
                (get('FRAME_BINS_PRODUCER_SCREENWIDTH'), get('FRAME_BINS_PRODUCER_SCREENHEIGHT')) == (4, 4) and
                tuple(field(draw, dc, 'DRAW_VERTEX_VIEWPORT_' + axis)
                      for axis in ('EXTENTX', 'EXTENTY')) == (8, 8),
                'mixed OpenGL attachments did not keep the intersection and the application viewport')
    state = space.read(get('FRAME_STATES_BASE'), 512)
    require(field(state, sc, 'fragment.colorMask') == 15, 'missing private GLES fragment outputs')
    index_source = None
    if instancing:
        require(instancing in ('arrays', 'elements', 'client-elements') and color_count == 1 and
                field(draw, dc, 'DRAW_VERTEX_GEOMETRY_TOPOLOGY') == 4,
                'wrong GLES instancing qualification mode')
        index_source = verify_gl_instance_input(initial, space, description, vertex, writable, instancing,
                                                indirect_draw=indirect_draw)
    else:
        require(vertex('ATTRIBUTESLOTS') == 16 and vertex('INPUT_COUNT') == 3 and
                vertex('INPUT_FIRSTVERTEX') == vertex('INPUT_INDEXFORMAT') == 0, 'wrong direct GLES triangle')
    if default_uniform_capacity or uniform_block_capacity:
        require(color_count == 4 and vertex('UNIFORMS_VERSION') == field(state, sc, 'fragment.uniforms.version') == 1,
                'GL draw did not bind both protected uniform roots')
        roots = (vertex('UNIFORMS_ADDRESS'), field(state, sc, 'fragment.uniforms.address'))
        if uniform_block_capacity:
            verify_gl_uniform_blocks(initial, space, description, programs, roots, writable)
        else:
            verify_gl_default_uniforms(initial, space, description, roots, writable)
    if varying_capacity:
        require(color_count == 4 and vertex('VARYINGSLOTS') == field(state, sc, 'fragment.varyingSlots') == 16 and
                vertex('VARYINGMASK') == (1 << 64) - 1 and
                field(draw, dc, 'DRAW_VERTEX_GEOMETRY_FLATMASK') == 0 and
                field(state, sc, 'fragment.version') == 4 and field(state, sc, 'fragment.centroidMask') == 0,
                'GLES varying draw did not keep all sixteen smooth vectors')
        require(tuple(field(draw, dc, 'DRAW_VERTEX_VIEWPORT_' + name)
                      for name in ('X', 'Y', 'EXTENTX', 'EXTENTY')) == (0, 0, 8, 8),
                'GLES varying draw changed its viewport')

    require(len(programs) == len(description['programs']) == 2, 'missing original GLES programs')
    for code, view, pc in zip(programs, description['programs'],
                              (vertex('SHADERPC'), field(state, sc, 'fragment.shaderPc')), strict=True):
        physical, size = original_gem(initial, view['allocation'])
        offset = uint(view['offset'])
        require(0 < len(code) == view['codeBytes'] <= 2048 and len(code) % 4 == 0 and view['entry'] == 0 and
                offset + len(code) <= size and initial.read(physical + offset, len(code)) == code and
                initial.read(space.physical(pc, len(code), executable=True), len(code)) == code,
                'private RX changed an original GLES shader')

    bindings = description['bindings']
    require(len(bindings) == (1 if instancing else 16), 'missing original GLES attributes')
    physical_bindings = set()
    for i, binding in enumerate(bindings):
        physical, size = original_gem(initial, binding)
        if instancing:
            source = gl_instanced_vertices()
        elif varying_capacity:
            source = struct.pack('<12f', *(value for v in gl_varying_vertices(i) for value in v))
        elif i == 15:
            source = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
        else:
            source = struct.pack('<3f', *((i + 1) / 256,) * 3)
        attr = f'INPUT_ATTRIBUTES{i}_'
        buf = f'INPUT_BINDINGS{i}_'
        base = vertex(buf + 'BASE')
        components = 4 if instancing else len(source) // 12
        require(physical != index_source and physical not in physical_bindings and 64 + len(source) <= size and
                initial.read(physical + 64, len(source)) == source and
                vertex(attr + 'ENABLED') == 1 and vertex(attr + 'BINDINGINDEX') == i and
                vertex(attr + 'COMPONENTS') == components and
                vertex(attr + 'FORMAT') == vertex(attr + 'OFFSET') == vertex(buf + 'DIVISOR') == 0 and
                vertex(buf + 'STRIDE') == components * 4 and vertex(buf + 'LIMIT') == base + len(source) and
                space.physical(base, len(source)) == physical + 64 and
                all(b <= physical or a >= physical + size for a, b in writable),
                f'GLES vertex binding {i} changed its source bytes, range, or permission')
        physical_bindings.add(physical)

    allowed = []

    def writable_view(base, limit):
        size = limit - base
        require(0 < size <= 1 << 24, 'invalid GLES writable view extent')
        physical = space.physical(base, size, writable=True)
        require(any(a <= physical and physical + size <= b for a, b in writable), 'missing captured GLES write authority')
        return physical

    original_colors = description['colors']
    require(color_count in (1, 4) and len(original_colors) == color_count, 'wrong count of original GLES renderbuffers')
    physical_colors = set()
    expected = ((28, 32, 36, 24), (32, 28, 24, 36), (36, 28, 24, 32), (24, 28, 32, 36))
    for slot, components in enumerate(expected):
        color = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        require(get(color + 'ENABLED') == (slot < color_count), f'wrong GLES color enable at slot {slot}')
        if slot >= color_count:
            continue
        require(get(color + 'FORMAT') == 3 and get(color + 'CHANNELMASK') == 15, 'wrong GLES RGBA8 target')
        view = f'FRAME_IMAGE_VIEWS{slot}_'
        base, limit, pitch = get(view + 'BASE'), get(view + 'LIMIT'), get(view + 'ROWPITCH')
        physical = writable_view(base, limit)
        allocation, size = original_gem(initial, original_colors[slot])
        require(physical not in physical_colors and physical not in physical_bindings and physical == allocation and
                pitch >= 16 and 3 * pitch + 16 <= limit - base <= size and
                (get(view + 'IMAGEWIDTH'), get(view + 'IMAGEHEIGHT'), get(view + 'STORE'),
                 get(view + 'WRITABLE')) == (4, 4, 1, 1), f'wrong original GLES renderbuffer view {slot}')
        physical_colors.add(physical)
        if mixed_framebuffer:
            width, height = ((20, 4), (4, 7), (36, 6), (52, 5))[slot]
            expected_pitch = ((4 * width + 63) // 64) * 64
            span = 3 * expected_pitch + 16
            require(pitch == expected_pitch and limit - base == get(f'LAYERED_SOURCEPITCH{slot}') == span and
                    (height - 1) * pitch + 4 * width <= size and get(view + 'READABLE') == 1,
                    f'mixed OpenGL attachment {slot} changed its original layout or intersection extent')
            for row in range(height):
                require(initial.read(physical + row * pitch, 4 * width) == bytes((255, 255, 0, 255)) * width,
                        f'original mixed OpenGL attachment {slot} has an unexpected initialization')
        if uniform_block_capacity:
            pixel = gl_uniform_block_pixel(slot)
        elif default_uniform_capacity:
            pixel = gl_default_uniform_pixel(slot)
        else:
            pixel = bytes(components)
        for row in range(4):
            address = physical + row * pitch
            before = initial.read(address, 16)
            if instancing:
                expected_row = gl_instanced_row()
            elif varying_capacity:
                expected_row = b''.join(gl_varying_pixel(slot, x, row) for x in range(4))
            else:
                expected_row = pixel * 4
            require(all(before[i:i + 4] != expected_row[i:i + 4] for i in range(0, 16, 4)),
                    'initial GLES renderbuffer already contains an expected pixel')
            if returned is not None:
                actual = returned.read(address, 16)
                require(actual == expected_row,
                        f'GLES attachment {slot} differs in row {row}, {actual.hex()} expected {expected_row.hex()}')
            allowed.append((address, address + 16))

    work = [(get(prefix + 'BASE'), get(prefix + 'LIMIT')) for prefix in
            ('FRAME_BINS_PRODUCER_ARENA_', 'FRAME_BINS_BINS_POOL_', *(f'FRAME_SCRATCH{i}_' for i in range(4)))]
    completion_va = struct.unpack_from('<I', job, 48 * 4)[0]
    work.extend(((get('FRAME_BINS_BINS_DIRECTORYBASE'), get('FRAME_BINS_BINS_DIRECTORYLIMIT')),
                 (vertex('SCRATCH_BASE'), vertex('SCRATCH_LIMIT')), (completion_va, completion_va + 16384)))
    for base, limit in work:
        physical = writable_view(base, limit)
        allowed.append((physical, physical + limit - base))
    if returned is not None:
        verify_sample_completion(returned.read(allowed[-1][0], 16384),
            {'commandId': command, 'status': 0, 'issuedDraws': 1, 'completedDraws': 1,
             'frame.draws': 1, 'frame.images.images.tiles': 1, 'frame.images.images.status': 0,
             'frame.images.images.faultValid': 0})
        verify_guards(initial, returned, allowed)
    return command


def verify(initial, returned, description, program_data, capture_data, observed_profile):
    case = description.get('caseId')
    width, height, tiles = sample_frame(case)
    interpolation = case == INTERPOLATION_CASE
    wide_coverage = case == ALPHA_COVERAGE_TILES_CASE
    required_flags(description, dict(schema='opengpu-native-sample-inputs-v1', gpuExecuted=False,
        width=width, height=height, context=7, **{'pass': 8}, generation=9,
        origin='lower-left-half-integer', vertexWords=sample_vertex_words(case), completionBytes=16384))
    samples = uint(description.get('samples'))
    require(samples in ((4,) if wide_coverage else (1, 2, 4)), 'unsupported sample count for this recipe')
    meta, code = program(program_data, case)
    for name in ('fragmentMetadata', 'fragmentWords'):
        require(type(description.get(name)) is list, 'missing original program words')
        for value in description[name]:
            uint(value)
    require(description['fragmentMetadata'] == list(meta) and
            description['fragmentWords'] == list(struct.unpack('<%dI' % meta[14], code)),
            'original program metadata/words changed')
    require(returned is None or initial.ranges == returned.ranges, 'returned memory replaced original physical allocations')
    allocations = sorted((uint(r['first']), uint(r['end'])) for r in description.get('allocations', []))
    require(allocations == [(a, b) for a, b, _ in initial.ranges], 'original allocations differ from live driver')
    command, registers, _ = capture(capture_data, observed_profile, owner_profile=case_owner_profile(case))
    require(registers.get(0xf4) == description.get('jobVA') and
            registers.get(0x14c) == registers.get(0x150), 'capture did not bind the exact job/address space')
    space = AddressSpace(initial, description, registers.get(0x14c, 0))
    from native_sample_owner_recipe import verify as verify_recipe
    verify_recipe(space, description, meta, code)
    job = space.read(uint(description['jobVA']), 512)
    frame_va, draw_va = struct.unpack_from('<I', job, 21 * 4)[0], struct.unpack_from('<I', job, 16 * 4)[0]
    require(struct.unpack_from('<3I', job) == (0x474e4a02, 512, 2) and
            struct.unpack_from('<I', job, 17 * 4)[0] == 1 and
            frame_va == description['frameVA'] and draw_va == description['drawVA'], 'wrong fresh layered job')
    frame, draw = space.read(frame_va, 2048), space.read(draw_va, 2048)
    fc = fields(ROOT / 'driver/opengpu_native_layered_abi.h', 'OPENGPU_NATIVE_LAYERED_FRAME_')
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    get = lambda name: field(frame, fc, name)
    require(struct.unpack_from('<3I', frame) == (0x474e4603, 2048, 3) and
            get('LAYERED_LAYERS') == 1 and get('FRAME_BINS_BINS_RESUME') == 0 and
            get('FRAME_BINS_BINS_TILECOUNT') == tiles and
            get('FRAME_STATES_LIMIT') - get('FRAME_STATES_BASE') == 512,
            'oracle requires the original fresh single-layer frame')
    state_va = get('FRAME_STATES_BASE')
    require(state_va == description['stateVA'], 'original state VA differs')
    state = space.read(state_va, 512)
    sw = struct.unpack('<128I', state)
    require(sw[29] == meta[7] and sw[30:32] == (15, 4) and sw[39] == {1: 0, 2: 1, 4: 2}[samples] and
            sw[54:57] == (description['fragmentPC'], 16, 6) and sw[82:85] == (1, 6, 1),
            'rewritten GFS sample/depth/MRT policy differs')
    rx = space.physical(uint(description['fragmentPC']), len(code), executable=True)
    require(initial.read(rx, len(code)) == code, 'private RX differs from supplied compiled words')
    space.physical(uint(description['vertexPC']), sample_vertex_words(case) * 4, executable=True)
    allowed = []

    def view(va, size, written=None):
        require(0 < size <= 49152, 'unbounded writable recipe view')
        pa = space.physical(va, size, writable=True)
        allowed.append((pa, pa + (size if written is None else written)))
        return pa

    images = description.get('images')
    require(type(images) is list and len(images) == 5 and
            sorted(uint(i.get('slot')) for i in images) == list(range(5)), 'missing original image planes')
    for image in images:
        slot = image['slot']; bpp = 4 if slot == 4 else 16
        row = width * bpp * samples; size = row * height
        required_flags(image, dict(viewBytes=size, rowPitch=row, format=3 if slot == 4 else 35,
            clear=0x3f800000 if slot == 4 else 0x3e800000, sampleMode={1: 0, 2: 1, 4: 2}[samples]))
        name = 'FRAME_IMAGE_VIEWS%d_' % slot
        va = get(name + 'BASE')
        require(va == image['viewVA'] and get(name + 'LIMIT') == va + size and
                get(name + 'IMAGEWIDTH') == width and get(name + 'IMAGEHEIGHT') == height and
                get(name + 'ROWPITCH') == row and get(name + 'STORE') == get(name + 'WRITABLE') == 1,
                'actual image descriptor differs from independent view')
        pa = view(va, size)
        require(pa == uint(image['allocationPhysical']) + uint(image['offset']) and
                (image['allocationPhysical'], image['allocationPhysical'] + image['allocationBytes']) in allocations,
                'image is not its exact original GEM view')
        expected = b''.join(struct.pack('<%df' % (bpp // 4),
                            *(interpolation_value(x, y, slot, sample, samples) if interpolation else
                              sample_value(case, slot, sample, samples)))
                            for y in range(height) for x in range(width) for sample in range(samples))
        require(returned is None or returned.read(pa, size) == expected, 'returned original sample image differs: slot %d' % slot)
    resolved_bytes = 0
    if wide_coverage:
        resolved_bytes = width * height * 16
        resolve = 'FRAME_IMAGE_RESOLVES0_DESTINATION_'
        pa = view(get(resolve + 'BASE'), resolved_bytes)
        if returned is not None:
            colors = [sample_value(case, 0, sample, samples) for sample in range(samples)]
            resolved_pixel = struct.pack('<4f', *(sum(channel) / samples for channel in zip(*colors, strict=True)))
            require(returned.read(pa, resolved_bytes) == resolved_pixel * (width * height),
                    'four-tile alpha-to-coverage resolve differs')
    # Only actual source-owned work areas may change, never whole GEM/PTE/RX
    # allocations by inference. Keep all bytes after the precise prefix guarded.
    for engine in range(4):
        base = get('FRAME_SCRATCH%d_BASE' % engine)
        limit = get('FRAME_SCRATCH%d_LIMIT' % engine)
        require(limit - base == 49152, 'wrong fragment scratch view')
        view(base, 93 * 512)
    vb = field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_SCRATCH_BASE')
    vl = field(draw, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_SCRATCH_LIMIT')
    require(vl - vb == 40960, 'wrong vertex scratch view')
    view(vb, 75 * 512)
    for first_name, last_name, count, written in (
            ('FRAME_BINS_BINS_DIRECTORYBASE', 'FRAME_BINS_BINS_DIRECTORYLIMIT', tiles * 64, tiles * 64),
            ('FRAME_BINS_PRODUCER_ARENA_BASE', 'FRAME_BINS_PRODUCER_ARENA_LIMIT', 4096, 23 * 64)):
        va = get(first_name)
        require(get(last_name) - va == count, 'unexpected original work area capacity')
        view(va, count, written)
    pool = get('FRAME_BINS_BINS_POOL_BASE')
    require(get('FRAME_BINS_BINS_POOL_LIMIT') - pool == tiles * 4096, 'wrong original page pool capacity')
    for tile in range(tiles):
        view(pool + tile * 4096, 4096, 48)
    completion_va = struct.unpack_from('<I', job, 48 * 4)[0]
    completion = description['completionOriginal']
    require(completion_va == description['completionVA'] and completion['viewBytes'] == 16384,
            'completion lease differs')
    pa = view(completion_va, 16384)
    require(pa == uint(completion['allocationPhysical']) + uint(completion['offset']) and
            (completion['allocationPhysical'], completion['allocationPhysical'] + completion['allocationBytes']) in allocations,
            'completion is not its exact original GEM lease')
    if returned is not None:
        from native_sample_gny2_oracle import verify as verify_gny2
        verify_gny2(returned.read(pa, 16384), command, samples, width=width, height=height,
                    tiles=tiles, resolved_bytes=resolved_bytes)
    if returned is None:
        allowed.sort()
        require(all(a[1] <= b[0] for a, b in zip(allowed, allowed[1:])), 'overlapping output/work views')
        return allowed
    verify_guards(initial, returned, allowed)
