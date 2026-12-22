"""Check protected GLES fragment image or buffer draws against the original Linux pages."""
import json
import struct

from native_sample_owner_oracle import (GALLIUM_SAMPLE_IDENTITY, ROOT, catalog_fields, field, fields,
    gl_uniform_snapshot, original_gem, public_gl_draw_completion, public_gl_draw_inputs, public_gl_sample_job,
    public_multisample_writable, require)
from owner_resource_contract import SAMPLE_JOINT_BUFFER_PROFILE, SAMPLE_JOINT_RESOURCE_PROFILE


def fragment_buffer_views(initial, space, writable, root, buffers, *, robust=False):
    """Walk the read-only GIR2 publication and all five original buffer views."""
    ident = GALLIUM_SAMPLE_IDENTITY
    bindings, views = buffers['bindings'], buffers['views']
    require(root and root % 64 == 0 and len(views) == 5 and all(type(i) is int for i in bindings) and
            sorted(bindings) == [0, 1, 2, 3], 'missing GLES fragment buffer views or linked block indices')
    publication = struct.unpack('<16I', space.read(root, 64))
    storage, counter = publication[12], publication[14]
    version = 2 if robust else 1
    require(publication == (0x47495202, 64, 2, *ident, 1, 0, 0, 0, 0, version, root + 64, version, root + 320, 0),
            'invalid GLES fragment GIR2 publication')
    private = space.physical(root, 384)
    require(all(end <= private or start >= private + 384 for start, end in writable),
            'GIR2 must be private read-only memory')
    bases = []
    pages = set()
    # Device slots follow the linked resource index, independent of the
    # source declaration order and of the application's GL binding points.
    counter_tail = (0, 12) if robust else (12, 0)
    seeds = ((5,), (11,), (2,), (7,), (1, 9, 11, 3, 14, 6, *counter_tail))
    for index, binding in enumerate([*bindings, 4]):
        seed = seeds[binding]
        address = counter if index == 4 else storage + 64 * index
        offset = 16 if index == 4 else 256
        length = 32 if binding == 1 and not robust else 16
        if binding == 4:
            length = 28 if robust else 32
        view = views[index]
        page, size = original_gem(initial, view['allocation'])
        write = binding in (1, 4)
        require(view['offset'] == offset and view['bytes'] == length and size == 4096 and page not in pages,
                'changed or aliased fragment storage view')
        pages.add(page)
        record = struct.unpack('<16I', space.read(address, 64))
        base = record[10]
        line = base & ~63
        require(record == (0x47534201, 64, 1, *ident, index % 4, 1, 1, int(write), base,
                           base + length, 0, line, line + 64, 0) and
                space.physical(base, length, writable=write) == page + offset,
                'wrong original fragment binding, permissions or descriptor bounds')
        if write:
            public_multisample_writable(space, writable, base, base + length)
        else:
            require(all(end <= page or start >= page + size for start, end in writable),
                    'read-only SSBO has write authority')
        expected = bytearray(b'\xa5' * 320)
        struct.pack_into(f'<{len(seed)}I', expected, offset, *seed)
        require(initial.read(page, 320) == expected, 'wrong original GLES fragment buffer contents')
        bases.append(page + offset)
    return bases[bindings.index(1)], bases[4]


def check_fragment_results(pixels, output, counter, *, robust=False):
    # The storage unit and the counter arbitrate independently. Neither the
    # raster order nor a common permutation across the two units is required.
    delta = 606 if robust else 599
    require(len(pixels) == 4 and all(p[0] == delta for p in pixels) and
            sorted(p[1] for p in pixels) == [11 + delta * i for i in range(4)] and sorted(p[2] for p in pixels) == [0, 1, 2, 3],
            'wrong SSBO load or duplicate/missing fragment atomic result')
    # Check the return values separately. Increments return the prior value,
    # decrements the new value and read-only counter words must remain intact.
    expected = ([1, 2, 3, 4], [5, 6, 7, 8], [11] * 4, [3, 4, 5, 6], [10, 11, 12, 13], [6] * 4,
                [0] * 4 if robust else [12, 13, 14, 15])
    for index, values in enumerate(expected):
        require(sorted((p[3] >> (4 * index)) & 15 for p in pixels) == values,
                f'wrong return values from fragment counter {index}')
    tail = (4, 12) if robust else (16, 4)
    require(all(p[3] >> 28 == 0 for p in pixels) and counter == (5, 5, 11, 7, 10, 6, *tail),
            'wrong fragment atomic counter result')
    require(output[0] == 11 + 4 * delta and all(output[1 + p[2]] ==
            (0xa5a5a5a5 if robust and p[2] == 3 else p[1]) for p in pixels),
            'fragment SSBO stores disagree with RGBA32UI results')


