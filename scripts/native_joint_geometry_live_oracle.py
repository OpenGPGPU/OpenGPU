#!/usr/bin/env python3
from dataclasses import dataclass, replace
import struct

from compute_owner_protocol import required_flags, uint
from native_graphics_uniform_oracle import require
from owner_resource_contract import SAMPLE_JOINT_GEOMETRY_WORDS, SAMPLE_JOINT_DITHER_WORDS, SAMPLE_JOINT_BUFFER_WORDS, SAMPLE_JOINT_RESOURCE_WORDS

WORDS = 46
RECORDS = 3
RECOVERY_PER_DOMAIN = 5
RECOVERY_RECORDS = 3 * RECOVERY_PER_DOMAIN
MODES = ('normal', 'write-fault', 'read-fault', 'cancel', 'normal-healthy')
VERTEX_READ_FAULT = 'vertex-read-fault'
FRAGMENT_READ_FAULT = 'fragment-read-fault'
FRAGMENT_FETCH_FAULT = 'fragment-fetch-fault'
READ_FAULT_MODES = ('read-fault', VERTEX_READ_FAULT, FRAGMENT_READ_FAULT, FRAGMENT_FETCH_FAULT)
PATCH_REPLY_FAILURES = {
    'patch-evaluator-fault': (1, 5), 'patch-vertex-fault': (2, 5), 'patch-cancel': (4, 0),
}
GEOMETRY_MODES = (*MODES, VERTEX_READ_FAULT, FRAGMENT_READ_FAULT, FRAGMENT_FETCH_FAULT, *PATCH_REPLY_FAILURES)
FAULT_STATUS = {
    'write-fault': (3, 6), 'read-fault': (1, 5), VERTEX_READ_FAULT: (2, 5), FRAGMENT_READ_FAULT: (3, 6),
    FRAGMENT_FETCH_FAULT: (5, 6), **PATCH_REPLY_FAILURES,
}
IMAGE_BYTES = 1024
WRITE_FAULT_OFFSET = 64
PREFIX_BASE = 0x180
TAIL_BASE = 0x540
GEOMETRY_BASE = 0x560
RESERVED_BASE = 0x5d8
END = 0x5e8
MAGIC = 0x474e5a03
PROFILE = (0x474a5002, 0x8038ff, 0x08100207, 0x8ce58b2c)
PIXEL_MASK_PROFILE = (0x474a5003, 0x8078ff, 0x08100207, 0x8ce58b2c)
FEEDBACK_PROFILE = (0x474a5004, 0x807cff, 0x08100207, 0x8ce58b2c)
CHECKED_TEXTURE_PROFILE = (0x474a5005, 0x80fcff, 0x08100207, 0x8ce58b2c)
SAMPLE_INPUT_PROFILE = (0x474a5006, 0x80ffff, 0x08100207, 0x8ce58b2c)
ADVANCED_BLEND_DISCOVERY = (0x47414201, 8, 8, 0x7fff, 0xf00001ff, 0xf, 7, 0)


def address(word):
    require(0 <= word < WORDS, 'invalid GNZ3 word')
    if word < 12:
        return PREFIX_BASE + 4 * word
    if word < 16:
        return TAIL_BASE + 4 * (word - 12)
    return GEOMETRY_BASE + 4 * (word - 16)


def wide(words, first, count):
    return sum(words[first + index] << (32 * index) for index in range(count))


def record_mode(index, recovery=False):
    require(type(index) is int and 0 <= index < (RECOVERY_RECORDS if recovery else RECORDS),
            'invalid geometry record index')
    return MODES[index % RECOVERY_PER_DOMAIN] if recovery else 'normal'


def completion_status(mode, command):
    require(mode in GEOMETRY_MODES and mode != 'cancel', 'invalid geometry completion mode')
    status, _ = FAULT_STATUS.get(mode, (0, 0))
    return (0x10700 | (status << 11 if status else 1 << 15)) | command


def detail_prefix(mode, context, row):
    require(mode in GEOMETRY_MODES and mode != 'cancel', 'invalid geometry report mode')
    status, stage = FAULT_STATUS.get(mode, (0, 0))
    clear_only = 0x40 if not status and row.get('clearOnly', False) else 0
    flags = 0x80 | clear_only | stage << 3 | status
    retired = 0 if mode in ('read-fault', VERTEX_READ_FAULT, *PATCH_REPLY_FAILURES) else row.get('retiredRanges', 1)
    return (MAGIC, flags, 0, context, row['pass'], row['generation'],
            row.get('capturedEntries', 1), retired)


