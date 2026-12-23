#!/usr/bin/env python3
"""Independent returned-byte oracle for the actual full shared-memory source.

Expected arithmetic follows the original ESSL stores/barriers/peer reads. No
instruction, descriptor, private copy or CPU shader execution is consulted.
"""
import bisect
import mmap
from pathlib import Path
import struct
from compute_owner_cases import (BITFIELD_CASES, BITFIELD_SCHEMA, CARRY_BORROW_SCHEMA, COMPUTE_LOOP_SCHEMAS, FP32_SCHEMA,
    FP32_EDGES_SCHEMA, INTEGER_ABS_SIGN_SCHEMA, INTEGER_MINMAX_SCHEMA,
    HALF_PACKING_SCHEMA, INDEXED_UNIFORM_LOOP_CASE, LOOP_BARRIER_CASE,
    MASKED_STORAGE_LOOP_CASE, NESTED_LOOP_CASE, NORMALIZED_PACKING_FORMATS, NORMALIZED_PACKING_SCHEMA,
    SHARED_BARRIER_MASK_CASE, STORAGE_LOOP_CASE,
    WORKGROUP_BARRIER_CASES)
from compute_owner_protocol import required_flags, strict_json, uint


def verify_continued_memory(previous, upload, before, ptes, satp):
    """Check that the next command extends the retired RAM with new allocations and PTEs."""

    def require(value, message):
        if not value:
            raise ValueError(message)

    require(previous.ranges and upload.ranges and previous.ranges[-1][1] <= upload.ranges[0][0] and
            before.ranges == previous.ranges + upload.ranges and
            all(not ((start | end) & 4095) for start, end, _ in upload.ranges),
            'owner continuation changed physical allocations')
    require(ptes[:8] == b'OGGFPTE1' and len(ptes) > 8 and len(ptes) % 8 == 0,
            'invalid owner continuation PTE packet')
    root = (satp & 0x3fffff) << 12
    leaves = {(word >> 10) << 12 for word, in struct.iter_unpack('<I', previous.read(root, 4096))
              if word & 15 == 1}
    updates = {}
    for address, entry in struct.iter_unpack('<II', ptes[8:]):
        page = address & ~4095
        access = entry & 15
        valid_page = access == 1 if page == root else page in leaves and access in (3, 7, 11)
        require(not address & 3 and not entry & 0x20 and valid_page and
                previous.read(address, 4) == bytes(4),
                'owner continuation changed an existing mapping or targeted a non-PTE word')
        words = updates.setdefault(page, {})
        require(address not in words, 'owner continuation repeated a PTE update')
        words[address] = entry
    for page in previous.pages.keys() | upload.pages.keys() | before.pages.keys() | updates.keys():
        source = previous if page < upload.ranges[0][0] else upload
        expected = bytearray(source.read(page, 4096))
        for address, entry in updates.get(page, {}).items():
            struct.pack_into('<I', expected, address - page, entry)
        require(before.read(page, 4096) == expected, 'owner continuation changed retired RAM or new uploads')


class SparseMemory:
    def __init__(self, path):
        self.file = Path(path).open('rb')
        self.mapping = None
        try:
            self.mapping = mmap.mmap(self.file.fileno(), 0, access=mmap.ACCESS_READ)
            data = self.mapping
            if len(data) < 16 or data[:8] != b'OGMEM001':
                raise ValueError('invalid physical memory header')
            count, pages = struct.unpack_from('<II', data, 8)
            if pages > 1 << 20 or len(data) != 16 + count * 24 + pages * 4104:
                raise ValueError('invalid physical memory length')
            self.ranges, self.starts, self.pages = [], [], {}
            cursor, previous = 16, 0
            for _ in range(count):
                first, end, fill, reserved = struct.unpack_from('<QQII', data, cursor)
                if not previous <= first < end <= 1 << 32 or fill > 255 or reserved:
                    raise ValueError('invalid actual allocation')
                self.ranges.append((first, end, fill)); self.starts.append(first)
                previous, cursor = end, cursor + 24
            previous = -1
            for _ in range(pages):
                first, = struct.unpack_from('<Q', data, cursor)
                index = bisect.bisect_right(self.starts, first) - 1
                if (first & 4095 or not previous < first <= (1 << 32) - 4096 or index < 0 or
                        first + 4096 > self.ranges[index][1]):
                    raise ValueError('invalid actual allocation page')
                self.pages[first] = cursor + 8
                previous, cursor = first, cursor + 4104
        except BaseException:
            self.close()
            raise

    def close(self):
        if self.mapping is not None:
            self.mapping.close()
        self.file.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def read(self, first, count):
        uint(first); uint(count)
        if first + count > 1 << 32:
            raise ValueError('out-of-range physical read')
        result = bytearray()
        while count:
            index = bisect.bisect_right(self.starts, first) - 1
            if index < 0 or first >= self.ranges[index][1]:
                raise ValueError('read outside original physical allocation')
            _, end, fill = self.ranges[index]
            page = first & ~4095
            size = min(count, end - first, page + 4096 - first)
            if page in self.pages:
                offset = self.pages[page] + first - page
                result += self.mapping[offset:offset + size]
            else:
                result += bytes([fill]) * size
            first, count = first + size, count - size
        return bytes(result)


