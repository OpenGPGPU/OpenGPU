"""Check a protected GLES fragment SSBO/counter draw against the original Linux pages."""
import json
import struct

from native_sample_owner_oracle import (GALLIUM_SAMPLE_IDENTITY, ROOT, catalog_fields, field, fields,
    original_gem, public_gl_draw_completion, public_gl_draw_inputs, public_gl_sample_job,
    public_multisample_writable, require)
from owner_resource_contract import SAMPLE_JOINT_BUFFER_PROFILE


def fragment_buffer_views(initial, space, writable, root, views):
    """Walk the read-only GIR2 publication and all three original storage windows."""
    ident = GALLIUM_SAMPLE_IDENTITY
    require(root and root % 64 == 0 and len(views) == 3, 'missing GLES fragment buffer views')
    publication = struct.unpack('<16I', space.read(root, 64))
    storage, counter = publication[12], publication[14]
    require(publication == (0x47495202, 64, 2, *ident, 1, 0, 0, 0, 0, 1, root + 64, 1, root + 320, 0)
            and not any(space.read(storage + 128, 128)), 'invalid GIR2 root or nonempty unused SSBO descriptor')
    private = space.physical(root, 384)
    require(all(end <= private or start >= private + 384 for start, end in writable),
            'GIR2 must be private read-only memory')
    bases = []
    pages = set()
    # Mesa indexes the shader's active blocks in declaration order. GL SSBO
    # bindings 3 and 1 become device slots 0 and 1. The counter has its own table.
    for index, (address, offset, length, seed, relative) in enumerate((
            (storage, 256, 16, 7, 0), (storage + 64, 256, 32, 11, 0), (counter, 16, 32, 0, 12))):
        view = views[index]
        page, size = original_gem(initial, view['allocation'])
        write = index != 0
        require(view['offset'] == offset and view['bytes'] == length and size == 4096 and page not in pages,
                'changed or aliased fragment storage view')
        pages.add(page)
        record = struct.unpack('<16I', space.read(address, 64))
        base = record[10]
        line = base & ~63
        require(record == (0x47534201, 64, 1, *ident, int(index == 1), 1, 1, int(write), base,
                           base + length, 0, line, line + 64, 0) and
                space.physical(base, length, writable=write) == page + offset,
                'wrong original fragment binding, permissions or descriptor bounds')
        if write:
            public_multisample_writable(space, writable, base, base + length)
        else:
            require(all(end <= page or start >= page + size for start, end in writable),
                    'read-only SSBO has write authority')
        expected = bytearray(b'\xa5' * 320)
        struct.pack_into('<I', expected, offset + relative, seed)
        require(initial.read(page, 320) == expected, 'wrong original GLES fragment buffer contents')
        bases.append(page + offset + relative)
    return bases[1:]


def check_fragment_results(pixels, output, counter):
    # The storage unit and the counter arbitrate independently. Neither the
    # raster order nor a common permutation across the two units is required.
    require(len(pixels) == 4 and all(p[0] == 7 and p[3] == 1 for p in pixels) and
            sorted(p[1] for p in pixels) == [11, 18, 25, 32] and sorted(p[2] for p in pixels) == [0, 1, 2, 3],
            'wrong SSBO load or duplicate/missing fragment atomic result')
    require(counter == 4 and output[0] == 39 and all(output[1 + p[2]] == p[1] for p in pixels),
            'fragment SSBO stores or counter disagree with RGBA32UI results')


def verify_fragment_buffers(initial, returned, description, programs, capture_data, observed_profile):
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data,
        observed_profile, 1, owner_profile=SAMPLE_JOINT_BUFFER_PROFILE, samples=1, draw_height=2, draw_width=2)
    draw = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    draw_fields = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    catalog = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(draw, draw_fields, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    require(tuple(field(state, catalog, name) for name in (
        'fragment.version', 'fragment.sampleMode', 'fragment.colorMask', 'fragment.colorTypes[0]',
        'fragment.resources.version', 'fragment.resources.address', 'image.version',
        'fragment.identity.context', 'fragment.identity.pass', 'fragment.identity.generation')) ==
        (4, 0, 1, 1, 0, 0, 2, *GALLIUM_SAMPLE_IDENTITY), 'wrong typed fragment state for a buffer-only draw')
    vertices = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    public_gl_draw_inputs(initial, space, writable, description, programs, vertex,
                          field(state, catalog, 'fragment.shaderPc'), vertices, vertex_offset=0)
    result, counter = fragment_buffer_views(initial, space, writable, field(state, catalog, 'image.address'),
                                            description['buffers'])
    require(len(description['colors']) == 1, 'expected one original GLES integer renderbuffer')
    color, size = original_gem(initial, description['colors'][0])
    target = 'FRAME_IMAGE_PIXELS_COLORS_COLORS0_'
    view = 'FRAME_IMAGE_VIEWS0_'
    require(tuple(get(target + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) == (1, 26, 15, 0)
            and tuple(get(view + name) for name in ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE',
                'WRITABLE', 'STORE')) == (2, 2, 64, 1, 1, 1) and size >= 96 and
            public_multisample_writable(space, writable, get(view + 'BASE'), get(view + 'LIMIT')) ==
            (color, color + 96) and all(initial.read(color + row, 32) == bytes(32) for row in (0, 64)),
            'wrong original GLES RGBA32UI renderbuffer')
    if returned is not None:
        pixels = [struct.unpack('<4I', returned.read(color + offset, 16)) for offset in (0, 16, 64, 80)]
        check_fragment_results(pixels, struct.unpack('<5I', returned.read(result, 20)),
                               struct.unpack('<I', returned.read(counter, 4))[0])
    # Neither row padding nor the other seven counter words are shader outputs.
    allowed = [(color, color + 32), (color + 64, color + 96), (result, result + 20), (counter, counter + 4)]
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command