def decode(words):
    require(type(words) in (list, tuple) and len(words) == WORDS, 'held GNZ3 is incomplete')
    words = tuple(uint(word) for word in words)
    require(words[0] == MAGIC and not words[1] & ~0xff and not words[20] & ~0x3fffffff,
            'GNZ3 magic, flags or padding is invalid')
    for index in (26, 32, 36, 41, 45):
        require(not words[index] & ~1, f'GNZ3 word{index} padding is invalid')
    status, stage = words[1] & 7, words[1] >> 3 & 7
    require(stage != 0 or words[2] == 0, 'GNZ3 fault address has no stage')
    require(stage == 0 or status != 0, 'GNZ3 fault stage has success status')
    geometry_valid = bool(words[1] & 0x80)
    require(status != 0 or geometry_valid, 'GNZ3 success lacks a geometry report')
    received = wide(words, 21, 6)
    dropped = wide(words, 27, 6)
    admitted = wide(words, 33, 4)
    require(received == admitted + dropped, 'GNZ3 received is not admitted plus dropped')
    require(wide(words, 42, 2) == wide(words, 39, 3) & 0xffffffffffffffff,
            'GNZ3 GS sequence low64 mismatch')
    if not geometry_valid:
        require(not any(words[16:]), 'invalid GNZ3 geometry report has nonzero detail')
    return words


@dataclass(frozen=True)
class GeometryProfile:
    words: tuple[tuple[int, int], ...]
    registers: tuple[tuple[int, int], ...]

    @property
    def geometry_version(self):
        # The low byte of the validated GJP discovery word is the ABI version.
        return dict(self.words)[0x600] & 0xff

    @property
    def discovery(self):
        return self.words + self.registers

    def packet(self):
        wire = bytearray(b'OGNP0004')
        for section in (self.words, self.registers):
            wire.extend(struct.pack('<I', len(section)))
            for item in section:
                wire.extend(struct.pack('<II', *item))
        return bytes(wire)


def profile_words(profile, *, pixel_mask=False, feedback=False, full_capacity=False, checked_textures=False,
                  advanced_blend=False, sample_transport=False, joint_sample_inputs=None, ordered_dither=False,
                  fragment_buffers=False, resource_bounds=False):
    required_flags(profile, dict(schema='opengpu-protected-joint-geometry-owner-profile-v1',
                                 resetCount=1, gpuExecution=False))
    sections = []
    discovery_count = 116 if sample_transport else 108 if advanced_blend else 100
    for key, count in (('words', discovery_count), ('registers', 5)):
        rows = profile.get(key)
        require(type(rows) is list and len(rows) == count, 'incomplete joint geometry discovery from DUT')
        require(all(type(row) is dict and set(row) == {'address', 'value'} for row in rows),
                'invalid joint geometry discovery word')
        sections.append(tuple((uint(row['address']), uint(row['value'])) for row in rows))
    words, registers = sections
    values = dict(words + registers)
    require(len(values) == discovery_count + 5 and [item[0] for item in registers] == [0, 0x60, 0x68, 0x320, 0x158],
            'joint geometry discovery aliases or reorders auxiliary words')
    expected = FEEDBACK_PROFILE if feedback else PIXEL_MASK_PROFILE if pixel_mask else PROFILE
    if checked_textures:
        expected = CHECKED_TEXTURE_PROFILE
    sampled_geometry = values.get(0x600) == SAMPLE_INPUT_PROFILE[0]
    require(type(ordered_dither) is bool and (not ordered_dither or sampled_geometry),
            'ordered dither requires joint sample inputs')
    require(type(resource_bounds) is bool and (not resource_bounds or fragment_buffers),
            'resource bounds require fragment buffers')
    require(type(fragment_buffers) is bool and (not fragment_buffers or ordered_dither),
            'fragment buffers require ordered dither and joint sample inputs')
    require(joint_sample_inputs is None or sampled_geometry == joint_sample_inputs,
            'joint sample input discovery differs from the selected RTL')
    if sampled_geometry:
        require(sample_transport, 'joint sample inputs require the shared sample transport')
        expected = SAMPLE_INPUT_PROFILE
    resource_flags = 0x18b67ff if checked_textures else 0x8b67ff
    if advanced_blend:
        resource_flags |= 1 << 15
        expected = (expected[0], expected[1] | 1 << 8, *expected[2:])
        require(words[72:80] == tuple((0x4c0 + 4 * i, word) for i, word in enumerate(ADVANCED_BLEND_DISCOVERY)),
                'DUT discovery lacks the exact GAB1 advanced blend record')
    if sample_transport:
        require(checked_textures and advanced_blend, 'joint sample discovery requires advanced blend and checked geometry')
        resource_flags = 0xfbfe7ff if resource_bounds else 0x1bfe7ff
        expected_sample = (SAMPLE_JOINT_RESOURCE_WORDS if resource_bounds else
                           SAMPLE_JOINT_BUFFER_WORDS if fragment_buffers else
                           SAMPLE_JOINT_DITHER_WORDS if ordered_dither else SAMPLE_JOINT_GEOMETRY_WORDS)
        sample = tuple((word['address'], word['value']) for word in expected_sample)
        require(words == sample + tuple((0x600 + 4 * i, word) for i, word in enumerate(expected)),
                'DUT discovery lacks the exact joint sample profile')
    require(tuple(values.get(0x600 + 4 * index) for index in range(4)) == expected and
            values.get(0x368) == resource_flags and values.get(0x398) in (1024, 131072) and
            values.get(0x160) == 0x474e4305 and
            values.get(0x168) == 0x474e4a02 and values.get(0x17c) == 0x8813db02 and
            tuple(values.get(0x500 + 4 * index) for index in range(8)) ==
            (0x47475301, 8, 0x1f, 0x474e4a02, 0x474e4603, 0x474e5902, 0xff840206, 0x04001000),
            'DUT discovery lacks the exact protected geometry profile')
    if full_capacity:
        require(feedback and values[0x398] == 128 * 1024,
                'full-capacity replay requires GJP4 with 128 KiB L2')
    if feedback or checked_textures:
        require(values[0x60] & (1 << 18) and
                tuple(values.get(0x260 + 4 * index) for index in range(8)) ==
                (0x47464301, 8, 0x1003010c, 0x47544601, 512, 0x04400408, 69, 255),
                'DUT discovery lacks the GTF1 transport or safe reset')
    return GeometryProfile(words, registers)