def image_contents(binding, layer=0):
    """Original level-one GL_RGBA32UI texels, before execution."""
    return struct.pack('<64I', *(0x81000000 + (layer << 20) + (binding << 16) + (p << 8) + c
                                for p in range(16) for c in range(4)))


def check_image_neighbors(page, binding, layers=1, *, volume=False):
    """Each mip contains all its array planes, with rows aligned to 64 bytes."""
    upper = 4608 if volume else 1280 * layers
    for offset, width, seed, count in ((0, 8, 0x42000000, 4 if volume else layers),
                                       (upper, 2, 0x63000000, 1 if volume else layers)):
        pitch = max(64, width * 16)
        for z in range(count):
            for y in range(width):
                row = offset + (z * width + y) * pitch
                expected = tuple(seed + (z << 20) + (binding << 16) + ((y * width + x) << 8) + c
                                 for x in range(width) for c in range(4))
                require(struct.unpack_from(f'<{4 * width}I', page, row) == expected,
                        'wrong original neighboring image level')


def check_image_operations(program, *, robust, layered=False, atomic=False, float_exchange=False, cube=False, combined=False, stores=False):
    resources = [word for (word,) in struct.iter_unpack('<I', program) if word & 0x7f == 0x2b]
    operations = [word >> 26 for word in resources]
    if combined:
        storage_ops = sorted((word >> 26, (word >> 12) & 7) for word in resources
                             if word >> 26 in (14, 15, 16, 24, 25, 26))
        expected = [(14, 0), (16, 0), (24, 0), (25, 1)] if stores else [(15, 0)]
        require(storage_ops == sorted(expected * 4), 'wrong combined fragment storage operations')
    axes = sorted((word >> 12) & 7 for word in resources if word >> 26 == 27)
    atomics = [(word >> 12) & 7 for word in resources if word >> 26 == 23]
    expected_atomics = [0] * 6 if float_exchange else [0, 1, 1, 1, 1, 2, 3, 4, 5, 6, 7, 7]
    require(sorted(atomics) == (expected_atomics if atomic else []), 'wrong fragment image atomics')
    if atomic:
        require(not axes and operations.count(9) == 3 and 10 not in operations, 'unexpected atomic draw accesses')
        return
    require(axes == ([1, 2, 3] if layered and not cube else [1, 2] if robust else []), 'wrong fragment image size axes')
    # Three source reads and one destination store, plus the missed coordinates.
    require((operations.count(9), operations.count(10)) == ((3, 1) if combined else (6, 4) if cube else (5, 3) if layered else (7, 5) if robust else (4, 2)),
            'missing fragment image load or store')


OUTPUT_SEEDS = (7, 19, 43, 101)


def combined_storage(initial, space, writable, root, views, *, stores=False, robust=False):
    require(len(views) == 4, 'expected four linked storage blocks')
    for slot, (view, seed) in enumerate(zip(views, OUTPUT_SEEDS)):
        length = 4 * (slot + 1) if robust else 32 if stores else 16
        page, size = original_gem(initial, view['allocation'])
        record = struct.unpack('<16I', space.read(root + 64 + 64 * slot, 64))
        base = record[10]
        require(size == 4096 and view['offset'] == 256 and view['bytes'] == length and not base & 63 and
                record == (0x47534201, 64, 1, *GALLIUM_SAMPLE_IDENTITY, slot, 1, 1, int(stores), base,
                           base + length, 0, base, base + 64, 0),
                'wrong combined draw SSBO binding, permissions or extent')
        if stores:
            require(public_multisample_writable(space, writable, base, base + length) == (page + 256, page + 256 + length),
                    'combined store does not target the original block')
        else:
            require(space.physical(base, length) == page + 256 and
                    all(end <= page or start >= page + size for start, end in writable),
                    'combined read-only block was replaced or granted writes')
        require(initial.read(page, 320) == bytes([0xa5]) * 256 + struct.pack('<I', seed) + bytes([0xa5]) * 60,
                'wrong combined draw SSBO data or guard')


def combined_store_results(slot, pixels, words, *, robust=False):
    """Recover the independent atomic ordering of this block from its color output."""
    seed = OUTPUT_SEEDS[slot]
    require(len(pixels) == 4 and len(words) == 5 and words[0] == seed + 4, 'wrong combined atomic sum')
    values = []
    tickets = []
    for pixel, p in zip(pixels, (5, 6, 9, 10)):
        ticket = pixel[0] - (0x81030000 + (p << 8))
        vector = tuple(component - ticket for component in pixel)
        expected = 0xa5a5a5a5 if robust and ticket % 4 >= slot else vector[slot]
        require(words[1 + ticket % 4] == expected, 'indexed SSBO store does not match its color')
        tickets.append(ticket)
        values.append(vector)
    require(sorted(tickets) == list(range(seed, seed + 4)), 'lost or duplicate combined atomic return')
    return values