def union_original_memory(previous, upload):
    """Serialize measured prior RAM plus disjoint original CPU uploads.

    This constructs an input baseline, never expected shader output. Both
    sparse sources have already passed SparseMemory's allocation/page checks.
    """
    ranges=sorted([*previous.ranges,*upload.ranges])
    if (not upload.ranges or any(a[1]>b[0] for a,b in zip(ranges,ranges[1:])) or
            previous.pages.keys() & upload.pages.keys()):
        raise ValueError('new original upload aliases retained physical memory')
    pages=sorted([(address,previous) for address in previous.pages]+
                 [(address,upload) for address in upload.pages])
    parts=[struct.pack('<8sII',b'OGMEM001',len(ranges),len(pages))]
    parts.extend(struct.pack('<QQII',begin,end,fill,0) for begin,end,fill in ranges)
    for address,memory in pages:
        parts.extend((struct.pack('<Q',address),memory.read(address,4096)))
    return b''.join(parts)


def union_retained_memory(previous, upload, retained):
    """Prior DUT RAM with retained extents kept and non-retained overlaps replaced.

    Retained physical extents keep measured DUT bytes even when a later Mesa
    launch re-seeds the same PA. Other exact overlaps take the new upload.
    """
    if not upload.ranges or type(retained) is not set or not retained:
        raise ValueError('retained publication upload lacks original extents')
    ranges=[];sources=[]
    covered=set()
    for first,end,fill in upload.ranges:
        if (first|end)&4095:
            raise ValueError('retained publication upload is not page aligned')
        overlap=[r for r in previous.ranges if first<r[1] and r[0]<end]
        if not overlap:
            ranges.append((first,end,fill));sources.append(upload);continue
        if len(overlap)!=1 or overlap[0][0]!=first or overlap[0][1]!=end or overlap[0][2]!=fill:
            raise ValueError('retained publication upload crosses live allocations')
        covered.add((first,end))
        if (first,end) in retained:
            ranges.append(overlap[0]);sources.append(previous)
        else:
            ranges.append((first,end,fill));sources.append(upload)
    for first,end,fill in previous.ranges:
        if (first,end) in covered:
            continue
        if any(first<b and a<end for a,b,_ in ranges):
            raise ValueError('retained publication baseline aliases itself')
        ranges.append((first,end,fill));sources.append(previous)
    order=sorted(range(len(ranges)),key=lambda i:ranges[i][0])
    ranges=[ranges[i] for i in order];sources=[sources[i] for i in order]
    if any(a[1]>b[0] for a,b in zip(ranges,ranges[1:])):
        raise ValueError('retained publication baseline aliases itself')
    pages=[];seen=set()
    for (first,end,_),source in zip(ranges,sources):
        for address in range(first,end,4096):
            if address in source.pages and address not in seen:
                pages.append((address,source));seen.add(address)
    parts=[struct.pack('<8sII',b'OGMEM001',len(ranges),len(pages))]
    parts.extend(struct.pack('<QQII',begin,end,fill,0) for begin,end,fill in ranges)
    for address,memory in pages:
        parts.extend((struct.pack('<Q',address),memory.read(address,4096)))
    return b''.join(parts)


def expected_shared(group, lane, items=128):
    # ESSL: data[id+items*r]=0xa1000000+(group<<16)+id+items*r;
    # after converged barriers each warp reads the peer (id^16) stripe.
    return sum(0xa1000000 + (group << 16) + (lane ^ 16) + items * r
               for r in range(32)) & 0xffffffff


def atomic_step(operation, old):
    """Original ESSL seed/operand/CAS arithmetic, never native-word decoding."""
    mask = 0xffffffff
    signed = old if old < 1 << 31 else old - (1 << 32)
    return (mask if operation == 0 else old - 1 if operation == 1 else
            old ^ mask if operation == 2 else old | mask if operation == 3 else
            old & mask if operation == 4 else min(signed, -1) if operation == 5 else
            max(signed, -1) if operation == 6 else min(old, mask) if operation == 7 else
            max(old, mask) if operation == 8 else mask if old == 0x80000000 else old) & mask