def original_records(value, initial, *, preflight=False, recovery=False):
    required_flags(value, dict(cpuPreflight=preflight))
    require(set(value) == {'context', 'cpuPreflight', 'records'}, 'invalid synthetic geometry input fields')
    context = uint(value.get('context'))
    rows = value.get('records')
    count = RECOVERY_RECORDS if recovery else RECORDS
    require(context and type(rows) is list and len(rows) == count, 'invalid synthetic geometry record set')
    allocations = set()
    available = {(first, end) for first, end, _ in initial.ranges}
    for index, row in enumerate(rows):
        require(type(row) is dict and set(row) == {'record', 'domain', 'pass', 'generation', 'allocation',
                                                  'allocationBytes', 'imageOffset', 'imageBytes'},
                'invalid synthetic geometry record fields')
        required_flags(row, {'record': index, 'domain': index // RECOVERY_PER_DOMAIN if recovery else index,
                             'pass': 8, 'generation': 9, 'imageOffset': 0, 'imageBytes': IMAGE_BYTES})
        allocation = uint(row['allocation'], 64)
        size = uint(row['allocationBytes'], 64)
        require(allocation and not allocation & 4095 and size and not size & 4095 and
                allocation + size <= 1 << 32 and (allocation, allocation + size) in available and
                allocation not in allocations, 'missing or aliased synthetic image allocation')
        allocations.add(allocation)
        require(initial.read(allocation, size) == b'\xa5' * size,
                'synthetic image allocation changed before execution')
    return context, rows


def owned_writable(rows, row, writable):
    require(type(writable) in (list, tuple), 'invalid synthetic writable ranges')
    intervals = []
    previous = 0
    for item in writable:
        require(type(item) in (list, tuple) and len(item) == 2, 'invalid synthetic writable range')
        first, end = (uint(value, 64) for value in item)
        require(previous <= first < end <= 1 << 32, 'invalid or overlapping synthetic writable range')
        intervals.append((first, end))
        previous = end
    if 'attachmentlessSampleMode' not in row:
        image = row['allocation'] + row['imageOffset']
        require(any(first <= image and image + row['imageBytes'] <= end for first, end in intervals),
                'synthetic command does not own its original image')
    for other in rows:
        if other is row:
            continue
        foreign = other['allocation']
        require(all(end <= foreign or first >= foreign + other['allocationBytes'] for first, end in intervals),
                'synthetic command includes a foreign image allocation')
    return intervals