def fragment_image_views(initial, space, writable, root, views, *, robust=False, target=0, atomic=False, atomic_format=14,
                         storage=None, stores=False):
    """Match the immutable image table to independently identified source GEMs."""
    require(root and root % 64 == 0 and len(views) == 4, 'missing fragment image table')
    version = 1 if storage is None else 2
    table = root + (64 if storage is None else 320)
    buffers = (0, 0, 0, 0, 0) if storage is None else (2 if robust else 1, root + 64, 0, 0, 0)
    ident = GALLIUM_SAMPLE_IDENTITY
    require(struct.unpack('<16I', space.read(root, 64)) ==
            (0x47495200 + version, 64, version, *ident, 1, 1, table, table + 1024, 0, *buffers),
            'invalid GLES fragment image publication')
    extent = table + 1024 - root
    private = space.physical(root, extent)
    require(all(end <= private or start >= private + extent for start, end in writable),
            'fragment image metadata must be private read-only memory')
    if storage is not None:
        combined_storage(initial, space, writable, root, storage, stores=stores, robust=robust)
    volume = target == 3
    cube = target == 2
    layers = 6 if cube else 2 if target else 1
    length = 256 * layers
    contents = [b''.join(image_contents(i, z) for z in range(layers)) for i in range(4)]
    pages = {}
    for unit, view in enumerate(views):
        page, size = original_gem(initial, view['allocation'])
        scalar = atomic and view['offset'] == 512
        offset = 512 if scalar else 4096 if volume else 1024 * layers
        require(size == (12288 if cube else 8192 if volume else 4096) and page not in pages.values() and view['offset'] == offset and view['bytes'] == length,
                'wrong original fragment mip view')
        data = initial.read(page + offset, length)
        if scalar:
            binding = 1
            check_atomic_mips(initial.read(page, size))
        else:
            require(data in contents and (not atomic or data != contents[1]), 'wrong original fragment image contents')
            binding = contents.index(data)
        if robust and not scalar:
            check_image_neighbors(initial.read(page, size), binding, layers, volume=volume)
        require(binding not in pages, 'repeated original fragment image binding')
        pages[binding] = page
        write = binding == 1
        record = struct.unpack('<64I', space.read(table + unit * 256, 256))
        base = record[25]
        fmt = atomic_format if scalar else 26
        expected = (0x47495501, 256, 1, *ident, unit, 1, 1, 2, int(not write or scalar), int(write),
                    fmt, fmt, 1, 1, 1, 1, int(bool(target)), 0, target, 1, base, base + length, 0, base,
                    4, 4, 2 if volume else 1, 2 if target == 1 else 1, 64, 0,
                    256 if volume else 0, 0, 256 if target in (1, 2) else 0, 0, 0, 4 if scalar else 16) + (0,) * 26
        require(record == expected and space.physical(base, length, writable=write) == page + offset,
                'wrong GIU1 stage, access, level, format, pitch, bounds or original backing')
        if write:
            public_multisample_writable(space, writable, base, base + length)
        else:
            require(all(end <= page or start >= page + size for start, end in writable),
                    'read-only image has write authority')
    if atomic:
        return pages[1] + 512
    return pages[1] + offset + (layers - 1) * 256


def check_atomic_mips(page):
    for offset, width, seed in ((0, 8, 0x42010000), (512, 4, 0x81010000), (768, 2, 0x63010000)):
        for y in range(width):
            row = struct.unpack_from(f'<{width}I', page, offset + 64 * y)
            require(row == tuple(seed + ((y * width + x) << 8) for x in range(width)),
                    'wrong original atomic mip')


