"""Original checked compute gather bindings and independent returned bytes."""
import struct

from compute_counter_source import translate
from compute_indirect_oracle import executable_physical
from compute_owner_cases import CHECKED_GATHER_BORDER_CASE, CHECKED_GATHER_CASES
from compute_owner_oracle import allocation_window, verify_byte_changes
from compute_owner_protocol import required_flags, uint

SCHEMA = 'opengpu-compute-checked-gather-oracle-v1'
GUARD = struct.pack('<I', 0xdeadbeef)


def require(value, error):
    if not value:
        raise ValueError(error)


def views(memory, description):
    required_flags(description, dict(schema=SCHEMA))
    require(description.get('sourceCase') in CHECKED_GATHER_CASES, 'unknown gather source case')
    offset = 2 if description['sourceCase'] == CHECKED_GATHER_BORDER_CASE else 1
    buffers, textures = description.get('buffers'), description.get('textures')
    require(type(buffers) is list and len(buffers) == 2 and type(textures) is list and len(textures) == 3,
            'gather requires the two original SSBOs and three original textures')
    require(len({view['allocationPhysical'] for view in (*buffers, *textures)}) == 5,
            'gather lost a distinct original GEM')
    params, output = (allocation_window(memory, view, 64, i) for i, view in enumerate(buffers))
    sources = [allocation_window(memory, view, 128 if i < 2 else 32, i + 3)
               for i, view in enumerate(textures)]
    require(memory.read(params, 64) == struct.pack('<3i', 1, offset, 0) + GUARD * 13 and
            memory.read(output, 64) == GUARD * 16, 'gather input or output guards differ')
    for unit, source in enumerate(sources[:2]):
        for y in range(2):
            expected = b''.join(bytes((0xa5, 16 + 40 * unit + 7 * y + 3 * x, 0xa5, 0xa5)) for x in range(2))
            require(memory.read(source + y * 64, 8) == expected, 'original gather texels differ')
    require(memory.read(sources[2], 4) == struct.pack('<I', 0x13579bdf), 'original buffer texel differs')
    return (params, output), sources


def ready(memory, description, capture, wire):
    (params, output), sources = views(memory, description)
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
    cursor += count * 8
    arg, arg_bytes = uint(description['kernargPhysical']), uint(description['kernargBytes'])
    require(take('<I') == (2,) and [take('<QQ') for _ in range(2)] ==
            sorted(((arg, arg + arg_bytes), (output, output + 64))), 'gather writable views differ')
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
    opcodes = {word & 0xfe00007f for word, in struct.iter_unpack('<I', memory.read(code, code_bytes))}
    require({function << 26 | 0x0200002b for function in (5, 28, 62)} <= opcodes,
            'gather shader lost buffer fetch, gather, or dynamic selection')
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
    require(table[:8] == (0x47585202, 128, 1, context, 0, 0, 2, 3) and
            table[18:20] == (7, (1 << 7) | (2 << 14)), 'gather checked API mapping differs')
    colored = description['sourceCase'] == CHECKED_GATHER_BORDER_CASE
    stride = 128 if colored else 64
    require(table[16] == table[14] + 3 * stride and not table[17], 'gather sampler table extent differs')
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
        target, fmt, extent = (0, 22, 128) if unit < 2 else (5, 14, 32)
        require(root <= image[19] <= root + description['textureBytes'] - 128, 'gather level escapes its table')
        level = struct.unpack('<32I', memory.read(translate(memory, satp, image[19], 15), 128))
        shape = (2, 2, 1, 1, 64) if unit < 2 else (1, 1, 1, 1, 0)
        require(image[:9] == (0x47584901, 128, 1, context, 0, 0, unit, target, fmt) and
                level[:9] == (0x47584c01, 128, 1, context, 0, 0, 0, target, 0) and
                level[13:18] == shape and level[24:27] == ((4, 0, 0) if unit < 2 else (4, 8, 32)) and
                translate(memory, satp, level[12], 15) == source and
                translate(memory, satp, level[12] + extent - 1, 15) == source + extent - 1,
                'gather image record lost the original protected view')


def verify(initial, returned, description):
    (_, output), _ = views(initial, description)
    # The first gather component selects i0,j1. The runtime +1 x offset
    # reads green at (1,1), while +2 reaches the configured border.
    green = 191 if description['sourceCase'] == CHECKED_GATHER_BORDER_CASE else 66
    expected = struct.pack('<I', 0x13579bdf + green) * 4
    verify_byte_changes(initial, returned, [(output, expected)])