def verify_guards(before, after, rows, row, writable, *, mode='normal', fault=None):
    require(before.ranges == after.ranges, 'synthetic DUT replaced physical allocations')
    require(mode in GEOMETRY_MODES, 'invalid geometry preservation mode')
    intervals = owned_writable(rows, row, writable)
    attachmentless = 'attachmentlessSampleMode' in row
    require(not attachmentless or mode == 'normal', 'attachmentless guard check requires a normal draw')
    preserved = mode in (*READ_FAULT_MODES, 'write-fault', 'cancel')
    if mode == 'write-fault':
        image = row['allocation'] + row['imageOffset']
        require(type(fault) is tuple and len(fault) == 2 and
                fault[0] == image + WRITE_FAULT_OFFSET and fault[1] and not fault[1] & 63,
                'geometry write fault is not the first actual frame image line')
    else:
        require(fault is None, 'unexpected geometry write fault')
    if preserved:
        image = row['allocation'] + row['imageOffset']
        old_image, new_image = before.read(image, row['imageBytes']), after.read(image, row['imageBytes'])
        if old_image != new_image:
            offset = next(i for i, (left, right) in enumerate(zip(old_image, new_image)) if left != right)
            raise ValueError(f'failed or cancelled geometry record changed its image at {image + offset:#x}')
    require(all(any(first >= start and end <= limit for start, limit, _ in before.ranges)
                for first, end in intervals), 'synthetic writable range escapes an actual allocation')
    for start, limit, _ in before.ranges:
        for chunk in range(start, limit, 4096):
            count = min(4096, limit - chunk)
            old, new = before.read(chunk, count), after.read(chunk, count)
            if old != new:
                for offset, (left, right) in enumerate(zip(old, new)):
                    if left != right:
                        address = chunk + offset
                        require(any(first <= address < end for first, end in intervals),
                                'synthetic DUT changed a read-only byte or guard')
    if attachmentless:
        return
    allocation, size = row['allocation'], row['allocationBytes']
    image = allocation + row['imageOffset']
    image_end = image + row['imageBytes']
    for chunk in range(allocation, allocation + size, 4096):
        count = min(4096, allocation + size - chunk)
        old, new = before.read(chunk, count), after.read(chunk, count)
        low, high = max(chunk, image), min(chunk + count, image_end)
        if low < high:
            require(old[:low - chunk] == new[:low - chunk] and old[high - chunk:] == new[high - chunk:],
                    'synthetic image allocation guard changed')
        else:
            require(old == new, 'synthetic image allocation guard changed')


def cleanup_checked(value, records=RECORDS):
    required_flags(value, dict(phase='cleanup', ownerCleanupObserved=True, contextCleanupObserved=True,
        records=records, resetCount=1, ramReplaced=False, imagesPreserved=True,
        externalDrained=True, sourceQualificationRequired=True, clockQualified=False, fpsQualified=False))
    for key in ('batches', 'pteClears', 'shootdowns'):
        require(uint(value.get(key)) > 0, 'missing synthetic geometry cleanup ' + key)


def receipt_words(value, phase, command, context, row, *, mode='normal', read_fault_line=0):
    write_fault = mode == 'write-fault'
    read_fault = mode in READ_FAULT_MODES
    require(mode in GEOMETRY_MODES and mode != 'cancel', 'invalid geometry receipt mode')
    require(not read_fault or read_fault_line, 'geometry read fault lacks its exact physical line')
    require(read_fault or not read_fault_line, 'unexpected geometry read fault line')
    required_flags(value, dict(phase=phase, record=row['record'], commandId=command,
        completion=completion_status(mode, command), physicalWriteFaults=int(write_fault),
        physicalReadFaults=int(read_fault), physicalReadFaultLine=read_fault_line,
        heldIrq=3, heldIrqAsserted=True, heldCompletionDrained=True,
        readOnlyGuards=True, sourceQualificationRequired=True))
    detail = decode(value.get('gnz3'))
    read = uint(value.get('metadataReadBytes'), 64)
    legacy, status = uint(value.get('heldLegacyStatus')), uint(value.get('heldStatus'))
    require(detail[:8] == detail_prefix(mode, context, row) and
            read and not read & 63 and status & 2 and not status & ~0x23,
            'GNZ3 does not describe the expected joint geometry retirement')
    if mode in ('read-fault', VERTEX_READ_FAULT, *PATCH_REPLY_FAILURES):
        require(not any(detail[8:16]), 'failed geometry published patch or frame output')
    if mode in (FRAGMENT_READ_FAULT, FRAGMENT_FETCH_FAULT):
        require(detail[8:10] == (1, 0) and not any(detail[12:16]),
                'fragment read fault must retire one patch without image stores or resolves')
    if row.get('instanceDivisor'):
        require(wide(detail, 8, 2) == wide(detail, 16, 5) == wide(detail, 33, 4) == 5,
                'instanced geometry must retire five patches and admit five GS outputs')
    if row.get('indexBytes') == 0:
        require(wide(detail, 8, 2) == 1, 'array draw must retire only the complete patch')
    if row.get('ordinaryTwoPatches'):
        patches = 6 if row.get('instancedPatches') else 2
        expected = patches * (1, 1, 2)[row['domain']]
        counters = tuple(wide(detail, start, width) for start, width in ((16, 5), (21, 6), (33, 4)))
        require(wide(detail, 8, 2) == patches and counters == (expected,) * 3,
                'ordinary two-patch draw must retire every patch and GS primitive')
    if (expected := row.get('tessellationPrimitives')) is not None:
        require(wide(detail, 8, 2) == 1, 'configured tessellation must retire one patch')
        counters = tuple(wide(detail, start, width) for start, width in ((16, 5), (21, 6), (33, 4)))
        published = expected + row.get('tessellationClipped', 0)
        require(counters == (published, expected, expected),
                f'expected {published} GS primitives ({expected} after clipping), '
                f'published/received/admitted {counters}')
    return struct.pack('<3I46IQ4I', row['record'], command, value['completion'], *detail,
                       read, legacy, status, 3, 1)