def check_float_exchanges(pixels, output):
    """Each returned corner value must identify its unique predecessor."""
    require(len(pixels) == 4, 'expected four float exchange results')
    successors = {}
    for pixel, p in zip(pixels, (5, 6, 9, 10)):
        require(pixel[:2] == (0x81010000 + 256 * p, 0) and pixel[3] == 0x80000000,
                'wrong R32F old bits, missed exchange or negative zero')
        require(struct.unpack_from('<I', output, 64 * (p // 4) + 4 * (p % 4))[0] == 0x3f820000 + 256 * p,
                'wrong R32F center replacement')
        require(pixel[2] not in successors, 'duplicate R32F predecessor')
        successors[pixel[2]] = 0x3f830000 + 256 * p
    current = 0x81010000
    while current in successors:
        current = successors.pop(current)
    require(not successors and struct.unpack_from('<I', output)[0] == current,
            'disconnected R32F exchanges or wrong final corner')


def check_atomic_results(pixels, output):
    require(len(pixels) == 4, 'expected four atomic results')
    tickets = []
    winners = []
    for pixel, p in zip(pixels, (5, 6, 9, 10)):
        seed = 0x81000000 + (p << 8)
        require(pixel[:2] == (seed + 0x10000, 0), 'wrong atomic old value or source')
        tickets.append(pixel[2] ^ (seed + 0x20000))
        if pixel[3] == 0x81010f00:
            winners.append(seed + 0x30000)
        require(struct.unpack_from('<I', output, 64 * (p // 4) + 4 * (p % 4))[0] == ((seed + 0x10000) ^ 0xdeadbeef),
                'wrong atomic exchange result')
    require(sorted(tickets) == list(range(0x81010000, 0x81010004)) and
            struct.unpack_from('<I', output)[0] == 0x81010004, 'lost or duplicate contended add')
    require(len(winners) == 1 and all(pixel[3] in (0x81010f00, winners[0]) for pixel in pixels) and
            struct.unpack_from('<I', output, 204)[0] == winners[0], 'inconsistent compare-and-swap winner')


def check_fragment_image_results(pixels, output, *, robust=False, layered=False, cube=False):
    require(len(pixels) == 4, 'expected four active fragment pixels')
    last = 5 if cube else int(layered)
    expected = bytearray(image_contents(1, last))
    dimensions = (4, 4, 2, 0) if layered and not cube else (4, 4, 0, 0) if robust else (0, 0, 0, 0)
    planes = (last, 0, last, last)
    for pixel, p in zip(pixels, (5, 6, 9, 10)):
        values = tuple(0x81000000 + (planes[c] << 20) + (binding << 16) + (p << 8) + c + dimensions[c]
                       for c, binding in enumerate((3, 0, 2, 3)))
        require(pixel == values, 'fragment image loads differ from the independent texel coordinates')
        struct.pack_into('<4I', expected, p * 16, *values)
    require(output == expected, 'fragment image stores or untouched border differ')


def fragment_profile(resource_bounds, robust):
    """The model may support bounds even when the application did not request them."""
    require(type(resource_bounds) is bool and (resource_bounds or not robust),
            'robust fragment resources require the combined bounds model')
    return SAMPLE_JOINT_RESOURCE_PROFILE if resource_bounds else SAMPLE_JOINT_BUFFER_PROFILE


def volume_color_offset(page):
    """A 4x4x4 RGBA32UI volume with 64-byte rows, rendered at mip 1, Z=1."""
    require(len(page) == 4096, 'wrong volume color allocation')
    for level, offset in enumerate((0, 1024, 1280)):
        side = 4 >> level
        for z in range(side):
            for y in range(side):
                row = z * side + y
                base = 0x75000000 + (level << 16) + 4 * row * side
                expected = (bytes(32) if (level, z) == (1, 1) else
                            struct.pack(f'<{4 * side}I', *range(base, base + 4 * side)))
                start = offset + row * 64
                require(page[start:start + len(expected)] == expected,
                        f'wrong volume color contents at mip {level}, Z={z}, Y={y}')
    return 1024 + 128


def verify_fragment_draw(initial, returned, description, programs, capture_data, observed_profile,
                         *, images, robust, owner_profile, target=0, atomic=False, atomic_format=14, combined=False, stores=False):
    float_exchange = atomic and atomic_format == 29
    require(not stores or (combined and images), 'invalid combined store mode')
    command, space, job, get, writable = public_gl_sample_job(initial, description, capture_data,
        observed_profile, 1, owner_profile=owner_profile,
        samples=1, draw_height=2, draw_width=2)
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
        (4, 0, 15 if combined else 1, 1, 0, 0, 1 if images and not combined else 2, *GALLIUM_SAMPLE_IDENTITY), 'wrong typed fragment resource state')
    vertices = struct.pack('<12f', -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
    short_buffers = robust and not images
    if short_buffers:
        vertices = struct.pack('<12i', -1, -1, 0, 0, 3, -1, 0, 0, -1, 3, 0x010101, 0)[:43]
    if robust:
        require(vertex('INPUT_VERSION') == 0x82, 'missing bounded input-v2 vertex policy')
    public_gl_draw_inputs(initial, space, writable, description, programs, vertex,
                          field(state, catalog, 'fragment.shaderPc'), vertices, vertex_offset=0,
                          attr_format=13 if short_buffers else 0, short_vertex_bytes=5 if short_buffers else 0)
    if short_buffers:
        uniform = field(state, catalog, 'fragment.uniforms.address')
        table = uniform + 64
        end = table + 24 * 64
        require(struct.unpack('<16I', space.read(uniform, 64)) ==
                (0x47555281, 64, 0x81, *GALLIUM_SAMPLE_IDENTITY, 1, 1, 0, 0,
                 table, end & 0xffffffff, end >> 32, 0, 0, 0),
                'wrong bounded fragment uniform root')
        private = gl_uniform_snapshot(space, table, 0, 1, 4)
        require(initial.read(private, 4) == struct.pack('<I', 7) and
                all(b <= private or a >= private + 4 for a, b in writable),
                'short fragment block lost its read-only X component')
    root = field(state, catalog, 'image.address')
    if images:
        check_image_operations(programs[1], robust=robust and not combined, layered=bool(target),
                               cube=target == 2, atomic=atomic, float_exchange=float_exchange, combined=combined, stores=stores)
        result = fragment_image_views(initial, space, writable, root, description['image_views'],
                                      robust=robust, target=target, atomic=atomic, atomic_format=atomic_format,
                                      storage=description['storage'] if combined else None, stores=stores)
    else:
        result, counter = fragment_buffer_views(initial, space, writable, root, description['buffers'], robust=robust)
    colors = description['colors']
    require(len(colors) == (4 if combined else 1), 'wrong GLES integer renderbuffer count')
    if combined:
        allocations = colors + [v['allocation'] for v in description['storage'] + description['image_views']]
        require(len({original_gem(initial, a)[0] for a in allocations}) == 12, 'aliased combined outputs')
    allowed = []
    for slot, allocation in enumerate(colors):
        color, size = original_gem(initial, allocation)
        if target == 3:
            color += volume_color_offset(initial.read(color, size))
        color_fields = f'FRAME_IMAGE_PIXELS_COLORS_COLORS{slot}_'
        view = f'FRAME_IMAGE_VIEWS{slot}_'
        require(field(state, catalog, f'fragment.colorTypes[{slot}]') == 1 and
                tuple(get(color_fields + name) for name in ('ENABLED', 'FORMAT', 'CHANNELMASK', 'LOADOP')) == (1, 26, 15, 0)
                and tuple(get(view + name) for name in ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'READABLE',
                    'WRITABLE', 'STORE')) == (2, 2, 64, 1, 1, 1) and size >= 96 and
                public_multisample_writable(space, writable, get(view + 'BASE'), get(view + 'LIMIT')) ==
                (color, color + 96) and all(initial.read(color + row, 32) == bytes(32) for row in (0, 64)),
                'wrong original GLES RGBA32UI renderbuffer')
        allowed.extend(((color, color + 32), (color + 64, color + 96)))
        if stores:
            page, _ = original_gem(initial, description['storage'][slot]['allocation'])
            allowed.append((page + 256, page + (260 + 4 * slot if robust else 276)))
        if returned is None:
            continue
        pixels = [struct.unpack('<4I', returned.read(color + offset, 16)) for offset in (0, 16, 64, 80)]
        if stores:
            pixels = combined_store_results(slot, pixels, struct.unpack('<5I', returned.read(page + 256, 20)), robust=robust)
        elif combined:
            pixels = [tuple(word - OUTPUT_SEEDS[slot] for word in pixel) for pixel in pixels]
        if float_exchange:
            check_float_exchanges(pixels, returned.read(result, 256))
        elif atomic:
            check_atomic_results(pixels, returned.read(result, 256))
        elif images:
            check_fragment_image_results(pixels, returned.read(result, 256), robust=robust and not combined, layered=bool(target), cube=target == 2)
        else:
            check_fragment_results(pixels, struct.unpack('<5I', returned.read(result, 20)),
                                   struct.unpack('<8I', returned.read(counter, 32)), robust=robust)
    if atomic:
        allowed.append((result, result + 4))
        if not float_exchange:
            allowed.append((result + 204, result + 208))
        allowed.extend((result + offset, result + offset + 8) for offset in (68, 132))
    elif images:
        # Only the center 2x2 texels may change. Keep level zero and the border intact.
        allowed.extend((result + offset, result + offset + 32) for offset in (80, 144))
    else:
        allowed.extend(((result, result + (16 if robust else 20)), (counter, counter + 8),
                        (counter + 12, counter + 20), (counter + 24, counter + (28 if robust else 32))))
    public_gl_draw_completion(initial, returned, command, space, job, get, vertex, writable, allowed)
    return command
