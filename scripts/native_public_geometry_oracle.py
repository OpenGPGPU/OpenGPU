"""Check public GLES PATCHES against the original command, programs and RAM."""
import struct

from compute_owner_protocol import uint
from five_stage_frame_oracle import bits
from native_graphics_uniform_oracle import require
from native_joint_geometry_live_oracle import physical, verify_guards
from native_joint_geometry_mesa_oracle import expected_image

POSITIONS = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)


def vertex_line(initial, satp, draw, allocation, writable):
    """Resolve a real, in-range position fetch before arming a read error."""
    allocation = uint(allocation, 64)
    base = draw[185]
    require(draw[0] == 0x474e4401 and draw[35:38] == (1, 0, 4) and draw[42:45] == (1, 0, 0) and
            draw[186:190] == (0, base + len(POSITIONS), 0, 16) and draw[311:314] == (3, 0, 0) and
            draw[317] == draw[322] == 0 and draw[325:328] == (1, 0, 0x82),
            'bounded PATCHES lost its three original float positions or exact vertex range')
    line = physical(initial, satp, base, 64, 3)
    require(line == allocation and line and not line & 4095 and
            any(start == line and end == line + 4096 for start, end, _ in initial.ranges) and
            initial.read(line, len(POSITIONS)) == POSITIONS and
            all(end <= line or start >= line + 4096 for start, end in writable),
            'vertex input is not the original isolated read-only GEM')
    return line


def public_patch(initial, regs, context, row, code, writable, allocation):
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
    frame = words(job[21], 512)
    state = words(frame[292], 128)
    for pc, original in zip((draw[342], sequence[210], sequence[233], gng[16], state[54]), code, strict=True):
        require(0 < len(original) <= 2048 and not len(original) % 4 and not pc & 3 and
                initial.read(physical(initial, satp, pc, len(original), 11), len(original)) == original,
                'public patch RX code differs from the linked shader')
    for i, image in enumerate(row['images']):
        offset = 210 + 12 * i
        require(frame[offset + 1:offset + 3] == (4, 4) and frame[offset + 6:offset + 9] == (256, 1, 1) and
                physical(initial, satp, frame[offset], 1024, 7) == image['allocation'] and
                any(start <= image['allocation'] and image['allocation'] + 1024 <= end for start, end in writable),
                'public patch lost an original four-sample attachment')
    return vertex_line(initial, satp, draw, allocation, writable) if allocation is not None else None


def verify_public_patch_images(before, after, row, writable, *, rendered=False, previous=None):
    verify_guards(before, after, [row], row, writable)
    if previous:
        for image in previous['images']:
            base = image['allocation']
            require(all(end <= base or start >= base + 4096 for start, end in writable),
                    'healthy retry claimed a failed attachment')
    for attachment, image in enumerate(row['images']):
        expected = bytearray(expected_image(attachment, pixel_mask=True, ordinary=True, rendered=False))
        if rendered:
            # A full-viewport triangle covers every sample of the central 2x2 scissor.
            for y in (1, 2):
                for x in (1, 2):
                    for sample in range(4):
                        struct.pack_into('<4I', expected, ((4 * y + x) * 4 + sample) * 16, 255, 0, 0, 255)
        actual = after.read(image['allocation'], 4096)
        if actual != expected:
            offset = next(i for i in range(4096) if actual[i] != expected[i])
            start = offset & ~15
            changed = [i for i in range(64) if actual[i*16:i*16+16] != expected[i*16:i*16+16]]
            raise ValueError(f'wrong public patch MRT{attachment} samples or guard bytes at byte {offset}: '
                             f'got {actual[start:start+16].hex()}, expected {expected[start:start+16].hex()}, '
                             f'differing sample indices {changed}')