def retired_receipt(value, held, command, context, row, *, mode='normal', read_fault_line=0,
                    companion_pending=False):
    status = 0x21 if companion_pending else 1
    required_flags(value, dict(ownerReplay=True, retiredStatus=status, retiredIrq=1,
        retiredIrqAsserted=False, externalDrained=not companion_pending, resets=1, resetsBetweenRecords=False,
        independentImagesRequired=True, clockQualified=False, fpsQualified=False))
    payload = receipt_words(value, 'retired', command, context, row, mode=mode,
                            read_fault_line=read_fault_line)
    require(payload == held, 'retired DUT receipt changed held GNZ3 ownership or counters')
    require(uint(value.get('serviceCycles'), 64) > 0 and
            (mode in (*READ_FAULT_MODES, 'write-fault', *PATCH_REPLY_FAILURES) or
             uint(value.get('writeBusBytes'), 64) > 0),
            'no observed service or required writes for the geometry record')
    return b'OGJR0001' + payload + struct.pack('<4I', status, 1, 0, int(not companion_pending))


def reset_receipt(value, phase, command, record, read_line, satp, previous=None, *, pair=None):
    require((phase == 'held') == (previous is None), 'geometry reset phase lacks its preceding receipt')
    required_flags(value, dict(phase=phase, record=record, commandId=command, legacyStatus=0,
                               satp=satp, externalDrained=phase != 'held', physicalReadLine=read_line))
    status, irq = uint(value.get('status')), uint(value.get('irq'))
    pin = value.get('irqAsserted')
    holds = uint(value.get('heldReadCycles'), 64)
    reset_holds = uint(value.get('resetHeldReadCycles'), 64)
    cycles = uint(value.get('serviceCycles'), 64)
    require(type(pin) is bool and pin == bool(irq & 2) and holds and cycles,
            'missing original held AXI response')
    if phase == 'held':
        require(status in (0x20, 0x21) and irq in (1, 3) and reset_holds == 0,
                'selected GS read is outside an active geometry command')
        magic = b'OGJCH001'
    elif phase == 'ack':
        require(status == 1 and irq == 3 and reset_holds >= 32 and
                holds >= previous['heldReadCycles'] + reset_holds,
                'geometry reset released the held response before the reset drain')
        magic = b'OGJCA001'
    else:
        require(phase == 'retired' and status == irq == 1 and
                holds == previous['heldReadCycles'] and
                reset_holds == previous['resetHeldReadCycles'],
                'geometry reset IRQ retirement changed the drain')
        magic = b'OGJCV001'
    if previous:
        require(cycles > previous['serviceCycles'], 'geometry reset receipt did not advance')
    if pair:
        require(pair.geometry_first and not pair.companion_fault and read_line != pair.companion_line,
                'paired cancellation requires separate geometry and healthy compute responses')
        required_flags(value, dict(companionCommandId=pair.command, companionReadLine=pair.companion_line))
        companion_held = uint(value.get('companionHeldReadCycles'), 64)
        companion_alone = uint(value.get('companionOnlyResetCycles'), 64)
        require(companion_held > 0, 'compute must own an actual held response during geometry cancellation')
        if phase == 'held':
            require(companion_alone == 0, 'compute-only reset hold preceded cancellation')
        elif phase == 'ack':
            require(companion_alone >= pair.hold_cycles and
                    companion_held >= previous['companionHeldReadCycles'] + reset_holds + companion_alone,
                    'joint reset acknowledged before its remaining compute response drained')
        else:
            require(companion_held == previous['companionHeldReadCycles'] and
                    companion_alone == previous['companionOnlyResetCycles'],
                    'joint reset IRQ retirement changed the compute drain')
    return magic + struct.pack('<7I', record, command, 0, status, irq, int(pin),
                               int(value['externalDrained']))


def physical(memory, satp, va, count, permission):
    uint(va)
    uint(count, 64)
    require(count and va + count <= 1 << 32 and satp >> 31 == 1 and satp >> 22 & 0x1ff,
            'invalid protected Sv32 interval')
    root = (satp & 0x3fffff) << 12
    start = va & ~4095
    first = None
    for address in range(start, va + count, 4096):
        table, = struct.unpack('<I', memory.read(root + 4 * (address >> 22), 4))
        require(table & 15 == 1, f'missing protected Sv32 upper PTE: {table:#x}')
        leaf, = struct.unpack('<I', memory.read(((table >> 10) << 12) +
                                                4 * (address >> 12 & 1023), 4))
        require(leaf & 15 == permission, f'protected Sv32 leaf has the wrong permissions: {leaf:#x}')
        page = (leaf >> 10) << 12
        if first is None:
            first = page + (va & 4095)
        require(page == (first & ~4095) + address - start,
                'noncontiguous original view')
    memory.read(first, count)
    return first


