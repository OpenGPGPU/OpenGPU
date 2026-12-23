"""Original checked compute gather bindings and independent returned bytes."""
import math
import struct

from compute_atomic_order import linearization
from compute_counter_source import translate
from compute_indirect_oracle import capture as compute_capture, executable_physical, executable_walk
from compute_owner_cases import (BUFFER_TEXTURE_RANGE_CASE, CHECKED_GATHER_ATTACHMENT_CASES, CHECKED_GATHER_CASE, CHECKED_GATHER_CASES,
    CHECKED_GATHER_CUBE_CASE, CHECKED_GATHER_INTERLEAVED_CASE, CHECKED_GATHER_MSAA_CASES,
    CHECKED_GATHER_STENCIL_CASE)
from compute_owner_oracle import allocation_window, expected_shared, verify_byte_changes
from compute_owner_protocol import required_flags, uint

SCHEMA = 'opengpu-compute-checked-gather-oracle-v1'
GUARD = struct.pack('<I', 0xdeadbeef)
BUFFER_RANGE_TEXELS = 65536
BUFFER_RANGE_STRIDE = 12
BUFFER_RANGE_BYTES = BUFFER_RANGE_TEXELS * BUFFER_RANGE_STRIDE
BUFFER_RANGE_STEP = BUFFER_RANGE_BYTES + 4096
BUFFER_RANGE_INDICES = (0, 1, 32768, BUFFER_RANGE_TEXELS - 1)
BUFFER_VIEW_OFFSETS = (4092, 4092 + BUFFER_RANGE_STEP, 64, 4092 + 2 * BUFFER_RANGE_STEP)
BUFFER_VIEW_BYTES = (BUFFER_RANGE_BYTES, BUFFER_RANGE_BYTES, BUFFER_RANGE_STRIDE, BUFFER_RANGE_BYTES)
BUFFER_BINDING_BYTES = BUFFER_VIEW_OFFSETS[-1] + BUFFER_RANGE_BYTES + 64


def require(value, error):
    if not value:
        raise ValueError(error)


def buffer_range_texel(unit, lane):
    components = range(3 * lane, 3 * lane + 3)
    if unit == 0:
        return tuple((0x3f800000 + (item << 20)) | ((item & 1) << 31) for item in components)
    if unit == 1:
        return tuple((-100 - item) & 0xffffffff for item in components)
    return tuple(0x89abcdef + item for item in components)