def dynamic_output(initial, returned, description):
    required_flags(description, dict(seed=0x80000000, operand=0xffffffff, compare=0x80000000))
    operation = uint(description.get('operation'))
    signed = description.get('signed')
    if operation > 9 or type(signed) is not bool or (operation in (5, 6) and not signed) or (operation in (7, 8) and signed):
        raise ValueError('invalid original shared atomic overload')
    first, size = uint(description.get('outputPhysical')), uint(description.get('allocationBytes'))
    if first & 4095 or size < 8192 or size & 4095 or (first, first + size) not in [(a, b) for a, b, _ in initial.ranges]:
        raise ValueError('shared atomic output is not its original GEM allocation')
    data = returned.read(first, 8192)
    words = struct.unpack('<2048I', data)
    seed = 0x80000000
    history, current = [], seed
    for _ in range(8):
        history.append(current)
        current = atomic_step(operation, current)
    for group in range(4):
        result = lambda plane, lane: words[group * 512 + plane * 128 + lane]
        for lane in range(128):
            if (result(0, lane) != (seed if not lane & 1 else 0xfeedface) or
                result(2, lane) != (atomic_step(operation, seed) if not lane & 1 else seed) or
                result(3, lane) != (current if lane >= 112 else seed)):
                raise ValueError('conditional old word, inactive lane or final shared value differs')
        for bucket in range(16):
            actual = [result(1, lane) for lane in range(128) if (lane ^ group) & 15 == bucket]
            if sorted(actual) != sorted(history):
                raise ValueError('dynamic shared atomic returned old-value multiset differs')
    # All 2048 words were independently checked above. Their nondeterministic
    # per-bucket return order is allowed only inside this exact output window.
    return first, data


def address_output(initial, returned, description):
    """Nonuniform original ESSL arithmetic, independent of emitted words."""
    kind = description.get('sourceCase')
    if kind not in ('shared-address-add', 'shared-address-cas-match', 'shared-address-cas-miss'):
        raise ValueError('unknown nonuniform shared source')
    required_flags(description, dict(seedBase=0xa1000000, groupShift=16, addend=257,
        replaceValue=0xfedcba98, compareXor=1 if kind.endswith('-miss') else 0))
    first, size = uint(description.get('outputPhysical')), uint(description.get('allocationBytes'))
    if first & 4095 or size < 8192 or size & 4095 or (first, first + size) not in [(a, b) for a, b, _ in initial.ranges]:
        raise ValueError('nonuniform shared output is not its original GEM allocation')
    data = returned.read(first, 8192)
    words = struct.unpack('<2048I', data)
    for group in range(4):
        # ESSL initializes every address to base+(group<<16)+address.
        seed = lambda address: 0xa1000000 + (group << 16) + address
        def history(address, count):
            value = seed(address)
            if kind == 'shared-address-add':
                return [(value + 257 * n) & 0xffffffff for n in range(count + 1)]
            if kind == 'shared-address-cas-match':
                return [value] + [0xfedcba98] * count
            return [value] * (count + 1)
        result = lambda plane, lane: words[group * 512 + plane * 128 + lane]
        for lane in range(128):
            if (result(0, lane) != (seed(lane ^ 16) if not lane & 1 else 0xfeedface) or
                result(2, lane) != history(lane, 1 if not lane & 1 else 0)[-1] or
                result(3, lane) != history(3968 + lane, 8 if lane >= 112 else 0)[-1]):
                raise ValueError('nonuniform conditional old word or final address/group value differs')
        for bucket in range(16):
            # Eight original invocations target this exact address. Their
            # arbitration order is free; moving values to another bucket or
            # workgroup changes its seed and is never accepted.
            actual = [result(1, lane) for lane in range(128) if (lane ^ group) & 15 == bucket]
            if sorted(actual) != sorted(history(4080 + bucket, 8)[:-1]):
                raise ValueError('nonuniform shared atomic lost original target address/group identity')
    return first, data


def allocation_window(memory, value, count, binding):
    if type(value) is not dict or set(value) != {'globalBinding', 'allocationPhysical', 'allocationBytes', 'offset', 'bytes'}:
        raise ValueError('invalid original GEM source/view description')
    required_flags(value, dict(globalBinding=binding, bytes=count))
    physical, size, offset = (uint(value.get(key)) for key in ('allocationPhysical', 'allocationBytes', 'offset'))
    if (physical & 4095 or size & 4095 or offset & 3 or offset > size or count > size - offset or
            (physical, physical + size) not in [(a, b) for a, b, _ in memory.ranges]):
        raise ValueError('view does not match an actual original GEM allocation')
    return physical + offset


def bitfield_results(case, a, b, offset, width):
    if offset > 32 or width > 32 - offset:
        raise ValueError('original bitfield input is outside the ESSL range')
    mask = (1 << width) - 1
    if case == 'bitfield-extract':
        fields = ((a >> offset) & mask, (b >> offset) & mask)
        sign = (1 << width) >> 1
        return (*fields, *(field - (1 << width) if field & sign else field for field in fields))
    if case == 'bitfield-insert':
        field_mask = mask << offset
        first = (a & ~field_mask) | ((b & mask) << offset)
        second = (b & ~field_mask) | ((a & mask) << offset)
        return first, second, first, second
    if case == 'bitfield-reverse-count':
        return int(f'{a:032b}'[::-1], 2), int(f'{b:032b}'[::-1], 2), a.bit_count(), b.bit_count()
    if case == 'bitfield-find-lsb':
        return ((a & -a).bit_length() - 1, (b & -b).bit_length() - 1) * 2
    signed_a = a ^ 0xffffffff if a >= 0x80000000 else a
    signed_b = b ^ 0xffffffff if b >= 0x80000000 else b
    return a.bit_length() - 1, b.bit_length() - 1, signed_a.bit_length() - 1, signed_b.bit_length() - 1