def geometry_read_line(memory, regs, row):
    satp, root = regs[0x14c], regs[0xf4]
    require(satp == regs[0x150] and not root & 4095,
            'geometry read selection lost its shared Sv32 context or root')

    def words(va, count):
        data = memory.read(physical(memory, satp, va, count * 4, 3), count * 4)
        return struct.unpack('<' + 'I' * count, data)

    owner = words(root, 128)
    require(owner[0] == 0x474e5107 + row['domain'] and owner[36] == 1 and owner[37] and
            not owner[37] & 63 and owner[40:43] == (1, 1024, 1088),
            'geometry root lacks its exact GGA1 layout')
    table = words(owner[37], 16)
    require(table[:8] == (0x47474101, 1088, 1, 1024, 1, regs[0x108], row['pass'], row['generation']),
            f'geometry root points to the wrong GGA1 header: {table[:8]}')
    entry = words(owner[37] + 64, 256)
    require(entry[:8] == (0, 0, row['domain'], 0, regs[0x108], row['pass'], row['generation'], 3),
            'geometry GGA1 entry changed its identity or GS command')
    gng = words(entry[12], 32)
    require(gng[:6] == (0x474e4701, 1024, 1, regs[0x108], row['pass'], row['generation']) and
            gng[16] and not gng[16] & 3, 'geometry entry points to the wrong GNG1 program')
    line = gng[16] & ~63
    return physical(memory, satp, line, 64, 11)


def capture(data, discovery, context, row, *, recovery=False, mode=None):
    if mode is None:
        mode = record_mode(row['record'], recovery)
    require(mode in GEOMETRY_MODES, 'invalid protected geometry capture mode')
    magic = {'normal': b'OGCAP007', 'write-fault': b'OGCAP008', 'cancel': b'OGCAP009',
             'normal-healthy': b'OGCAP007', 'read-fault': b'OGCAP010',
             VERTEX_READ_FAULT: b'OGCAP012', FRAGMENT_READ_FAULT: b'OGCAP011',
             FRAGMENT_FETCH_FAULT: b'OGCAP018', **dict.fromkeys(PATCH_REPLY_FAILURES, b'OGCAP007')}[mode]
    require(data[:8] == magic, 'wrong protected joint geometry capture format')
    cursor = 8

    def take(fmt):
        nonlocal cursor
        length = struct.calcsize('<' + fmt)
        require(cursor + length <= len(data), 'truncated protected joint geometry capture')
        result = struct.unpack_from('<' + fmt, data, cursor)
        cursor += length
        return result

    def section(fmt, maximum):
        count, = take('I')
        require(count <= maximum, 'oversize protected joint geometry capture section')
        return [take(fmt) for _ in range(count)]

    fault = take('QI') if mode == 'write-fault' else None
    budget, hold, command = take('QII')
    require(0 < budget <= 1000000000 and 8 <= hold <= 4096 and command < 256,
            'invalid protected geometry execution bounds')
    require(section('II', 256) == list(discovery),
            'protected geometry capture did not use the probed DUT discovery')
    writable = section('QQ', 4096)
    trace = section('IIII', 65536)
    checks = section('III', 256)
    require(not section('II', 256) and cursor == len(data) and
            len(checks) == (0 if mode == 'cancel' else 47),
            'invalid protected geometry completion witnesses')
    end = 0
    for first, last in writable:
        require(end <= first < last <= 1 << 32, 'invalid protected geometry writable interval')
        end = last
    if fault:
        image = row['allocation'] + row['imageOffset'] + WRITE_FAULT_OFFSET
        require(fault[0] == image and fault[1] and not fault[1] & 63,
                'geometry write fault is outside the first original frame image line')
    regs = {item[1]: item[2] for item in trace if item[0] == 1}
    require(regs.get(0xc4) == command and regs.get(0xc8) == 15 and regs.get(0xfc) == 512 and
            regs.get(0x108) == context and regs.get(0x10c) == row['pass'] and
            regs.get(0x110) == row['generation'] and
            regs.get(0x100, 0) == 0x474a0200 | (row['domain'] << 1) and
            regs.get(0x14c, 0) >> 31 == 1 and regs.get(0x14c, 0) >> 22 & 0x1ff and
            regs.get(0x14c) == regs.get(0x150) and regs.get(0xf4, 0) and
            not regs.get(0xf4, 0) & 4095 and trace[-1:] == [(1, 0x11c, 1, 0)],
            f'protected geometry MMIO command changed its original identity, domain or Sv32 context: '
            f'command={command} context={context} row={row} regs={regs} tail={trace[-1:]}')
    if mode != 'cancel':
        prefix = detail_prefix(mode, context, row)
        expected = [(0x124, 0xffffffff, completion_status(mode, command))]
        expected += [(address(index), 0xffffffff if index < 8 else 0,
                      prefix[index] if index < 8 else 0) for index in range(WORDS)]
        require(checks == expected,
                'protected geometry capture lost the exact GNZ3 address map, completion or report kind')
    return command, regs, writable, fault


