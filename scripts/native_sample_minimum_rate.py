"""Original minimum-sample-rate triangle image, GNY2 and physical guards."""
import struct

from native_sample_graphics_gny2_oracle import completion_words, record_layout, values, verify_words
from native_sample_graphics_recipe import verify_records
from native_sample_graphics_source_oracle import Space, original, require, uint
from native_sample_owner_oracle import capture, verify_guards
from owner_resource_contract import SAMPLE_INTERPOLATION_PROFILE

CASES = {'1x-min3': (1, 3), '2x-min3': (2, 3), '4x-min1': (4, 1), '4x-min2': (4, 2)}
IDENTITY = (1, 11, 13)


def expected_image(samples, minimum):
    locations = {1: ((.5, .5),), 2: ((.25, .25), (.75, .75)),
                 4: ((.25, .25), (.75, .25), (.25, .75), (.75, .75))}[samples]
    sampled = samples > 1 and minimum > 1
    image = bytearray()
    for y in range(4):
        for x in range(4):
            for dx, dy in locations:
                # The triangle covers x + 2*y < 4 in window coordinates.
                # Each position is away from a top-left coverage tie.
                if x + dx + 2 * (y + dy) < 4:
                    px, py = (dx, dy) if sampled else (.5, .5)
                    # The linked varying copies clip-space YZWX at W=1.
                    color = ((y + py) / 2 - 1, 0, 1, (x + px) / 2 - 1)
                else:
                    color = (0, 0, 0, 0)
                image.extend(struct.pack('<4f', *color))
    return bytes(image)


def verify(initial, returned, description, programs, capture_data, observed_profile, *, case):
    samples, minimum = CASES[case]
    space = Space(initial, description)
    verify_records(space, description, minimum_rate=(samples, minimum))
    command, registers, writable = capture(capture_data, observed_profile,
                                          owner_profile=SAMPLE_INTERPOLATION_PROFILE)
    require(registers.get(0xf4) == description['jobVA'] and
            registers.get(0x14c) == registers.get(0x150) == description['satp'],
            'minimum-rate enqueue changed the original job or address space')
    seen = {}
    for code, view in zip(programs, description['programs'], strict=True):
        require(type(code) is bytes and 0 < len(code) <= 2048 and len(code) % 4 == 0,
                'wrong original minimum-rate program length')
        require(tuple(uint(word) for word in view['words']) == struct.unpack(f'<{len(code) // 4}I', code),
                'source-plan words differ from the compiled original')
        require(original(initial, view, len(code), 0, seen) == code,
                'original GEM differs from the compiled minimum-rate program')
        require(space.read(view['privateVA'], len(code), executable=True) == code,
                'private RX differs from the original minimum-rate program')

    vertex = description['vertexInput']
    triangle = struct.pack('<12f', -1, -1, 0, 1, 1, -1, 0, 1, -1, 0, 0, 1)
    require(original(initial, vertex, 48, 0, seen) == triangle and
            space.physical(vertex['viewVA'], 48) == vertex['allocationPhysical'],
            'original triangle or readonly vertex mapping changed')

    resources = {(v['role'], v['index']): v for v in description['resources']}
    image = expected_image(samples, minimum)
    # A single unclipped triangle publishes one 23-line record and one
    # 16-byte tile reference after the 32-byte page header.
    roles = [(resources[1, 0], len(image), len(image), 64),
             (resources[3, 0], 4096, 64 * record_layout()[1], 0),
             (resources[5, 0], 64, 64, 0), (resources[4, 0], 4096, 48, 0),
             *((resources[6, engine], 49152, 49152, 0) for engine in range(4)),
             (description['vertexScratch'], 75 * 512, 75 * 512, 0),
             (description['completion'], 16384, 16384, 0)]
    allowed, allocations = [], []
    for view, size, write_bytes, offset in roles:
        data = original(initial, view, size, offset, seen)
        base = uint(view['allocationPhysical'])
        physical = space.physical(view['viewVA'], size, writable=True)
        require(physical == base + offset and data == bytes([0xa5]) * size,
                'minimum-rate write view or initial guard pattern changed')
        allowed.append((physical, physical + write_bytes))
        allocations.append((base, base + uint(view['allocationBytes'])))
    require(sorted(writable) == sorted(allocations), 'kernel capture widened or dropped a writable GEM')
    color_start = allowed[0][0]
    completion_start = allowed[-1][0]
    if returned is not None:
        actual = returned.read(color_start, len(image))
        for index, (got, want) in enumerate(zip(struct.iter_unpack('<4I', actual),
                                                struct.iter_unpack('<4I', image), strict=True)):
            require(got == want, f'{case} pixel {index // samples} sample {index % samples}: {got} != {want}')
        verify_words(returned.read(completion_start, 16384),
                     completion_words(values(command, IDENTITY[0], parts=1, samples=samples)),
                     label='minimum sample rate')
        verify_guards(initial, returned, allowed)
    return command
