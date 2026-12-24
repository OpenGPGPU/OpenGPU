"""Check public GLES PATCHES against the original command, programs and RAM."""
import struct

from compute_owner_protocol import uint
from five_stage_frame_oracle import bits
from five_stage_inputs import NAMES, STAGES
from native_graphics_uniform_oracle import require
from native_joint_geometry_live_oracle import physical, verify_guards
from native_joint_geometry_mesa_oracle import expected_image

POSITIONS = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
RANGED_OFFSETS = struct.pack('<8f', 16, 32, -44, 99, 4, 8, -11, 77)


def vertex_line(initial, satp, draw, allocation, writable, *, bounded=True):
    """Resolve a real, in-range position fetch before arming a read error."""
    allocation = uint(allocation, 64)
    base = draw[185]
    require(draw[0] == 0x474e4401 and draw[35:38] == (1, 0, 4) and draw[42:45] == (1, 0, 0) and
            draw[186:190] == (0, base + len(POSITIONS), 0, 16) and draw[311:314] == (3, 0, 0) and
            draw[317] == draw[322] == 0 and draw[325:328] == (1, 0, 0x82 if bounded else 2),
            'PATCHES lost its three original float positions or exact vertex range')
    line = physical(initial, satp, base, 64, 3)
    require(line == allocation and line and not line & 4095 and
            any(start == line and end == line + 4096 for start, end, _ in initial.ranges) and
            initial.read(line, len(POSITIONS)) == POSITIONS and
            all(end <= line or start >= line + 4096 for start, end in writable),
            'vertex input is not the original isolated read-only GEM')
    return line


def joint_uniform_source(initial, allocation, writable, data=RANGED_OFFSETS):
    """The excluded bytes must exist in the original BO before the fault."""
    allocation = uint(allocation, 64)
    require(allocation and not allocation & 4095 and
            any(start == allocation and end == allocation + 4096 for start, end, _ in initial.ranges) and
            all(end <= allocation or start >= allocation + 4096 for start, end in writable) and
            initial.read(allocation, 256 + len(data)) == bytes(256) + data,
            'wrong original ranged uniform allocation or contents')


def joint_uniforms(words, roots, identity, selector, *, range_bytes=None):
    """Follow the three bounded GUR roots through their read-only GUB views."""
    require(selector in (0, 1) and len(set(roots)) == 3, 'missing joint selection or stage root')
    require(range_bytes is None or (range_bytes in (16, 32) and selector == 1),
            'invalid uniform range or changing selector')
    data = (RANGED_OFFSETS[:range_bytes] if range_bytes is not None else
            struct.pack('<8f', 16, 32, -47, 99, 4, 8, -12, 77))
    blocks = []
    tables = []
    defaults = set()
    selectors = {}
    for stage, version, address in zip((4, 5, 3), (3, 3, 2), roots, strict=True):
        root = words(address, 16)
        table, default = root[10], root[13]
        bounded = version | 0x80
        require(table and default and root == (0x47555200 + bounded, 64, bounded, *identity, stage, 1, 0, 0,
                                               table, table + 24 * 64, 0, default, 1, 0),
                f'wrong bounded uniform root at stage {stage}: {root}')
        tables.append(table)
        defaults.add(default)
        for record, slot, mask in ((table, 0, 0x30 if version == 3 else 8), (default, 31, 1 << stage)):
            view = words(record, 16)
            start, end = view[8:10]
            require(start and start % 256 == 0 and view ==
                    (0x47554200 + version, 64, version, *identity, slot, mask, start, end, 0,
                     start, (end + 63) & ~63, 0, 1, 0), f'wrong joint uniform view for stage {stage}')
            if slot == 0:
                blocks.append(start)
                require(end - start == len(data) and words(start, len(data) // 4) == struct.unpack(
                    f'<{len(data) // 4}I', data), 'wrong indexed block extent or contents')
            else:
                require(4 <= end - start <= 4096 and words(start, 1) == (selector,), 'wrong uniform selector')
                selectors[stage] = start
    require(tables[0] == tables[1] != tables[2] and len(defaults) == 3, 'wrong joint uniform sharing')
    return blocks, selectors


def selector_line(initial, satp, blocks, selectors, stage, writable):
    """Do not attribute a shared physical uniform line to one shader."""
    require(stage in selectors and set(selectors) == {4, 5, 3}, 'unknown joint selector stage')
    lines = {key: joint_uniform_line(initial, satp, address, writable)
             for key, address in selectors.items()}
    data = {joint_uniform_line(initial, satp, address, writable) for address in blocks}
    require(len(set(lines.values())) == 3 and data.isdisjoint(lines.values()),
            'joint selector aliases another uniform line')
    return lines[stage]