PATCH_REPLY_SOURCES = {'input-write': 1, 'evaluation-read': 2}
PATCH_REPLY_RECOVERY = {'cancel': 4, 'reject': 8, 'reject-during-cancel': 12}


def patch_failure_mode(source, recovery):
    if recovery in ('cancel', 'reject-during-cancel'):
        return 'patch-cancel'
    return 'patch-vertex-fault' if source == 'input-write' else 'patch-evaluator-fault'


@dataclass(frozen=True)
class GeometryPair:
    record: int
    command: int
    satp: int
    hold_first: int
    hold_end: int
    hold_cycles: int
    companion_line: int
    hold_channel: str = 'write'
    companion_fault: bool = False
    geometry_first: bool = False
    patch_reply: str | None = None
    patch_recovery: str | None = None

    def with_read_hold(self, line, writable, *, companion_fault=False):
        require(0 < line <= (1 << 32) - 64 and not line & 63 and
                line != self.companion_line and
                all((line + 64 <= first or end <= line) and
                    (self.companion_line + 64 <= first or end <= self.companion_line)
                    for first, end in writable),
                'paired geometry read must be an aligned read-only line separate from the companion')
        return replace(self, hold_first=line, hold_end=line + 64, hold_channel='read',
                       companion_fault=companion_fault)

    def with_companion_hold(self, writable, *, companion_fault=False, patch_reply=None, patch_recovery=None,
                            patch_compute_first=False):
        line = self.companion_line
        require(0 < line <= (1 << 32) - 64 and not line & 63 and
                all(line + 64 <= first or end <= line for first, end in writable),
                'held companion read requires its independent read-only physical line')
        require(patch_reply is None or (patch_reply in PATCH_REPLY_SOURCES and not companion_fault),
                'patch reply hold requires a known source and a healthy companion')
        require(patch_recovery is None or (patch_reply and patch_recovery in PATCH_REPLY_RECOVERY and
                (patch_recovery != 'reject-during-cancel' or patch_reply == 'evaluation-read')),
                'patch reply recovery requires a held patch response')
        require(not patch_compute_first or patch_reply, 'compute-first retirement requires a held patch response')
        return replace(self, geometry_first=not patch_compute_first, companion_fault=companion_fault,
                       patch_reply=patch_reply, patch_recovery=patch_recovery)

    def plan(self):
        if self.patch_reply:
            control = PATCH_REPLY_SOURCES[self.patch_reply] | PATCH_REPLY_RECOVERY.get(self.patch_recovery, 0)
            if not self.geometry_first:
                control |= 16
            return struct.pack('<8sIQ', b'OGJPG003', control, self.companion_line)
        if self.geometry_first:
            magic = b'OGJPG002' if self.companion_fault else b'OGJPG001'
            return struct.pack('<8sQ', magic, self.companion_line)
        if self.hold_channel == 'read':
            magic = b'OGJPF001' if self.companion_fault else b'OGJPR002'
            return struct.pack('<8s3Q', magic, self.hold_first, self.hold_end, self.companion_line)
        return struct.pack('<8s2Q', b'OGJPP001', self.hold_first, self.hold_end)

    def check_companion_hold(self, receipt, *, since=0):
        required_flags(receipt, {'companionReadLine': self.companion_line})
        cycles = uint(receipt.get('companionHeldReadCycles'), 64)
        require(cycles > self.hold_cycles and cycles >= since,
                'companion read was not continuously held for the required interval')
        return cycles

    def held_response(self, held, *, geometry_hold_cycles=0):
        # Kernel execution failed is status 1 with the success bit clear.
        completion = ((1 << 11) if self.companion_fault else (1 << 15)) | self.command
        required_flags(held, dict(record=self.record, commandId=self.command,
            completion=completion, legacyStatus=0, irq=3, irqAsserted=True, bytes=0, satp=self.satp))
        status = uint(held.get('status'))
        if self.geometry_first:
            required_flags(held, {'geometryRetired': True})
            require(geometry_hold_cycles > self.hold_cycles,
                    'companion completed without an earlier held-read geometry retirement')
            self.check_companion_hold(held, since=geometry_hold_cycles)
            require(status in (0x22, 0x23), 'invalid compute completion status after geometry')
        elif self.patch_reply:
            required_flags(held, {'geometryPatchSource': self.patch_reply, 'companionReadFaults': 0,
                                  'geometryPatchStatus': int(self.patch_recovery in ('reject', 'reject-during-cancel'))})
            if self.patch_reply == 'input-write':
                required_flags(held, {'patchInputSealed': False})
            self.check_companion_hold(held)
            require(status in (0x22, 0x23) and uint(held.get('heldPatchCycles'), 64) > self.hold_cycles,
                    'compute did not finish with a live geometry patch response')
        else:
            channel = self.hold_channel.capitalize()
            required_flags(held, {f'geometry{channel}First': self.hold_first, f'geometry{channel}End': self.hold_end})
            require(status in (0x22, 0x23) and uint(held.get(f'held{channel}Cycles'), 64) > self.hold_cycles,
                    f'companion did not finish with a live geometry {self.hold_channel} response')
            if self.hold_channel == 'read':
                required_flags(held, {'companionReadLine': self.companion_line})
                require(uint(held.get('companionHeldReadCycles'), 64) > 0,
                        'companion argument response was never held')
        if self.geometry_first or self.hold_channel == 'read':
            require(uint(held.get('companionReadFaults', 0)) == int(self.companion_fault),
                    'unexpected physical fault count for the companion argument')
        require(uint(held.get('readBusBytes'), 64) > 0, 'companion completion lacks actual read traffic')
        magic = b'OGJPH002' if self.companion_fault else b'OGJPH001'
        return magic + struct.pack('<6IQ', self.record, completion, 0, status, 3, 1, 0)

    def check_retired(self, retired):
        required_flags(retired, dict(record=self.record, commandId=self.command, satp=self.satp,
                                    status=1 if self.geometry_first else 0x21, irq=1,
                                    geometryPending=not self.geometry_first))