def fp32_fma_bits(a, b, c):
    """One binary32 rounding of a*b+c using integer multiples of 2**-298."""
    sign, infinity, nan = 1 << 31, 0x7f800000, 0x7fc00000
    x, y, z = (word & (sign - 1) for word in (a, b, c))
    product_sign = (a ^ b) & sign
    if max(x, y, z) > infinity:
        return nan
    if infinity in (x, y):
        if not x or not y or (z == infinity and (c & sign) != product_sign):
            return nan
        return product_sign | infinity
    if z == infinity:
        return c

    def units(word):
        # Every finite input is an integer multiple of 2**-149.
        exponent, mantissa = divmod(word & (sign - 1), 1 << 23)
        if exponent:
            mantissa = (mantissa | (1 << 23)) << (exponent - 1)
        return -mantissa if word & sign else mantissa

    total = units(a) * units(b) + (units(c) << 149)
    if not total:
        # Exact cancellation gives +0, except when adding two negative zeros.
        return product_sign & c if not z else 0
    magnitude = abs(total)
    shift = max(149, magnitude.bit_length() - 24)
    rounded, remainder = divmod(magnitude, 1 << shift)
    half = 1 << (shift - 1)
    if remainder > half or (remainder == half and rounded & 1):
        rounded += 1
    # The hidden bit supplies the first exponent step. A carry can cross
    # the subnormal boundary, renormalize a significand or overflow.
    encoded = ((shift - 149) << 23) + rounded
    return (sign if total < 0 else 0) | min(encoded, infinity)


def fp32_edge_results(data):
    one, half, two, neg = 0x3f800000, 0x3f000000, 0x40000000, 1 << 31
    normal, maximum, inf = 1 << 23, 0x7f7fffff, 0x7f800000
    inputs = (
        (one + 1, one - 2, neg | one), (neg | (one + 1), one - 2, one),
        (maximum, two, neg | maximum), (neg | maximum, two, maximum),
        (1, half, 1), (neg | 1, half, neg | 1), (normal, one - 2, 1), (3, half, neg | 1),
        (neg, two, neg), (0, neg | two, 0),
        (inf, 0, one), (neg | inf, one, inf), (neg | one, inf, two), (two, half, neg | inf),
        (inf + 1, two, 0), (one, one, 0xffc12345),
    )
    if tuple(struct.iter_unpack('<3I', data)) != inputs:
        raise ValueError('wrong original FP32 operands')
    expected = bytearray()
    for a, b, c in inputs:
        # Add a zero of the product's sign to preserve a negative zero.
        product = fp32_fma_bits(a, b, (a ^ b) & neg)
        expected.extend(struct.pack('<3I', product, fp32_fma_bits(product, one, c), fp32_fma_bits(a, b, c)))
    return expected