def buffer_range_views(memory, description):
    storage_bytes = 320
    buffers, textures = description['buffers'], description['textures']
    require(len(buffers) == 2 and len(textures) == 4, 'the buffer shader needs two SSBOs and four views')
    allocation = textures[0]['allocationPhysical']
    require(all(view['allocationPhysical'] == allocation for view in textures) and
            len({allocation, *(view['allocationPhysical'] for view in buffers)}) == 3,
            'the four ranges must alias one original buffer separate from the SSBOs')
    require(tuple(view['offset'] for view in textures) == BUFFER_VIEW_OFFSETS,
            'the buffer views lost their distinct nonzero origins')
    params, output = (allocation_window(memory, view, storage_bytes, i) for i, view in enumerate(buffers))
    sources = [allocation_window(memory, view, size, unit + 3)
               for unit, (view, size) in enumerate(zip(textures, BUFFER_VIEW_BYTES, strict=True))]
    input_bytes = struct.pack('<5I', 1, *BUFFER_RANGE_INDICES)
    require(memory.read(params, storage_bytes) == input_bytes + GUARD * (storage_bytes // 4 - 5) and
            memory.read(output, storage_bytes) == GUARD * (storage_bytes // 4), 'buffer SSBO guards differ')
    require(memory.read(sources[2], BUFFER_RANGE_STRIDE) == b'\xa5' * BUFFER_RANGE_STRIDE,
            'the unselected unsigned view lost its decoy bytes')
    for unit in (0, 1, 3):
        for lane, index in enumerate(BUFFER_RANGE_INDICES):
            require(memory.read(sources[unit] + BUFFER_RANGE_STRIDE * index, BUFFER_RANGE_STRIDE) ==
                    struct.pack('<3I', *buffer_range_texel(unit, lane)), 'the original RGB32 texel differs')
    return (params, output), sources, storage_bytes


def views(memory, description):
    required_flags(description, dict(schema=SCHEMA))
    case = description.get('sourceCase')
    require(case in CHECKED_GATHER_CASES, 'unknown gather source case')
    if case == BUFFER_TEXTURE_RANGE_CASE:
        return buffer_range_views(memory, description)
    multisample = case in CHECKED_GATHER_MSAA_CASES
    interleaved = case == CHECKED_GATHER_INTERLEAVED_CASE
    stencil_array = case == CHECKED_GATHER_STENCIL_CASE
    offset = 1 if case == CHECKED_GATHER_CASE else 2
    storage_bytes = 128 if multisample else 64
    layer_pitch = 128 if interleaved else 256
    sizes = (128, 128, 32, 2 * layer_pitch, 512) if multisample else (128, 128, 32)
    if case == CHECKED_GATHER_CUBE_CASE:
        sizes += (2628,)
    if stencil_array:
        sizes += (200, 200)
    buffers, textures = description.get('buffers'), description.get('textures')
    require(type(buffers) is list and len(buffers) == 2 and type(textures) is list and len(textures) == len(sizes),
            'gather needs the original SSBOs and texture views')
    require(len({view['allocationPhysical'] for view in (*buffers, *textures)}) == 2 + len(sizes) - stencil_array,
            'gather changed the distinct original GEMs')
    params, output = (allocation_window(memory, view, storage_bytes, i) for i, view in enumerate(buffers))
    sources = [allocation_window(memory, view, size, i + 3)
               for i, (view, size) in enumerate(zip(textures, sizes, strict=True))]
    require(memory.read(params, storage_bytes) == struct.pack('<3i', 1, offset, 0) + GUARD * (storage_bytes // 4 - 3) and
            memory.read(output, storage_bytes) == GUARD * (storage_bytes // 4), 'gather input or output guards differ')
    for unit, source in enumerate(sources[:2]):
        for y in range(2):
            expected = b''.join(bytes((0xa5, 16 + 40 * unit + 7 * y + 3 * x, 0xa5, 0xa5)) for x in range(2))
            require(memory.read(source + y * 64, 8) == expected, 'original gather texels differ')
    if case == CHECKED_GATHER_CASE:
        require(textures[2]['offset'] == (4 << 20) + 4092,
                'buffer view no longer crosses a page beyond the first 4 MiB')
    require(memory.read(sources[2], 4) == struct.pack('<I', 0x13579bdf), 'original buffer texel differs')
    if case == CHECKED_GATHER_CUBE_CASE:
        cube = sources[3]
        require(textures[3]['offset'] == 768 and
                memory.read(cube, 8) == b'\xff\x00\x00\xff' * 2 and
                memory.read(cube + 64, 8) == b'\xff\x00\x00\xff' * 2 and
                memory.read(cube + 2368, 4) == b'\x00\xff\x00\xff',
                'the original cube faces or nonzero mip differ')
    if stencil_array:
        require(sources[3] == sources[4] and textures[3]['offset'] == textures[4]['offset'] == 128 and
                memory.read(sources[3] + 4, 4) == struct.pack('<I', 0x29000000) and
                memory.read(sources[3] + 132, 4) == struct.pack('<I', 0xb7ffffff),
                'the depth and stencil views changed the original packed layers')
    if multisample:
        require(textures[3]['offset'] == layer_pitch and not textures[4]['offset'],
                'multisample view lost the original layer origin')
        for lane in range(4):
            expected = bytes((255 * (lane & 1), 255 * (lane >> 1), 0xa5, 0xa5))
            offset = layer_pitch * (lane >> 1) + (4 if interleaved else 128) * (lane & 1)
            offset += 8 if interleaved else 4
            require(memory.read(sources[3] + offset, 4) == expected and
                    memory.read(sources[4] + 128 * lane + 64, 4) == expected,
                    'the original layer/sample values differ')
    return (params, output), sources, storage_bytes


def ready(memory, description, capture, wire):
    (params, output), sources, storage_bytes = views(memory, description)
    case = description['sourceCase']
    multisample = case in CHECKED_GATHER_MSAA_CASES
    interleaved = case == CHECKED_GATHER_INTERLEAVED_CASE
    cube_array = case == CHECKED_GATHER_CUBE_CASE
    stencil_array = case == CHECKED_GATHER_STENCIL_CASE
    cursor = 8

    def take(fmt):
        nonlocal cursor
        values = struct.unpack_from(fmt, capture, cursor)
        cursor += struct.calcsize(fmt)
        return values

    require(capture[:8] == b'OGCMP003' and wire[:12] == b'OGCP0003' + struct.pack('<I', 112),
            'gather requires the observed shared owner profile')
    budget, hold, command, count = take('<QIII')
    require(budget == 2000000 and hold == 37 and 0 < command < 256 and count == 122,
            'gather capture bounds or discovery count differ')
    main_end = 12 + 112 * 8
    require(capture[cursor:cursor + count * 8] == wire[12:main_end] + wire[main_end + 4:main_end + 84],
            'gather capture differs from the probed shared model')
    if case in CHECKED_GATHER_ATTACHMENT_CASES:
        gto = main_end + 84
        feature = 9 if interleaved else 10
        require(wire[gto:gto + 8] == b'OGGTO001' and wire[gto + 104:gto + 112] == b'OGNP0002' and
                struct.unpack_from('<I', wire, gto + 8 + (8 + 14) * 4)[0] & (1 << feature),
                'the attachment view requires observed sample and GTO1 discovery')
    cursor += count * 8
    arg, arg_bytes = uint(description['kernargPhysical']), uint(description['kernargBytes'])
    require(take('<I') == (2,) and [take('<QQ') for _ in range(2)] ==
            sorted(((arg, arg + arg_bytes), (output, output + storage_bytes))), 'gather writable views differ')
    require(take('<I') == (1,), 'gather expected the inactive graphics context')
    inactive, inactive_satp = take('<II')
    actions, = take('<I')
    require(0 < actions <= 65536, 'invalid gather MMIO action count')
    registers = {}
    for _ in range(actions):
        kind, address, value, mask = take('<IIII')
        if kind == 1:
            require(not mask, 'masked gather MMIO write')
            registers[address] = value
    require(cursor == len(capture) and registers[0xc8] == 0 and registers[0x11c] == 1 and
            [registers[i] for i in range(0xd4, 0xe9, 4)] == [1, 1, 1, 4, 1, 1],
            'gather compute launch geometry differs')
    satp = registers[0x14c]
    require(0 < inactive < 512 and inactive != description['context'] and inactive_satp & 0x80000000 and
            ((inactive_satp >> 22) & 511) not in (0, (satp >> 22) & 511) and
            (inactive_satp & 0x3fffff) != (satp & 0x3fffff) and
            memory.read((inactive_satp & 0x3fffff) << 12, 4096) == bytes(4096),
            'gather inactive graphics context aliases the compute owner')
    require(registers[0x150] == satp and translate(memory, satp, registers[0xd0], 15) == arg,
            'gather instruction and data must retain the original owner')
    code = uint(description['codePhysical'])
    code_bytes = uint(description['codeBytes'])
    require(0 < code_bytes <= 4096 and executable_physical(memory, satp, registers[0xcc]) == code,
            'gather shader is outside the original RX snapshot')
    words = tuple(word for word, in struct.iter_unpack('<I', memory.read(code, code_bytes)))
    opcodes = {word & 0xfe00007f for word in words}
    if case == BUFFER_TEXTURE_RANGE_CASE:
        # Direct TXQ uses scalar texsize0. Indexed TXQ uses vector texsize0.
        require(sum(word & 0xfe00707f == 0x0c00000b for word in words) == 2,
                'buffer shader lost a direct size query')
        functions = (5, 6, 62)
    else:
        functions = (5, 6, 28, 29, 62) if multisample else (5, 28, 62)
    if cube_array or stencil_array:
        functions += (4,)
    missing = [function for function in functions if function << 26 | 0x0200002b not in opcodes]
    require(not missing, f'checked texture shader lost required resource functions {missing}')
    context = uint(description['context'])
    storage = uint(description['storageRoot'])
    require(registers[0x424] == storage and registers[0x430] == context, 'gather storage owner differs')
    for i, (source, access) in enumerate(((params, (1, 0)), (output, (1, 1)))):
        address = translate(memory, satp, storage + i * 64, 15)
        descriptor = struct.unpack('<16I', memory.read(address, 64))
        require(descriptor[:10] == (0x47534201, 64, 1, context, 0, 0, i, 1, *access) and
                translate(memory, satp, descriptor[10], 15) == source, 'gather SSBO view differs')
    root = uint(description['textureRoot'])
    physical = uint(description['texturePhysical'])
    require(registers[0x484] == root and registers[0x488] == context and
            translate(memory, satp, root, 15) == physical, 'gather checked texture table differs')
    table = struct.unpack('<32I', memory.read(physical, 128))
    count = len(sources)
    map_words = ((1 << count) - 1, sum(unit << (unit * 7) for unit in range(min(count, 4))),
                 4 if count == 5 else 0)
    require(table[:8] == (0x47585202, 128, 1, context, 0, 0, 2, count) and table[18:21] == map_words,
            'gather checked API mapping differs')
    if case == BUFFER_TEXTURE_RANGE_CASE:
        verify_buffer_range_table(memory, satp, context, root, uint(description['textureBytes']), table, sources)
        return
    colored = description['sourceCase'] != CHECKED_GATHER_CASE
    stride = 128 if colored else 64
    require(table[16] == table[14] + count * stride and not table[17], 'gather sampler table extent differs')
    for unit in range(2):
        extended = colored and unit == 1
        size = 128 if extended else 64
        handle = unit * stride // 64
        binding = translate(memory, satp, table[8] + unit * 64, 15)
        require(struct.unpack('<10I', memory.read(binding, 40)) ==
                (0x47584202, 64, 1, context, 0, 0, 2, unit, unit, handle),
                'gather binding selects a different protected sampler')
        sampler = table[14] + unit * stride
        header = struct.unpack('<16I', memory.read(translate(memory, satp, sampler, 15), 64))
        require(header[:7] == (0x47585302 if extended else 0x47585301, size, 1, context, 0, 0, handle) and
                header[9] == (3 if extended else 1),
                'gather sampler handle or wrap mode differs')
        if extended:
            payload = translate(memory, satp, sampler + 64, 15)
            require(memory.read(payload, 64) == struct.pack('<16I', 0, 0, 0, 0, 0, 191, *([0] * 10)),
                    'gather lost the original integer border color')
    for unit, source in enumerate(sources):
        address = table[11] + unit * 128
        require(root <= address <= root + uint(description['textureBytes']) - 128, 'gather image escapes its table')
        image = struct.unpack('<32I', memory.read(translate(memory, satp, address, 15), 128))
        require(root <= image[19] <= root + description['textureBytes'] - 128, 'gather level escapes its table')
        level = struct.unpack('<32I', memory.read(translate(memory, satp, image[19], 15), 128))
        if cube_array and unit == 3:
            target, fmt, extent, shape, payload = 4, 3, 1480, (2, 2, 1, 2, 64), (4, 0, 0)
            require(image[9:11] == (0, 1) and level[19:23] == (0, 0, 128, 0) and
                    root <= image[19] <= root + description['textureBytes'] - 256,
                    'the protected cube array changed its base level or face pitch')
            mip = struct.unpack('<32I', memory.read(translate(memory, satp, image[19] + 128, 15), 128))
            require(mip[:9] == (0x47584c01, 128, 1, context, 0, 0, 1, target, 1) and
                    mip[13:18] == (1, 1, 1, 2, 64) and mip[19:23] == (0, 0, 64, 0) and
                    mip[24:27] == (4, 0, 0) and translate(memory, satp, mip[12], 15) == source + 1920 and
                    translate(memory, satp, mip[12] + 707, 15) == source + 2627,
                    'the protected cube array changed the nonzero mip or its original backing')
            sampler = struct.unpack('<16I', memory.read(translate(memory, satp, table[14] + unit * stride, 15), 64))
            require(sampler[:9] == (0x47585301, 64, 1, context, 0, 0, unit * stride // 64, 2, 0) and
                    sampler[12:14] == (0, 0x3f800000), 'the protected cube sampler changed its mip state')
        elif stencil_array and unit >= 3:
            stencil = unit == 4
            target, fmt, extent, shape, payload = 1, 93 if stencil else 52, 200, (2, 2, 1, 2, 64), (4, 0, 0)
            binding = translate(memory, satp, table[8] + unit * 64, 15)
            require(struct.unpack('<11I', memory.read(binding, 44)) ==
                    (0x47584202, 64, 1, context, 0, 0, 2, unit, unit, unit * stride // 64, int(stencil)) and
                    level[19:23] == (0, 0, 128, 0),
                    'the packed depth and stencil aliases changed type or layer pitch')
        elif multisample and unit >= 3:
            array = unit == 3
            attachment = array and interleaved
            target = 7 if array else 6
            fmt = 22 if interleaved and not array else 3
            extent = 256 if attachment else 512
            shape = (2, 2, 1, 2 if array else 1, 64)
            payload = (4, 0, 0)
            layer_pitch = extent // 2 if array else 0
            require(level[19:23] == (0, 0, layer_pitch, 0) and
                    level[30:32] == (2 if array else 4, 0 if attachment else 128),
                    'the protected multisample view changed its layer or sample pitch')
        elif unit < 2:
            target, fmt, extent, shape, payload = 0, 22, 128, (2, 2, 1, 1, 64), (4, 0, 0)
        else:
            target, fmt, extent, shape, payload = 5, 14, 32, (1, 1, 1, 1, 0), (4, 8, 32)
        require(image[:9] == (0x47584901, 128, 1, context, 0, 0, unit, target, fmt) and
                level[:9] == (0x47584c01, 128, 1, context, 0, 0, 0, target, 0) and
                level[13:18] == shape and level[24:27] == payload and
                translate(memory, satp, level[12], 15) == source and
                translate(memory, satp, level[12] + extent - 1, 15) == source + extent - 1,
                'gather image record lost the original protected view')


def verify_buffer_range_table(memory, satp, context, root, table_bytes, table, sources):
    require(not any(table[14:18]), 'a buffer-only table must have no sampler range')
    for unit, (source, extent, fmt, kind) in enumerate(
            zip(sources, BUFFER_VIEW_BYTES, (33, 44, 45, 45), (0, 2, 1, 1), strict=True)):
        binding = translate(memory, satp, table[8] + unit * 64, 15)
        require(struct.unpack('<12I', memory.read(binding, 48)) ==
                (0x47584202, 64, 1, context, 0, 0, 2, unit, unit, unit, kind, 5),
                'RGB32 binding changed format class or slot')
        image_va = table[11] + unit * 128
        require(root <= image_va <= root + table_bytes - 128, 'buffer image escapes its descriptor table')
        image = struct.unpack('<32I', memory.read(translate(memory, satp, image_va, 15), 128))
        require(root <= image[19] <= root + table_bytes - 128, 'buffer level escapes its descriptor table')
        level = struct.unpack('<32I', memory.read(translate(memory, satp, image[19], 15), 128))
        texels = extent // BUFFER_RANGE_STRIDE
        base = level[12]
        allocation = base - BUFFER_VIEW_OFFSETS[unit]
        limit = allocation + BUFFER_BINDING_BYTES
        require(image[:15] == (0x47584901, 128, 1, context, 0, 0, unit, 5, fmt, 0, 0, 1, 1, 1, 1) and
                image[15:18] == level[9:12] == (allocation, limit & 0xffffffff, limit >> 32) and
                image[23:31] == (1, 0, 1, 2, 5, texels, extent, 0) and
                level[:9] == (0x47584c01, 128, 1, context, 0, 0, 0, 5, 0) and
                level[13:28] == (1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, BUFFER_RANGE_STRIDE, texels, extent, 0),
                f'RGB32 width, swizzle or range differs for view {unit}')
        # Walk every admitted page plus both exact endpoints. The first texel
        # crosses a page boundary and must stay in the same original buffer.
        addresses = range((base + 4095) & ~4095, base + extent, 4096)
        require(all(translate(memory, satp, address, 15) == source + address - base
                    for address in (base, *addresses, base + extent - 1)),
                f'RGB32 view {unit} lost a mapped page of the original buffer')


def verify(initial, returned, description):
    (_, output), _, _ = views(initial, description)
    if description['sourceCase'] == BUFFER_TEXTURE_RANGE_CASE:
        expected = bytearray()
        for lane in range(4):
            for unit, alpha in ((0, 0x3f800000), (1, 1), (3, 1)):
                expected.extend(struct.pack('<4I', *buffer_range_texel(unit, lane), alpha))
            expected.extend(struct.pack('<4I', *([BUFFER_RANGE_TEXELS] * 3), 0))
        verify_byte_changes(initial, returned, [(output, expected)])
        return
    # The first gather component selects i0,j1. The runtime +1 x offset
    # reads green at (1,1), while +2 reaches the configured border.
    green = 66 if description['sourceCase'] == CHECKED_GATHER_CASE else 191
    expected = struct.pack('<I', 0x13579bdf + green) * 4
    if description['sourceCase'] == CHECKED_GATHER_CUBE_CASE:
        expected += struct.pack('<I', 0x3f800000) * 8
    if description['sourceCase'] == CHECKED_GATHER_STENCIL_CASE:
        expected += struct.pack('<8I', 0, 0, 0x3f800000, 0x3f800000, 41, 41, 183, 183)
    if description['sourceCase'] in CHECKED_GATHER_MSAA_CASES:
        one = 0x3f800000
        expected += struct.pack('<8I', 0, one, 0, one, 0, 0, one, one)
        component = 255 if description['sourceCase'] == CHECKED_GATHER_INTERLEAVED_CASE else one
        expected += struct.pack('<8I', 0, component, 0, component, 0, 0, component, component)
        expected += struct.pack('<8I', *([2] * 8))
    verify_byte_changes(initial, returned, [(output, expected)])


def verify_flow_program(program):
    """Check the executed loop, two write regions and ordering in the original code GEM."""
    def branch_target(pc):
        word = program[pc]
        offset = ((word >> 7 & 1) << 11 | (word >> 25 & 63) << 5 | (word >> 8 & 15) << 1)
        require(not word >> 31 and not offset % 4, 'invalid forward SIMT branch')
        return pc + offset // 4

    # The host fixture poisons the unused part of the fixed-size code GEM.
    cease = 0x30500073
    fence = 0x0330000f
    require(cease in program and all(word == 0xa5a5a5a5 for word in program[program.index(cease) + 1:]),
            'missing or early termination')
    program = program[:program.index(cease) + 1]
    sync = [i for i, word in enumerate(program) if word & 0x707f == 0x305b]
    exits = [i for i, word in enumerate(program) if word & 0x707f == 0x105b]
    jumps = [i for i, word in enumerate(program) if word & 0x7f == 0x6f]
    require(len(sync) == 2 and len(exits) == len(jumps) == 1, 'lost loop or nested condition')
    loop, condition = sync
    jump, = jumps
    marker = jump + 1
    jal = program[jump]
    offset = ((jal >> 21 & 1023) << 1 | (jal >> 20 & 1) << 11 | (jal & 0xff000)) - (jal >> 31 << 20)
    require(jal & 0xfff == 0x6f and 4 * (loop + 1 - jump) == offset < 0 and
            marker < len(program) and program[marker] == 0x205b and
            branch_target(loop) == branch_target(exits[0]) == marker,
            'wrong loop backedge or exit join')
    stores = [i for i, word in enumerate(program) if word & 0xfe007fff == 0x4200002b]
    captures = [i for i, word in enumerate(program) if word & 0xfe007fff == 0x3a00002b]
    fences = [i for i, word in enumerate(program) if word == fence]
    # Each STORE already ends in a fence. Require a separate MEMBAR at
    # reconvergence, before either post-loop store, and the final fence.
    require(len(stores) == 4 and captures == [pc - 1 for pc in stores] and
            fences == sorted([pc + 1 for pc in stores] + [marker + 1, len(program) - 2]),
            'lost a buffer capture, write or fence')
    join = branch_target(condition)
    require(loop < exits[0] < stores[0] < condition and condition + 1 < stores[1] < join < jump and
            program[condition + 1] & 0x707f == 0x005b and program[join] == 0x205b and
            stores[1] < branch_target(condition + 1) < join and
            marker + 1 < stores[2] < stores[3] < len(program) - 2, 'wrong conditional or publication order')


def verify_offset_program(program):
    """Require two independent signed offset captures before the filtered reads."""
    # ADDI x10,x0,packed, VMV.V.X v22,x10 and three zero pairs precede
    # capture pair 6 (v25,v22). No coordinate may reuse an earlier offset.
    captures, reads = [], []
    for i, word in enumerate(program):
        if word & 0xfe00707f == 0x1200002b:
            reads.append(i)
        if word == 0x0f6ce02b:
            require(i >= 5 and program[i - 5] & 0xfffff == 0x513 and
                    program[i - 4:i + 2] == [0x5e054b57, 0x0f9cb02b, 0x0f9cc02b, 0x0f9cd02b,
                                              0x0f6ce02b, 0x0f9cf02b],
                    'missing immediate offset in the compute sampler')
            captures.append((i, program[i - 5] >> 20))
    require([value for _, value in captures] == [0x1f, 0xe1] and len(reads) == 2 and
            captures[0][0] < reads[0] < captures[1][0] < reads[1],
            f'wrong signed compute offsets or sample order {captures}, {reads}')


def check_indirect_counts(memory, context, args, writable, registers):
    source, snapshot = args['source'], args['snapshot']
    require([args[k] for k in ('version', 'flags', 'context', 'size', 'offset', 'snapshot_size',
                               'va', 'snapshot_offset', 'x', 'y', 'z')] ==
            [2, 1, context, 8192, 4092, 8192, 0xb2000000, 4092, 1, 1, 1] and args['handle'] > 0,
            'wrong original indirect source or grid')
    require(source != snapshot and all(
        any(a == base and b == base + 8192 for a, b, _ in memory.ranges) and
        all(end <= base or start >= base + 8192 for start, end in writable)
        for base in (source, snapshot)), 'indirect counts lost their separate read-only extents')
    counts = struct.pack('<3I', 1, 1, 1)
    require(memory.read(source, 8192) == b'\x6b' * 4092 + counts + b'\x6b' * 4088 and
            memory.read(snapshot + 4092, 12) == counts, 'indirect counts or source guards differ')
    va = args['va']
    require([registers[k] for k in (0xf4, 0xfc, 0x104, 0xd0)] == [va, 8192, 4092, va + 4092] and
            all(translate(memory, registers[0x14c], va + offset, 3) == snapshot + offset
                for offset in (4092, 4103)), 'indirect dispatch and kernarg must share the private counts')


def compute_recovery_identity(memory, recipe, originals, counts=None):
    """Keep original public allocations and code, allowing fresh private storage."""
    addresses = (recipe['inputPhysical'], recipe['gather']['physical'], recipe['outputPhysical'])
    if counts is not None:
        addresses += (counts['source'],)
    by_address = {obj.physical: (handle, obj.extent) for handle, obj in originals.objects.items()}
    require(len(set(addresses)) == len(addresses) and all(address in by_address for address in addresses),
            'missing or aliased original recovery binding')
    bindings = tuple(by_address[address] for address in addresses)
    require(bindings[0][0] == recipe['inputHandle'], 'first input handle differs from source')
    if counts is not None:
        require(bindings[-1][0] == counts['handle'], 'count buffer handle differs from source')
    return bindings, memory.read(recipe['codePhysical'], recipe['codeBytes'])


def verify_fault_history(directory, held):
    """Check the Linux probe and IRQ against the held DUT, including both POPs on failure."""
    failed = not held['completion'] & 0x8000
    addresses = [0x130, 0x640, 0x644, 8, 12, 12, 12, 0x120, 0x124, 0x128, 0x12c]
    writes = {5: 3, 6: 1}
    if failed:
        addresses.extend((*range(0x644, 0x660, 4), 0x644))
        writes[17] = 1
    writes[len(addresses)] = 1
    addresses.append(0x130)
    values = []
    expected = {'history.snapshot'} if failed else set()
    for index, address in enumerate(addresses):
        write = writes.get(index, 0)
        request, response = (f'history-{index}.{suffix}' for suffix in ('request', 'response'))
        expected.update((request, response))
        require((directory / request).read_bytes() ==
                struct.pack('<8s4I', b'OGGDFQ01', index, address, bool(write), write), 'wrong GDF1 operation')
        data = (directory / response).read_bytes()
        require(len(data) == 20 and data[:16] == struct.pack('<8sII', b'OGGDFR01', index, address),
                'wrong GDF1 response')
        values.append(struct.unpack_from('<I', data, 16)[0])
    require({p.name for p in directory.glob('history*')} == expected, 'unexpected GDF1 operation')
    receipt = [held['completion'], held['processedBytes'] & 0xffffffff, held['processedBytes'] >> 32]
    require(values[:11] == [0x640, 0x47444601, 0, held['heldLegacyStatus'], held['heldIrq'],
                            0, 0, held['heldStatus'], *receipt] and not values[-1],
            'Linux probe or IRQ differs from held command')
    if not failed:
        return None
    require(values[11:15] == [1, *receipt] and values[17:19] == [0, 0], 'wrong diagnostic record or POP')
    cycles = values[15] | values[16] << 32
    require((directory / 'history.snapshot').read_bytes() == struct.pack('<8sQ', b'OGGDFS01', cycles),
            'Linux snapshot differs from GDF1')
    return cycles


def public_walk_fault_plan(memory, recipe, originals, registers, level):
    """Target only the AXI line containing the active PC's root or leaf PTE."""
    return walk_line_plan(memory, recipe, [obj.extent for obj in originals.objects.values()], registers, level)


def walk_line_plan(memory, recipe, excluded, registers, level):
    satp = registers[0x14c]
    require(level in ('root', 'leaf') and satp == registers[0x150], 'invalid walk target or owner')
    root, leaf, code = executable_walk(memory, satp, registers[0xcc])
    require(code == uint(recipe['codePhysical']), 'page walk does not reach submitted code')
    tables = {root & ~4095, leaf & ~4095}
    require(len(tables) == 2, 'page tables alias')
    for page in tables:
        require(0 < page < 1 << 32 and any((a, b) == (page, page + 4096) for a, b, _ in memory.ranges),
                'walk lacks a complete physical table')
        require(page + 4096 <= code or code + uint(recipe['codeBytes']) <= page, 'page table aliases code')
        for start, end in excluded:
            require(page + 4096 <= start or end <= page, 'page table aliases original storage')
    first = (root if level == 'root' else leaf) & ~63
    return struct.pack('<8sQQ', b'OGCFS001', first, first + 64)


def public_fetch_fault_plan(recipe, originals):
    """Target one executable line after public_gles31_ready checks the captured PC translation."""
    return fetch_line_plan(recipe, (obj.extent for obj in originals.objects.values()))


def fetch_line_plan(recipe, excluded):
    """Select the validated entry PC line and reject data aliases."""
    first = uint(recipe['codePhysical'])
    size = uint(recipe['codeBytes'])
    require(first and first % 64 == 0 and first + size <= 1 << 32 and
            64 <= size <= 4096 and size % 4 == 0, 'invalid compute instruction fault range')
    for start, end in excluded:
        require(first + size <= start or end <= first, 'executable overlaps original GLES storage')
    return struct.pack('<8sQQ', b'OGCFS001', first, first + 64)


def entry_watchdog_plan(memory, recipe, packet, profile, target):
    """Called after public_gles31_ready validates the program and writable views."""
    _, _, writable, _, _, registers = compute_capture(packet, 0, profile)
    if target == 'fetch':
        return fetch_line_plan(recipe, writable)
    return walk_line_plan(memory, recipe, writable, registers, target)


def public_image_fault_plan(memory, description):
    """Select the first R32UI source line after checking the public dispatch."""
    first = uint(description.get('inputPhysical'))
    require(description.get('imageAtomics') and not description.get('imageTarget') and
            not description.get('imageBounds') and not description.get('imageContention') and
            first and first % 64 == 0 and first + 64 <= 1 << 32,
            'expected the aligned 2D public atomic source')
    require(memory.read(first, 64)[:32] == struct.pack('<8I', 0, *range(0x3f800001, 0x3f800007), 0x80000000),
            'fault line lacks the original R32UI texels')
    return struct.pack('<8sQQ', b'OGCFS001', first, first + 64)


def verify_watchdog_memory(before, after, description):
    """On two CUs, the first atomic of each four-lane group drains after reset."""
    first = description['inputPhysical']
    changes = []
    for offset in (0, 16):
        address = first + offset
        old, = struct.unpack('<I', before.read(address, 4))
        changes.append((address, struct.pack('<I', old + 1)))
    verify_byte_changes(before, after, changes)


def public_image_atomics_ready(memory, description, registers, writable, words):
    full = bool(description.get('imageGroup'))
    items = math.prod(description["imageGroup"]) if full else 8
    result_bytes = items * 8
    pitch = items * 4 if full else 64
    context = description['context']
    satp = registers[0x14c]
    root = registers[0x3e4]
    require([registers[0x3e0 + 4 * i] for i in range(7)] ==
            [257, root, root + 1024, 0, context, 0, 0] and not description['textureRoot'],
            'wrong image command or unexpected sampler table')
    images = (description['inputPhysical'], description['gather']['physical'])
    output = description['outputPhysical']
    arg = translate(memory, satp, registers[0xd0], 15)
    target = description.get('imageTarget', 0)
    level = int(description.get('imageMip', False))
    plane = int(description.get('imagePlane', False))
    require(not plane or (level == 1 and plane == (5 if target == 2 else 1)), 'unexpected single-plane mip')
    require(not level or (level == 1 and target in (1, 2, 3)) or
            (level == 2 and not target and description.get('imageBoundsY')), 'unexpected mip target')
    mip_offset = {0: 768, 1: 512, 2: 1536, 3: 1024}[target] if level else 0
    # Width/height, depth, layers, slice and layer pitches in GIU1 target order.
    layouts = {
        0: ((items, 1) if full else (4, 2) if description.get('imageBoundsY') else (8, 1), 1, 1, 0, 0),
        1: ((2, 2), 1, 2, 0, 128),
        2: ((2, 2), 1, 1, 0, 128) if level else ((1, 1), 1, 1, 0, 64),
        3: ((2, 2), 2, 1, 128, 0),
    }
    require(target in layouts, 'unexpected image atomic target')
    shape, depth, layers, slice_pitch, layer_pitch = layouts[target]
    planes = 6 if target == 2 else depth * layers
    row_count = shape[1] * planes
    row_bytes = shape[0] * 4
    extent = pitch * (row_count - 1) + row_bytes
    writable_rows = range(plane * shape[1], (plane + 1) * shape[1]) if plane else range(row_count)
    rows = [(start, start + row_bytes) for address in images
            for start in (address + mip_offset + pitch * y for y in writable_rows)]
    require(len(set((*images, output, arg))) == 4 and
            sorted(writable) == sorted(rows + [(output, output + result_bytes), (arg, arg + 64)]),
            f'unexpected image atomic writable ranges {writable} for {images}, {output}, {arg}')
    for unit, (base, fmt, seed) in enumerate(zip(images, (14, 29), (0x3f800000, 0xbf800000))):
        view = words(root + 256 * unit, 64)
        if level == 2:
            # Each mip starts after all padded rows of the preceding levels.
            for mip, start, width, height in ((0, 0, 16, 8), (1, 512, 8, 4), (3, 896, 2, 1)):
                for row in range(height):
                    first = (unit << 31) + 0x3f000000 + 256 * mip + row * width
                    require(memory.read(base + start + row * 64, width * 4) ==
                            struct.pack(f'<{width}I', *range(first, first + width)), 'wrong 2D guard mip')
            base += mip_offset
        elif level:
            sign = unit << 31
            for row in range(mip_offset // 64):
                first = sign + 0x3f000000 + row * 4
                require(memory.read(base + row * 64, 16) == struct.pack('<4I', *range(first, first + 4)),
                        'wrong mip 0 guard row')
            for guard_plane in range(6 if target == 2 else layers):
                require(memory.read(base + mip_offset + pitch * row_count + guard_plane * 64, 4) ==
                        struct.pack('<I', sign + 0x40000000 + guard_plane), 'wrong mip 2 guard plane')
            base += mip_offset
        pixels = (unit << 31, *range(seed + 1, seed + 7), (1 - unit) << 31)
        if full:
            pixels += tuple(range(seed + 8, seed + items))
        if target == 2:
            pixels = pixels + tuple(range(seed + 8, seed + 24)) if level else pixels[1:7]
        expected_pixels = struct.pack(f'<{len(pixels)}I', *pixels)
        require(view[:14] == (0x47495501, 256, 1, context, 0, 0, unit, 1, 1, 4, 1, 1, fmt, fmt) and
                view[15:22] == (level, level, level, bool(target and not plane), plane, target, level) and
                view[25] == view[22] + mip_offset and
                view[26:35] == (*shape, depth, layers, pitch, 0, slice_pitch, 0, layer_pitch) and
                translate(memory, satp, view[25], 15) == base and
                translate(memory, satp, view[25] + extent - 1, 15) == base + extent - 1 and
                b''.join(memory.read(base + pitch * y, row_bytes) for y in range(row_count)) == expected_pixels,
                f'wrong image atomic descriptor, mapping or original pixels for unit {unit}')
    storage = description['storageRoot']
    descriptor = words(storage, 16)
    bounded = description.get('imageBounds')
    control = 0x201 if bounded else 0x101
    require((registers[0x420], registers[0x424], registers[0x430]) == (control, storage, context) and
            descriptor[:8] == (0x47534201, 64, 1, context, 0, 0, 0, 1) and descriptor[9] == 1 and
            descriptor[11] - descriptor[10] == result_bytes and translate(memory, satp, descriptor[10], 15) == output and
            memory.read(output, result_bytes) == (GUARD * 16 if bounded else bytes(result_bytes)), 'wrong original image atomic result buffer')


def public_gles31_ready(memory, description, data, profile, *, flow=False, indirect=False):
    context = description['context']
    image_atomics = description.get('imageAtomics', False)
    if indirect:
        command, args, writable, inactive, _, registers = compute_capture(data, 14, profile)
        output = description['outputPhysical']
        expected = [(output, output + 64)]
        counter = description['gather'].get('counterPhysical')
        if counter:
            expected.append((counter + 16, counter + 20))
            root, satp = registers[0x4a4], registers[0x14c]
            require([registers[0x4a0 + i * 4] for i in range(7)] ==
                    [0x201, root, root + 64, 0, context, 0, 0], 'wrong bounded GAM1 control or owner')
            va = 0xb0000000 + 7 * 0x400000 + 16
            record = (0x47534201, 64, 1, context, 0, 0, 0, 1, 1, 1, va, va + 4, 0, va - 16, va + 48, 0)
            require(memory.read(translate(memory, satp, root, 15), 64) == struct.pack('<16I', *record) and
                    translate(memory, satp, va, 15) == counter + 16 and
                    any(a == counter and b == counter + 4096 for a, b, _ in memory.ranges) and
                    memory.read(counter, 24) == struct.pack('<6I', 0, 0, 0, 0, 3, 19),
                    'counter lost its one-word extent, original page or guard')
        require(sorted(writable) == sorted(expected), 'unexpected indirect writable regions')
        check_indirect_counts(memory, context, args, writable, registers)
    else:
        command, _, writable, inactive, _, registers = compute_capture(data, 0, profile)
    satp = registers[0x14c]
    group = description.get('imageGroup')
    geometry = [1, 1, 1, *group] if group else [2 if image_atomics else 1, 1, 1, 4, 1, 1]
    require(satp == registers[0x150] and len(inactive) == 1 and context != inactive[0][0] and
            (satp >> 22) & 511 != (inactive[0][1] >> 22) & 511 and
            [registers[i] for i in range(0xd4, 0xe9, 4)] == geometry,
            'default GLES compute changed its VM or dispatch geometry')

    def words(va, count):
        return struct.unpack(f'<{count}I', memory.read(translate(memory, satp, va, 15), count * 4))

    code, code_bytes = description['codePhysical'], description['codeBytes']
    require(0 < code_bytes <= 4096 and executable_physical(memory, satp, registers[0xcc]) == code,
            'default GLES compute lost its executable program')
    program = [word for word, in struct.iter_unpack('<I', memory.read(code, code_bytes))]
    if description.get('sharedGroup'):
        require(image_atomics and group in ((128, 1, 1), (4, 4, 8), (4, 3, 8)) and program.count(0x0000000b) == 2 and
                sum((w & 0xfff0707f) == 0x02006027 for w in program) == 32 and
                sum((w & 0xfff0707f) == 0x02006007 for w in program) == 32,
                'expected full shared stripes and both converged barriers')
    if image_atomics:
        public_image_atomics_ready(memory, description, registers, writable, words)
        return command
    vector_texture_ops = {word >> 26 for word in program if word & 0x0200007f == 0x0200002b}
    bounded = description['gather'].get('bounded')
    if bounded:
        root = registers[0x444]
        require(registers[0x440] == 0x501 and registers[0x448] == context,
                'missing bounded compute uniform command')
        private = translate(memory, satp, root, 3)
        require(memory.read(private, 64) == struct.pack('<16I', 0x47555201, 64, 1, context, 0, 0,
                2, 1, 0, 0, root + 64, root + 1600, 0, 0, 0, 0), 'wrong short compute uniform root')
        base = root + 4096
        require(memory.read(private + 64, 64) == struct.pack('<16I', 0x47554201, 64, 1, context, 0, 0,
                0, 4, base, base + 4, 0, base, base + 64, 0, 1, 0) and
                memory.read(translate(memory, satp, base, 3), 4) == struct.pack('<I', 13),
                'wrong short compute uniform range or X component')
    offset = description['gather'].get('offset')
    operation = 4 if offset else 29 if description['gather'].get('msaa') else 28
    require({5, operation} <= vector_texture_ops and
            (6 in vector_texture_ops or any(word & 0xfe00707f == 0x0c00000b for word in program)),
            'default GLES compute lost a fetch, buffer size query or texture operation')
    if offset:
        verify_offset_program(program)
    if flow:
        verify_flow_program(program)

    buffer = (description['inputPhysical'], description['inputBytes'])
    gather = (description['gather']['physical'], description['gather']['bytes'])
    output = (description['outputPhysical'], description['outputBytes'])
    require(len({buffer[0], gather[0], output[0]}) == 3 and
            all(any(start == base and end == base + size for start, end, _ in memory.ranges)
                for base, size in (buffer, gather, output)) and
            all(end <= base or start >= base + size for base, size in (buffer, gather) for start, end in writable),
            'default GLES compute lost an original GEM or added a sampled range to the writable regions')

    storage = description['storageRoot']
    descriptor = words(storage, 16)
    storage_bytes = 52 if description.get('shortStorage') else 64
    require(registers[0x420] == (0x201 if bounded else 0x101),
            'default GLES compute changed its storage bounds policy')
    require((registers[0x424], registers[0x430]) == (storage, context) and
            descriptor[:8] == (0x47534201, 64, 1, context, 0, 0, 0, 1) and descriptor[9] == 1 and
            descriptor[11] - descriptor[10] == storage_bytes and
            (not description.get('shortStorage') or descriptor[8] == 1) and
            translate(memory, satp, descriptor[10], 15) == output[0] and
            (output[0], output[0] + storage_bytes) in writable and
            memory.read(output[0], 64) == (GUARD * 16 if flow or bounded else bytes(64)),
            'default GLES compute lost its original writable SSBO extent')

    root = description['textureRoot']
    table = words(root, 32)
    policy = 0x80 if bounded else 0
    require((registers[0x484], registers[0x488], translate(memory, satp, root, 15)) ==
            (root, context, description['texturePhysical']) and
            table[:8] == (0x47585202 | policy, 128, 1 | policy, context, 0, 0, 2, 2) and table[18:21] == (3, 128, 0),
            'default GLES compute changed its protected sampler table')
    gather_float = bool(description['gather'].get('float'))
    gather_signed = bool(description['gather'].get('signed'))
    gather_border = bool(description['gather'].get('border'))
    gather_msaa = bool(description['gather'].get('msaa'))
    for slot, (target, image_format) in enumerate(
            ((5, 33 if gather_float else 44 if gather_signed else 45),
             (7, 3) if gather_msaa else (0, 22))):
        binding = words(table[8] + slot * 64, 16)
        image = words(table[11] + slot * 128, 32)
        level = words(image[19], 32)
        require(binding[:12] == (0x47584202, 64, 1, context, 0, 0, 2, slot, slot,
                                 slot * 2 if gather_border else slot,
                                 0 if slot == 0 and gather_float else
                                 2 if slot == 0 and gather_signed else
                                 0 if slot == 1 and gather_msaa else 1, target) and
                image[:9] == (0x47584901, 128, 1, context, 0, 0, slot, target, image_format) and
                level[:9] == (0x47584c01, 128, 1, context, 0, 0, 0, target, 0),
                'default GLES compute changed a source format, target or slot')
        base = level[12]
        if slot == 0:
            first = buffer[0] + 4092
            if bounded:
                guard = struct.pack('<3I', 91, 92, 93)
                require(first + BUFFER_RANGE_BYTES + 12 <= sum(buffer) and
                        memory.read(first - 12, 12) == guard and memory.read(first + BUFFER_RANGE_BYTES, 12) == guard,
                        'missing nonzero texels outside the protected buffer view')
            last = first + BUFFER_RANGE_BYTES - BUFFER_RANGE_STRIDE
            pages = range((base + 4095) & ~4095, base + BUFFER_RANGE_BYTES, 4096)
            require(first + BUFFER_RANGE_BYTES <= sum(buffer) and
                    level[24:28] == (BUFFER_RANGE_STRIDE, BUFFER_RANGE_TEXELS, BUFFER_RANGE_BYTES, 0) and
                    all(translate(memory, satp, address, 15) == first + address - base
                        for address in (base, *pages, base + BUFFER_RANGE_BYTES - 1)) and
                    memory.read(first, 12) == struct.pack('<3I', 0x41300000 if gather_float else 11, 0, 0) and
                    memory.read(last, 12) == struct.pack('<3I', 0x42140000 if gather_float else 37, 0, 0),
                    'default GLES compute lost the cross-page buffer range')
        else:
            if gather_msaa:
                require(level[13:17] == (2, 2, 1, 2) and level[17] == 64 and level[19] == 0 and
                        level[21] == 128 and level[24] == 4 and level[30:32] == (4, 0) and
                        translate(memory, satp, base, 15) == gather[0] and
                        memory.read(gather[0], 16) ==
                        b''.join(bytes((21 + 11 * sample, 0, 0, 255)) for sample in range(4)) and
                        memory.read(gather[0] + 128, 16) ==
                        b''.join(bytes((34 + 11 * sample, 0, 0, 255)) for sample in range(4)),
                        'default GLES compute lost the multisample layer/sample extents or seeded texels')
                continue
            if gather_border:
                sampler = words(table[14] + slot * 128, 32)
                require(sampler[:7] == (0x47585302, 128, 1, context, 0, 0, 2) and
                        sampler[9:12] == (3, 3, 0) and
                        sampler[16:32] == (0, 0, 0, 0, 77, 88, 99, 111, 0, 0, 0, 0, 0, 0, 0, 0),
                        'default GLES compute lost the integer border color or clamp-to-border wrap')
            pitch = level[17]
            require(level[13:17] == (2, 2, 1, 1) and pitch in (8, 64) and level[24] == 4 and
                    translate(memory, satp, base, 15) == gather[0] and
                    translate(memory, satp, base + pitch + 7, 15) == gather[0] + pitch + 7 and
                    memory.read(gather[0], 8) == bytes((13, 0, 0, 255, 19, 0, 0, 255)) and
                    memory.read(gather[0] + pitch, 8) == bytes((27, 0, 0, 255, 43, 0, 0, 255)),
                    'default GLES compute lost the original gather rows')
    return command


def verify_image_contention(initial, returned, description):
    counter = description['inputPhysical'] + 3 * 4
    value = description['gather']['physical'] + 3 * 4
    output = description['outputPhysical']
    results = returned.read(output, 64)
    pairs = list(struct.iter_unpack('<II', results))
    # Each add contributes a distinct bit. Each exchange consumes that
    # invocation's actual add result, even if the two orders differ.
    for unit, address in enumerate((counter, value)):
        start, = struct.unpack('<I', initial.read(address, 4))
        end, = struct.unpack('<I', returned.read(address, 4))
        operations = [dict(operation='exchange' if unit else 'add',
                           operand=pair[0] if unit else 1 << lane, compare=0)
                      for lane, pair in enumerate(pairs)]
        linearization(start, end, operations, [pair[unit] for pair in pairs])
    # Only these two words and the validated return pairs may change.
    verify_byte_changes(initial, returned, [(output, results), (counter, returned.read(counter, 4)),
                                            (value, returned.read(value, 4))])


def verify_public_gles31(initial, returned, description, *, flow=False):
    if description.get('imageContention'):
        return verify_image_contention(initial, returned, description)
    if description.get('imageAtomics'):
        counter = description['inputPhysical']
        value = description['gather']['physical']
        if description.get('imageMip'):
            # 2D skips eight and four rows. Layered mip 0 has four rows per plane.
            rows = {(0, 2): 12, (1, 1): 8, (2, 1): 24, (3, 1): 16}
            key = description['imageTarget'], description['imageMip']
            require(key in rows, 'unexpected image target and mip')
            skip = 64 * rows[key]
            counter += skip
            value += skip
        if description.get('imageTarget') == 2 and description.get('imageMip'):
            if description.get('imagePlane'):
                require(description['imagePlane'] == 5, 'expected last cube face')
                offsets = (None, None, 640, 644, 704, 708, None, None)
            else:
                offsets = (None, 68, 196, 324, 452, 580, 708, None)
        elif description.get('imagePlane'):
            offsets = (None, None, 128, 132, 192, 196, None, None)
        elif description.get('imageTarget') == 2:
            offsets = (None, 0, 64, 128, 192, 256, 320, None)
        elif description.get('imageTarget'):
            offsets = (None, None, 4, 68, 132, 196, None, None)
        elif description.get('imageBoundsY'):
            # The second row starts after 48 bytes of untouched padding.
            offsets = [64 * y + 4 * x if 0 <= y < 2 else None for y in range(-1, 3) for x in (1, 2)]
        elif description.get('imageBounds'):
            offsets = (None, 0, 4, 8, 20, 24, 28, None)
        else:
            offsets = range(0, 4 * math.prod(description['imageGroup']) if description.get('imageGroup') else 32, 4)
        results = bytearray(8 * len(offsets))
        changes = []
        for lane, offset in enumerate(offsets):
            if offset is not None:
                old = initial.read(counter + offset, 4)
                previous = initial.read(value + offset, 4)
                results[8 * lane:8 * lane + 8] = old + previous
                operand = expected_shared(0, lane, len(offsets)) if description.get('sharedGroup') else 1
                if description.get('sharedGroup') and description['imageGroup'][2] > 1:
                    width, height, _ = description["imageGroup"]
                    z, xy = divmod(lane, width * height)
                    y, x = divmod(xy, width)
                    operand += x + 256 * y + 65536 * z
                incremented = (int.from_bytes(old, 'little') + operand) & 0xffffffff
                changes.append((counter + offset, struct.pack('<I', incremented)))
                changes.append((value + offset, old))
        verify_byte_changes(initial, returned, [(description['outputPhysical'], results), *changes])
        return
    values = ((0x41300000, 0x42140000) * 2 if description['gather'].get('float') else (11, 37, 11, 37))
    if description['gather'].get('bounded'):
        values = (11, 37, 0, 0)
    if description.get('shortStorage'):
        # Only X of the last vector is writable. Y and the old Z both read zero.
        expected = b''.join(struct.pack('<4I', (red + 2 * 0xdeadbeef) & 0xffffffff,
                                        BUFFER_RANGE_TEXELS, 0xdeadbef6, 83) for red in values[:3])
        expected += struct.pack('<I', values[3])
    elif flow:
        # Derive each partial sum directly from the checked source texels.
        # The odd iteration only executes in lanes two and three.
        expected = bytearray(GUARD * 16)
        for lane, value in enumerate(values):
            seed = BUFFER_RANGE_TEXELS + value
            result = 3**lane * seed + sum(3**(lane - 1 - i) * (43 + i) for i in range(lane))
            struct.pack_into('<I', expected, 16 * lane, result)
            struct.pack_into('<I', expected, 16 * lane + 12, 27 + lane)
            if lane:
                struct.pack_into('<I', expected, 16 * lane + 4, result)
            if lane >= 2:
                struct.pack_into('<I', expected, 16 * lane + 8, 9 * seed + 3 * 43 + 44)
    elif description['gather'].get('msaa'):
        # Lane selects (layer=lane&1, sample=lane>>1) of the seeded (0,0) texel;
        # the float sampler returns red/255, stored via floatBitsToUint.
        expected = b''.join(struct.pack('<4I', value, BUFFER_RANGE_TEXELS, bits, bits)
                            for value, bits in zip(values, (struct.unpack('<I', struct.pack('<f', red / 255))[0]
                                                             for red in (21, 34, 32, 45)), strict=True))
    else:
        if description['gather'].get('bounded'):
            gathered = (27 + 13, 43)
        elif description['gather'].get('offset'):
            red = ((13, 19), (27, 43))
            gathered = tuple(red[y % 2][x % 2] for x, y in ((-1, 1), (1, -2)))
        else:
            gathered = (77, 77) if description['gather'].get('border') else (27, 43)
        expected = b''.join(struct.pack('<4I', value, BUFFER_RANGE_TEXELS, *gathered) for value in values)
    output = description['outputPhysical']
    changes = []
    counter = description['gather'].get('counterPhysical')
    if counter:
        # The two even lanes may acquire the counter in either order.
        first = struct.unpack('<I', returned.read(output + 12, 4))[0]
        require(first in (46, 47), 'wrong first bounded counter increment')
        expected = bytearray(expected)
        struct.pack_into('<I', expected, 12, first)
        struct.pack_into('<I', expected, 44, 93 - first)
        changes.append((counter + 16, struct.pack('<I', 5)))
    verify_byte_changes(initial, returned, [(output, expected), *changes])