def paired_capture(data, discovery, context, row, memory, *, mode='normal'):
    formats = {
        'normal': (b'OGCAP013', b'OGCAP007'),
        'normal-healthy': (b'OGCAP013', b'OGCAP007'),
        'read-fault': (b'OGCAP014', b'OGCAP010'),
        VERTEX_READ_FAULT: (b'OGCAP015', b'OGCAP012'),
        'cancel': (b'OGCAP016', b'OGCAP009'),
        **dict.fromkeys(PATCH_REPLY_FAILURES, (b'OGCAP017', b'OGCAP007')),
    }
    require(mode in formats and len(data) >= 16 and data[:8] == formats[mode][0],
            'original paired replay requires the paired capture wire')
    offset = 8
    if mode in PATCH_REPLY_FAILURES:
        require(len(data) >= 20 and struct.unpack_from('<I', data, offset)[0] == PATCH_REPLY_FAILURES[mode][0],
                'paired patch capture changed its expected completion status')
        offset += 4
    companion, count = struct.unpack_from('<2I', data, offset)
    start = offset + 8
    end = start + count * 16
    require(count == 24 and companion < 256 and end + 16 <= len(data),
            'paired kernel enqueue is incomplete')
    actions = list(struct.iter_unpack('<4I', data[start:end]))
    pc, args = actions[3][2], actions[4][2]
    writes = [(0xc4, companion), (0xc8, 0), (0xcc, pc), (0xd0, args)]
    writes.extend((address, 1) for address in range(0xd4, 0xec, 4))
    writes.extend((address, 0) for address in (0xec, 0x114, 0x118, *range(0xf4, 0x114, 4), 0x148))
    writes.append((0x11c, 1))
    require(actions == [(2, 0x120, 0x21, 0x3f)] + [(1, address, value, 0) for address, value in writes],
            'paired kernel cannot change the geometry VM or its one-work-item launch')
    geometry = capture(formats[mode][1] + data[end:], discovery, context, row, mode=mode)
    command, regs, writable, _ = geometry
    require(companion != command, 'paired kernel reused the geometry command tag')
    require(pc and args and not (pc | args) & 4095 and pc != args,
            'paired kernel must have separate code and argument pages')
    code_pa = physical(memory, regs[0x14c], pc, 8, 11)
    args_pa = physical(memory, regs[0x14c], args, 4, 3)
    require(code_pa != args_pa and memory.read(code_pa, 8) == struct.pack('<2I', 0x0000a103, 0x30500073) and
            memory.read(args_pa, 4) == struct.pack('<I', 0x47504301),
            'paired kernel differs from the published read-only companion')
    first = row['allocation'] + row['imageOffset']
    last = first + row['imageBytes']
    require(not (first | last) & 63 and any(lo <= first < last <= hi for lo, hi in writable),
            'paired test must hold the original first MRT write response')
    hold_cycles, = struct.unpack_from('<I', data, end + 8)
    return geometry, GeometryPair(row['record'], companion, regs[0x14c], first, last, hold_cycles, args_pa)