def joint_uniform_line(initial, satp, block, writable):
    """Resolve a checked uniform view to its read-only physical line."""
    line = physical(initial, satp, block, 64, 3)
    require(line and not line & 63 and
            all(end <= line or start >= line + 64 for start, end in writable),
            'joint UBO fault requires an isolated read-only line')
    return line


def fragment_uniform_line(initial, satp, words, address, identity, allocation, writable, programs):
    """Check the bounded FS snapshot and isolate its physical fault line."""
    joint_uniform_source(initial, allocation, writable, struct.pack('<4I', 19, 61, 127, 233))
    root = words(address, 16)
    table = root[10]
    require(table and root == (0x47555281, 64, 0x81, *identity, 1, 1, 0, 0,
                               table, table + 24 * 64, 0, 0, 0, 0), f'wrong fragment root {root}')
    view = words(table, 16)
    start = view[8]
    require(start and not start % 256 and view == (
        0x47554201, 64, 1, *identity, 0, 2, start, start + 12, 0, start, start + 64, 0, 1, 0),
        f'wrong short fragment view {view}')
    require(words(start, 3) == (19, 61, 127), 'wrong fragment snapshot contents')
    excluded = [*writable, *programs, (allocation, allocation + 4096)]
    return joint_uniform_line(initial, satp, start, excluded)


def shader_fetch_line(programs, writable, stage):
    """Require a private entry line in VS, TCS, TES, GS, FS order."""
    require(len(programs) == 5 and type(stage) is int and 0 <= stage < 5, 'invalid linked shader selection')
    line, end = programs[stage]
    others = [span for i, span in enumerate(programs) if i != stage]
    require(0 < line < end and not line & 63 and
            all(stop <= line or start >= line + 64 for start, stop in (*others, *writable)),
            'shader fetch aliases another shader or writable storage')
    return line


def capacity_blocks(layout, index):
    """Logical block indices in declaration order, independent of Gallium slot placement."""
    require(layout in ('distinct', 'shared'), 'invalid five-stage layout')
    return tuple(0 if layout == 'shared' and slot == 0 else 12 * index + slot for slot in range(12))


def capacity_colors(layout):
    # The last default component is 4+index. Each UBO contributes its
    # one-based index and each normalized sample its GL texture unit.
    values = []
    for index in range(5):
        first = 32 + 16 * index
        uniforms = 4 + index + sum(block + 1 for block in capacity_blocks(layout, index))
        values.append(uniforms + sum(range(first, first + 16)))
    vs, tc, te, gs, fs = values
    return ((vs, tc, te, gs), (fs, vs, tc, te), (tc, te, gs, fs), (fs,) * 4)