def verify(initial, returned, description):
    if [(a, b) for a, b, _ in initial.ranges] != [(a, b) for a, b, _ in returned.ranges]:
        raise ValueError('DUT memory replaced original physical allocations')
    schema = description.get('schema')
    if schema in (CARRY_BORROW_SCHEMA, INTEGER_MINMAX_SCHEMA, INTEGER_ABS_SIGN_SCHEMA):
        output = allocation_window(initial, description.get('output'), 8192, 0)
        source = allocation_window(initial, description.get('input'), 8192, 1)
        guard = struct.pack('<I', 0xdeadbeef)
        if abs(source - output) < 8192 or initial.read(output, 8192) != guard * 2048:
            raise ValueError('integer vector replay needs a distinct guard-initialized output')
        input_size = 16 * 4 * 4
        records = tuple(struct.iter_unpack('<4I', initial.read(source, input_size)))
        if len(set(records)) != 16 or initial.read(source + input_size, 8192 - input_size) != guard * (2048 - 64):
            raise ValueError('integer vector input records or guards differ')

        def signed_word(word):
            return word if word < 0x80000000 else word - (1 << 32)

        expected = bytearray()
        for ax, ay, bx, by in records:
            if schema == CARRY_BORROW_SCHEMA:
                sums = ax + bx, ay + by
                words = (*(value & 0xffffffff for value in sums), *(value >> 32 for value in sums),
                         (ax - bx) & 0xffffffff, (ay - by) & 0xffffffff, ax < bx, ay < by)
            elif schema == INTEGER_MINMAX_SCHEMA:
                words = (min(ax, bx), min(ay, by), max(ax, bx), max(ay, by),
                         min(ax, bx, key=signed_word), min(ay, by, key=signed_word),
                         max(ax, bx, key=signed_word), max(ay, by, key=signed_word))
            else:
                signed = tuple(signed_word(word) for word in (ax, ay, bx, by))
                magnitude = tuple(min(abs(value), 0x7fffffff) for value in signed)
                signs = tuple(((value > 0) - (value < 0)) & 0xffffffff for value in signed)
                words = magnitude + signs
            expected.extend(struct.pack('<8I', *words))
        verify_byte_changes(initial, returned, [(output, expected)])
        return
    if schema == BITFIELD_SCHEMA:
        case = description.get('sourceCase')
        if case not in BITFIELD_CASES:
            raise ValueError('unknown original bitfield source')
        output = allocation_window(initial, description.get('output'), 8192, 0)
        source = allocation_window(initial, description.get('input'), 8192, 1)
        guard = struct.pack('<I', 0xdeadbeef)
        if abs(source - output) < 8192 or initial.read(output, 8192) != guard * 2048:
            raise ValueError('bitfield replay needs a distinct guard-initialized output')
        input_size = 16 * 4 * 4
        records = tuple(struct.iter_unpack('<4I', initial.read(source, input_size)))
        if len(set(records)) != 16 or initial.read(source + input_size, 8192 - input_size) != guard * (2048 - 64):
            raise ValueError('bitfield input records or guards differ')
        expected = b''.join(struct.pack('<4I', *(value & 0xffffffff for value in bitfield_results(case, *record)))
                            for record in records)
        verify_byte_changes(initial, returned, [(output, expected)])
        return
    if schema == 'opengpu-compute-indirect-draw-args-oracle-v1':
        output = allocation_window(initial, description.get('output'), 8192, 0)
        if description['output']['offset'] != 0 or initial.read(output, 8192) != struct.pack('<I', 0xdeadbeef) * 2048:
            raise ValueError('original indirect command buffer was not guard-initialized')
        arrays = struct.pack('<4I', 6, 4, 1, 0)
        indexed = struct.pack('<IIIiI', 6, 4, 2, -1, 0)
        verify_byte_changes(initial, returned, [(output + 64, arrays), (output + 4092, indexed)])
        return
    if schema == FP32_SCHEMA:
        output = allocation_window(initial, description.get('output'), 8192, 0)
        if description['output']['offset'] != 0 or initial.read(output, 8192) != struct.pack('<I', 0xdeadbeef) * 2048:
            raise ValueError('original FP32 output was not guard-initialized')
        expected = bytearray()
        for lane in range(128):
            x = (lane - 64) / 4
            y = (lane % 8) + 1
            epsilon = y / 8192
            root = 1 << (lane % 4)
            clamped = min(max(-abs(x), -y), -0.25)
            integer = ((int(-abs(x) - 0.25) << 8) & 0xffffff00) | int(min(max(x / 4, 0), 1) * 255)
            predicates = int(x >= y) | (int(x < 0) << 1) | (int(x == 0) << 2) | (int(x != y) << 3)
            expected.extend(struct.pack('<5f2I', x + y, x / y, -epsilon**2, clamped,
                                        root + 1 / root, integer, predicates))
        verify_byte_changes(initial, returned, [(output, expected)])
        return
    if schema == FP32_EDGES_SCHEMA:
        output = allocation_window(initial, description.get('output'), 8192, 0)
        source = allocation_window(initial, description.get('input'), 8192, 1)
        guard = struct.pack('<I', 0xdeadbeef)
        size = 16 * 3 * 4
        if (abs(source - output) < 8192 or initial.read(output, 8192) != guard * 2048 or
                initial.read(source + size, 8192 - size) != guard * (2048 - size // 4)):
            raise ValueError('FP32 edges require distinct original buffers with intact guards')
        verify_byte_changes(initial, returned, [(output, fp32_edge_results(initial.read(source, size)))])
        return
    if schema == HALF_PACKING_SCHEMA:
        output = allocation_window(initial, description.get('output'), 8192, 0)
        source = allocation_window(initial, description.get('input'), 8192, 1)
        guard = struct.pack('<I', 0xdeadbeef)
        if abs(source - output) < 8192 or initial.read(output, 8192) != guard * 2048:
            raise ValueError('half packing needs a distinct guard-initialized output')
        input_size = 16 * 3 * 4
        cases = tuple(struct.iter_unpack('<3I', initial.read(source, input_size)))
        if len(set(cases)) != 16 or initial.read(source + input_size, 8192 - input_size) != guard * (2048 - 48):
            raise ValueError('half packing input cases or guards differ')

        def pack_half(word):
            magnitude = word & 0x7fffffff
            if magnitude > 0x7f800000:
                return ((word >> 16) & 0x8000) | 0x7c00 | max(1, (word >> 13) & 0x3ff)
            value, = struct.unpack('<f', struct.pack('<I', word))
            try:
                return int.from_bytes(struct.pack('<e', value), 'little')
            except OverflowError:
                return ((word >> 16) & 0x8000) | 0x7c00

        def unpack_half(half):
            if (half & 0x7fff) > 0x7c00:
                return struct.pack('<I', ((half & 0x8000) << 16) | 0x7f800000 | ((half & 0x03ff) << 13))
            value, = struct.unpack('<e', struct.pack('<H', half))
            return struct.pack('<f', value)

        expected = b''.join(struct.pack('<HH', pack_half(lo), pack_half(hi)) +
                            unpack_half(pair & 0xffff) + unpack_half(pair >> 16) for lo, hi, pair in cases)
        verify_byte_changes(initial, returned, [(output, expected)])
        return
    if schema == NORMALIZED_PACKING_SCHEMA:
        source_case = description.get('sourceCase')
        if not isinstance(source_case, str) or source_case not in NORMALIZED_PACKING_FORMATS:
            raise ValueError('unknown normalized packing format')
        bits, signed = NORMALIZED_PACKING_FORMATS[source_case]
        output = allocation_window(initial, description.get('output'), 8192, 0)
        source = allocation_window(initial, description.get('input'), 8192, 1)
        guard = struct.pack('<I', 0xdeadbeef)
        if abs(source - output) < 8192 or initial.read(output, 8192) != guard * 2048:
            raise ValueError('normalized packing needs a distinct guard-initialized output')
        input_size = 16 * 5 * 4
        cases = tuple(struct.iter_unpack('<4fI', initial.read(source, input_size)))
        if len(set(cases)) != 16 or initial.read(source + input_size, 8192 - input_size) != guard * (2048 - 80):
            raise ValueError('normalized packing cases or guards differ')

        def fp32(value):
            return struct.unpack('<f', struct.pack('<f', value))[0]

        count = 32 // bits
        mask = (1 << bits) - 1
        sign = 1 << (bits - 1)
        scale = mask >> signed
        reciprocal = fp32(1 / scale)
        expected = bytearray()
        for *values, fields in cases:
            packed = 0
            unpacked = []
            for index, value in enumerate(values[:count]):
                clamped = min(max(value, -1.0 if signed else 0.0), 1.0)
                quantized = round(fp32(clamped * scale))
                packed |= (quantized & mask) << (index * bits)
                field = (fields >> (index * bits)) & mask
                if signed and field >= sign:
                    field -= mask + 1
                unpacked.append(max(-scale, field) * reciprocal)
            expected.extend(struct.pack('<I4f', packed, *unpacked, *([0.0] * (4 - count))))
        verify_byte_changes(initial, returned, [(output, expected)])
        return
    if schema in COMPUTE_LOOP_SCHEMAS.values():
        case = description.get('sourceCase')
        if not isinstance(case, str) or COMPUTE_LOOP_SCHEMAS.get(case) != schema:
            raise ValueError('compute loop source and byte oracle differ')
        workgroup_barrier = case in WORKGROUP_BARRIER_CASES
        required_flags(description, dict(viewBytes=8192, groups=2 if workgroup_barrier else 1,
                                         local=4 if case == LOOP_BARRIER_CASE else 128, guard=0xdeadbeef))
        output = allocation_window(initial, description.get('output'), 8192, 0)
        guard = struct.pack('<I', 0xdeadbeef)
        if initial.read(output, 8192) != guard * 2048:
            raise ValueError('compute loop requires guard-initialized output')
        if workgroup_barrier:
            first_rounds = int(case == 'workgroup-barrier-loop')
            values = (100 + lane + 3 * (first_rounds + group)
                      for group in range(2) for lane in range(128))
            verify_byte_changes(initial, returned, [(output, struct.pack('<256I', *values))])
            return
        if case == LOOP_BARRIER_CASE:
            writes = []
            for step in range(3):
                for lane in range(4):
                    if (step & 1) != (lane & 1):
                        word = lane + step * 16
                        value = step ^ lane
                        writes.extend(((output + 4 * word, struct.pack('<I', value)),
                                       (output + 4 * (word + 4), struct.pack('<I', value + 3))))
            verify_byte_changes(initial, returned, writes)
            return
        if case == SHARED_BARRIER_MASK_CASE:
            writes = []
            for lane in range(128):
                peer = 0xa1000000 + (lane ^ 16)
                word, value = (lane, peer + 1) if lane & 1 else (128 + lane, peer ^ 7)
                writes.extend(((output + 4 * word, struct.pack('<I', value)),
                               (output + 4 * (512 + lane), struct.pack('<I', 0xa1000003 + lane))))
            verify_byte_changes(initial, returned, writes)
            return
        if case == INDEXED_UNIFORM_LOOP_CASE:
            defaults = allocation_window(initial, description.get('defaults'), 4096, 0)
            if defaults < output + 8192 and output < defaults + 4096:
                raise ValueError('indexed uniform loop requires distinct default and output views')
            components = struct.unpack('<1024I', initial.read(defaults, 4096))
            if len(set(components[3::4])) != 256:
                raise ValueError('indexed uniform loop needs distinct array elements')
            values = []
            for lane in range(128):
                value = lane
                for step in range(3):
                    if (step & 1) != (lane & 1):
                        index = (lane + step * 127) & 255
                        value = (value * 3 + components[4 * index + 3]) & 0xffffffff
                values.append(value)
            verify_byte_changes(initial, returned, [(output, struct.pack('<128I', *values))])
            return
        if case in (STORAGE_LOOP_CASE, MASKED_STORAGE_LOOP_CASE):
            source = allocation_window(initial, description.get('input'), 8192, 1)
            if abs(source - output) < 8192:
                raise ValueError('storage loop requires distinct input and output')
            values = struct.unpack('<128I', initial.read(source, 512))
            if len(set(values)) != 128 or initial.read(source + 512, 7680) != guard * 1920:
                raise ValueError('storage loop requires distinct lane inputs and intact input guard')
            if case == MASKED_STORAGE_LOOP_CASE:
                outputs = [(output + 4 * (step * 128 + lane), struct.pack('<I', value ^ step))
                           for step in range(4) for lane, value in enumerate(values)
                           if (step & 1) != (lane & 1)]
                verify_byte_changes(initial, returned, outputs)
                return
            expected = struct.pack('<384I', *(value ^ step for step in range(3) for value in values))
        else:
            if case == 'dynamic-loop':
                defaults = allocation_window(initial, description.get('defaults'), 16, 0)
                if (defaults < output + 8192 and output < defaults + 16 or
                        initial.read(defaults, 16) != struct.pack('<4I', 6, 0, 0, 0)):
                    raise ValueError('dynamic loop did not retain its original default uniform')
            values = []
            for lane in range(128):
                if case == NESTED_LOOP_CASE:
                    terms = (outer + inner for outer in range(3) for inner in range((lane & 3) + 1))
                elif case == 'continue-loop':
                    terms = (step for step in range(6) if (step & 1) != (lane & 1))
                else:
                    terms = range(5 if case == 'constant-loop' else 6 if case == 'dynamic-loop' else (lane & 3))
                value = lane
                for term in terms:
                    value = (value * 3 + term) & 0xffffffff
                values.append(value)
            expected = struct.pack('<128I', *values)
        verify_byte_changes(initial, returned, [(output, expected)])
        return
    counter = description.get('schema') == 'opengpu-compute-counter-oracle-v1'
    p12_counter = description.get('schema') == 'opengpu-compute-p12-counter-oracle-v1'
    p12_shared = description.get('schema') == 'opengpu-compute-p12-shared-oracle-v1'
    p12_texture = description.get('schema') == 'opengpu-compute-p12-texture-oracle-v1'
    mixed = description.get('schema') == 'opengpu-compute-mixed-atomic-oracle-v1'
    image = mixed or description.get('schema') in ('opengpu-compute-image-oracle-v1',
                                                  'opengpu-compute-contended-image-oracle-v1')
    storage_atomic = description.get('schema') == 'opengpu-compute-storage-atomic-oracle-v1'
    storage_publication = description.get('schema') == 'opengpu-compute-storage-publication-oracle-v1'
    image_publication = description.get('schema') == 'opengpu-compute-image-publication-oracle-v1'
    texture_publication = description.get('schema') == 'opengpu-compute-texture-publication-oracle-v1'
    counter_publication = description.get('schema') == 'opengpu-compute-counter-publication-oracle-v1'
    shared_publication = description.get('schema') == 'opengpu-compute-shared-publication-oracle-v1'
    dma_publication = description.get('schema') == 'opengpu-compute-dma-publication-oracle-v1'
    l1_publication = description.get('schema') == 'opengpu-compute-l1-publication-oracle-v1'
    cache_alias = description.get('schema') == 'opengpu-compute-cache-alias-oracle-v1'
    uc_cache_alias = description.get('schema') == 'opengpu-compute-uc-cache-alias-oracle-v1'
    global_atomic = cache_alias or uc_cache_alias or description.get('schema') in ('opengpu-compute-global-atomic-oracle-v1',
                                                               'opengpu-compute-global-cached-atomic-oracle-v1')
    if counter:
        from compute_owner_cases import counter_parameters
        groups=counter_parameters(description.get('sourceCase'))['groups']
    else:groups=1 if p12_counter or p12_shared or p12_texture or storage_publication or image_publication or texture_publication or counter_publication or shared_publication or dma_publication else 2 if image or storage_atomic else 4
    required_flags(description, dict(viewBytes=8192, groups=groups,
        local=(128 if p12_counter or p12_shared or p12_texture else 16 if shared_publication and description.get('role')=='producer' else
               1 if storage_publication or image_publication or texture_publication or counter_publication or shared_publication or dma_publication else 16 if global_atomic or l1_publication else 4 if counter or image or storage_atomic else 128),
        guard=0xdeadbeef))
    if p12_counter:
        from compute_p12_counter_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif p12_shared:
        from compute_p12_shared_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif p12_texture:
        from compute_p12_texture_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif l1_publication:
        from compute_l1_publication_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif uc_cache_alias:
        from compute_uc_cache_alias_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif cache_alias:
        from compute_cache_alias_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif global_atomic:
        from compute_global_atomic_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif counter_publication:
        from compute_counter_publication_source import returned_outputs
    elif shared_publication:
        from compute_shared_publication_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif dma_publication:
        from compute_dma_publication_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif texture_publication:
        from compute_texture_publication_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif image_publication:
        from compute_image_publication_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif storage_publication:
        from compute_storage_publication_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif storage_atomic:
        from compute_storage_atomic_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif mixed:
        from compute_mixed_atomic_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif image:
        from compute_image_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif counter:
        from compute_counter_source import returned_outputs
        outputs = returned_outputs(initial, returned, description)
    elif description.get('schema') == 'opengpu-compute-shared-oracle-v1':
        required_flags(description, dict(seed=0xa1000000))
        first, allocation = uint(description.get('outputPhysical')), uint(description.get('allocationBytes'))
        if first & 4095 or allocation < 8192 or allocation & 4095:
            raise ValueError('output must identify an actual page-rounded original GEM')
        if (first, first + allocation) not in [(a, b) for a, b, _ in initial.ranges]:
            raise ValueError('output does not match the actual original allocation')
        expected = b''.join(struct.pack('<I', expected_shared(group, lane))
                            for group in range(4) for lane in range(128))
        outputs = [(first, expected)]
    elif description.get('schema') == 'opengpu-compute-shared-dynamic-oracle-v1':
        outputs = [dynamic_output(initial, returned, description)]
    elif description.get('schema') == 'opengpu-compute-shared-address-oracle-v1':
        outputs = [address_output(initial, returned, description)]
    elif description.get('schema') == 'opengpu-compute-uniform-oracle-v1':
        defaults = allocation_window(initial, description.get('defaults'), 4096, 0)
        blocks, output_views = description.get('blocks'), description.get('outputs')
        if type(blocks) is not list or len(blocks) != 12 or type(output_views) is not list or len(output_views) != 4:
            raise ValueError('all twelve original UBOs/defaults and four outputs are required')
        sources = [(defaults, defaults + 4096)]
        def word(address):
            return struct.unpack('<I', initial.read(address, 4))[0]
        accumulator = word(defaults + 8) ^ word(defaults + 4092)
        # Original ESSL binding24..35 body order, independent of TGSI/native
        # slot remapping, descriptors, snapshots and instruction words.
        for index, block in enumerate(blocks):
            first = allocation_window(initial, block, 16384, 24 + index)
            sources.append((first, first + 16384))
            accumulator = ((accumulator * 33) ^ word(first) ^ word(first + 16380)) & 0xffffffff
        outputs = []
        for binding, view in enumerate(output_views):
            first = allocation_window(initial, view, 8192, binding)
            sources.append((first, first + 8192))
            outputs.append((first, b''.join(struct.pack('<I', accumulator ^ index ^ (binding * 0x10203))
                                          for index in range(512))))
        # This full-capacity fixture owns distinct original sources and outputs.
        # General alias admission remains the production driver's contract.
        sources.sort()
        if any(a[1] > b[0] for a, b in zip(sources, sources[1:])):
            raise ValueError('full original uniform/output fixture was aliased')
    else:
        raise ValueError('unknown original ESSL byte oracle')
    for first, expected in outputs:
        if not (counter or p12_counter or p12_shared or p12_texture or image or storage_atomic or storage_publication or image_publication or texture_publication or counter_publication or shared_publication or dma_publication or l1_publication or global_atomic) and initial.read(first, 8192) != struct.pack('<I', 0xdeadbeef) * 2048:
            raise ValueError('output was not independently guard-initialized')
    verify_byte_changes(initial, returned, outputs)


def verify_byte_changes(initial, returned, outputs):
    """Guard all physical bytes around semantically proven result words."""
    if [(a, b) for a, b, _ in initial.ranges] != [(a, b) for a, b, _ in returned.ranges]:
        raise ValueError('DUT memory replaced original physical allocations')
    for first, expected in outputs:
        initial.read(first, len(expected))
        if returned.read(first, len(expected)) != expected:
            raise ValueError('returned original ESSL result differs from independent source arithmetic')
    for begin, end, _ in initial.ranges:
        for address in range(begin, end, 4096):
            size = min(4096, end - address)
            before, after = initial.read(address, size), returned.read(address, size)
            # Compare every byte except the precisely expected result words.
            kept = bytearray(b'\x01' * size)
            for first, expected in outputs:
                lo, hi = max(address, first) - address, min(address + size, first + len(expected)) - address
                if lo < hi:
                    kept[lo:hi] = b'\x00' * (hi - lo)
            if any(before[i] != after[i] for i in range(size) if kept[i]):
                raise ValueError('returned source/argument/descriptor/PT/output guard bytes changed')


def main():
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('initial', type=Path)
    parser.add_argument('returned', type=Path)
    parser.add_argument('description', type=Path)
    args = parser.parse_args()
    with SparseMemory(args.initial) as before, SparseMemory(args.returned) as after:
        verify(before, after, strict_json(args.description))
    print('original ESSL returned bytes and all physical guards: PASS')


if __name__ == '__main__':
    main()