def capacity_uniforms(words, roots, identity, layout, blocks):
    """Check all GUR remaps, full GUB snapshots and the TCS/TES deduplication boundary."""
    require(all(roots) and len(set(roots)) == 5, 'missing capacity stage roots')
    require(type(blocks) is list and len(blocks) == 60 and all(type(block) is int for block in blocks),
            'missing uniform slot assignments')
    shared = []
    spans = []
    for index, (address, stage, version) in enumerate(zip(roots, STAGES, (1, 3, 3, 2, 1), strict=True)):
        name = NAMES[index]
        root = words(address, 16)
        table, default = root[10], root[13]
        require(table and default and root[:8] == (0x47555200 + version, 64, version, *identity, stage, 0xfff)
                and max(root[8:10]) < 1 << 30 and root[11:] == (table + 24 * 64, 0, default, 1, 0),
                f'invalid {name} capacity root {root}')
        slots = tuple(word >> shift & 31 for word in root[8:10] for shift in range(0, 30, 5))
        require(max(slots) < 24 and len(set(slots)) == 12, f'aliased {name} capacity slots')
        assigned = blocks[index * 12:(index + 1) * 12]
        require(sorted(assigned) == list(capacity_blocks(layout, index)), f'wrong {name} uniform binding set')
        for slot, block in zip((*slots, 31), (*assigned, None), strict=True):
            record = default if slot == 31 else table + slot * 64
            view = words(record, 16)
            base = view[8]
            length = 4096 if block is None else 16384
            end = base + length
            common = version == 3 and layout == 'shared' and block == 0
            mask = 0x30 if common else 1 << stage
            require(base and base % 256 == 0 and view == (0x47554200 + version, 64, version, *identity,
                    slot, mask, base, end, 0, base, end, 0, 1, 0), f'wrong {name} UBO {block} view {view}')
            payload = words(base, length // 4)
            tail = tuple(map(bits, (1, 2, 3, 4 + index))) if block is None else (bits(block + 1),)
            require(payload[-len(tail):] == tail and not any(payload[:-len(tail)]),
                    f'wrong {name} UBO {block} contents ending in {payload[-4:]}')
            if common:
                shared.append((record, base))
                if len(shared) > 1:
                    continue
            spans.append((base, end))
    if layout == 'shared':
        require(len(shared) == 2 and shared[0] == shared[1], 'missing shared TCS/TES uniform snapshot')
    spans.sort()
    require(all(end <= start for (_, end), (start, _) in zip(spans, spans[1:])), 'overlapping capacity snapshots')


def capacity_textures(initial, satp, words, geometry, identity, allocations, writable):
    """Map each stage-local Mesa slot back to its GL unit and original read-only texel."""
    require(type(allocations) is list and len(allocations) == 80 and
            len({uint(address, 64) for address in allocations}) == 80, 'missing distinct GL texture allocations')
    require(not any(geometry[201:211]), 'unexpected compute sampler table in capacity draw')
    mapping = tuple(sum((first + n) << (7 * n) for n in range(4)) for first in range(0, 16, 4)) + (0,) * 4
    for index, stage in enumerate(STAGES):
        first = 181 + 10 * stage if stage < 3 else 226 + 10 * (stage - 3)
        root = geometry[first]
        require(root and geometry[first + 1:first + 10] == (0xffff, *mapping), f'wrong stage {stage} sampler map')
        resource = words(root, 32)
        require(resource[:8] == (0x47585202, 128, 1, *identity, stage, 16) and
                resource[18:27] == (0xffff, *mapping), f'wrong stage {stage} sampler root')
        for slot in range(16):
            unit = 32 + 16 * index + slot
            binding = words(resource[8] + 64 * slot, 16)
            image = words(resource[11] + 128 * binding[8], 32)
            sampler = words(resource[14] + 64 * binding[9], 16)
            require(binding[:8] == (0x47584202, 64, 1, *identity, stage, slot) and binding[10:12] == (0, 0)
                    and sampler[:12] == (0x47585301, 64, 1, *identity, binding[9], 0, 0, 1, 1, 0),
                    f'wrong GL unit {unit} binding or sampler {binding} {sampler}')
            level = words(image[19] + 128 * image[22], 32)
            address = level[12]
            extent = (address, address + 4, 0)
            require(image[:18] == (0x47584901, 128, 1, *identity, binding[8], 0, 3, 0, 0, 1, 1, 1, 1, *extent)
                    and image[23:28] == (1, 0, 1, 2, 3) and level[:19] == (
                        0x47584c01, 128, 1, *identity, image[22], 0, 0, *extent, address, 1, 1, 1, 1, 4, 0)
                    and level[24] == 4, f'wrong GL unit {unit} image or level {image} {level}')
            original = allocations[unit - 32]
            require(original and original % 4096 == 0 and physical(initial, satp, address, 4, 3) == original and
                    all(end <= original or start >= original + 4096 for start, end in writable) and
                    initial.read(original, 4) == bytes((unit, 0, 0, 255)),
                    f'wrong original read-only texel for GL unit {unit}')


def public_patch(initial, regs, context, row, code, writable, allocation, *,
                 bounded=True, selector=None, uniform_source=None, full_range=False, selector_stage=None,
                 fetch_stage=None, fragment_ubo=False, capacity=None, blocks=None, textures=None):
    satp = regs[0x14c]

    def words(address, count):
        return struct.unpack(f'<{count}I', initial.read(physical(initial, satp, address, count * 4, 3), count * 4))

    job = words(regs[0xf4], 128)
    require(job[:3] == (0x474e5108, 512, 3) and
            job[24:27] == (context, row['generation'], row['pass']) and
            all(job[i] == 1 for i in (17, 31, 34, 35, 40)) and job[36] == 2,
            'published GNQ lost its identity or domain')
    entry = words(job[28] + 64, 16)
    require(entry[:5] == (0, 0, row['pass'], 0, 3) and entry[6:10] == (0, 1, 0, 1) and
            entry[11] == 1, 'published GVM lost the patch ordinal')
    sequence = words(job[16], 512)
    require(sequence[:3] == (0x474e5408, 2048, 8) and sequence[16] == 1 and
            sequence[509] == entry[12], 'published GNT lost its patch range')
    require(sequence[32:37] == (1, 3, 3, 1, 1), 'published GNT lost scissor state')
    require(sequence[485:492] == (4, 4, bits(0.75), bits(0.25), 1, 0, 0),
            'published GNT lost viewport state')
    source = words(entry[12], 64)
    require(source[0] == 0x47565301 and source[22] == 1 and source[32:37] == (1, 0, 1, 0, 1),
            'published GVS lost the patch slice')
    draw = words(source[24], 512)
    require(draw[314:317] == (context, row['generation'], row['pass']),
            'published GND lost the original patch identity')
    geometry = words(job[37] + 64, 256)
    gng = words(geometry[12], 256)
    require(sum((fetch_stage is not None, fragment_ubo, selector is not None, capacity is not None)) <= 1,
            'conflicting public patch targets')
    target = None
    require(selector_stage is None or full_range, "selector fault requires full-range uniforms")
    require(not full_range or uniform_source is not None, 'fault retry requires the full original UBO')
    if uniform_source is not None and not fragment_ubo:
        require(selector == 1 and row['pass'] in (1, 2), 'unexpected uniform range draw')
        joint_uniform_source(initial, uniform_source, writable)
    if selector is not None:
        size = 32 if full_range else 16 * row['pass'] if uniform_source is not None else None
        ranges, selectors = joint_uniforms(
            words, (sequence[500], sequence[505], gng[24]),
            (context, row['pass'], row['generation']), selector, range_bytes=size)
        if full_range:
            target = (joint_uniform_line(initial, satp, ranges[0], writable) if selector_stage is None else
                      selector_line(initial, satp, ranges, selectors, selector_stage, writable))
    frame = words(job[21], 512)
    state = words(frame[292], 128)
    if capacity is not None:
        identity = context, row['pass'], row['generation']
        capacity_uniforms(words, (draw[507], sequence[500], sequence[505], gng[24], state[119]), identity, capacity, blocks)
        capacity_textures(initial, satp, words, geometry, identity, textures, writable)
    programs = []
    for pc, original in zip((draw[342], sequence[210], sequence[233], gng[16], state[54]), code, strict=True):
        require(0 < len(original) <= 2048 and not len(original) % 4 and not pc & 3,
                'invalid linked shader size or alignment')
        start = physical(initial, satp, pc, len(original), 11)
        require(initial.read(start, len(original)) == original, 'public patch RX code differs from the linked shader')
        programs.append((start, start + len(original)))
    if fragment_ubo:
        target = fragment_uniform_line(initial, satp, words, state[119], (context, row['pass'], row['generation']),
                                       uniform_source, writable, programs)
    if fetch_stage is not None:
        target = shader_fetch_line(programs, [*writable, (allocation, allocation + 4096)], fetch_stage)
    for i, image in enumerate(row['images']):
        offset = 210 + 12 * i
        require(frame[offset + 1:offset + 3] == (4, 4) and frame[offset + 6:offset + 9] == (256, 1, 1) and
                physical(initial, satp, frame[offset], 1024, 7) == image['allocation'] and
                any(start <= image['allocation'] and image['allocation'] + 1024 <= end for start, end in writable),
                'public patch lost an original four-sample attachment')
    vertex = vertex_line(initial, satp, draw, allocation, writable, bounded=bounded) if allocation is not None else None
    return vertex, target


def verify_public_patch_images(before, after, row, writable, *, rendered=False, shifted=False, fragment_ubo=False,
                               previous=None, capacity=None):
    require(not shifted or rendered, 'shifted patch must render')
    require(capacity is None or (rendered and not shifted and not fragment_ubo), 'invalid capacity draw')
    colors = capacity_colors(capacity) if capacity else ((19, 61, 127, 0) if fragment_ubo else (255, 0, 0, 255),) * 4
    verify_guards(before, after, [row], row, writable)
    if previous:
        for image in previous['images']:
            base = image['allocation']
            require(all(end <= base or start >= base + 4096 for start, end in writable),
                    'healthy retry claimed a failed attachment')
    for attachment, image in enumerate(row['images']):
        expected = bytearray(expected_image(attachment, pixel_mask=True, ordinary=True, rendered=False))
        if rendered:
            # A +1 NDC translation moves the left edge to window X = 2.
            for y in (1, 2):
                for x in range(2 if shifted else 1, 3):
                    for sample in range(4):
                        struct.pack_into('<4I', expected, ((4 * y + x) * 4 + sample) * 16,
                                         *colors[attachment])
        actual = after.read(image['allocation'], 4096)
        if actual != expected:
            offset = next(i for i in range(4096) if actual[i] != expected[i])
            start = offset & ~15
            changed = [i for i in range(64) if actual[i*16:i*16+16] != expected[i*16:i*16+16]]
            raise ValueError(f'wrong public patch MRT{attachment} samples or guard bytes at byte {offset}: '
                             f'got {actual[start:start+16].hex()}, expected {expected[start:start+16].hex()}, '
                             f'differing sample indices {changed}')
