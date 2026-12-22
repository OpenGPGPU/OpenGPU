#!/usr/bin/env python3
"""CPU parser/MMIO/receipt tests; no shader or generated RTL executes."""
import copy
import json
import os
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile
import unittest

import native_sample_owner_protocol as protocol
from native_joint_geometry_live_oracle import CHECKED_TEXTURE_PROFILE, SAMPLE_INPUT_PROFILE
from owner_resource_contract import (SAMPLE_PROFILE, SAMPLE_COVERAGE_PROFILE, SAMPLE_INTERPOLATION_PROFILE,
    SAMPLE_RASTER_MASK_PROFILE, SAMPLE_PIXEL_MASK_PROFILE, SAMPLE_CENTER_COVERAGE_PROFILE, IMAGE_FLOAT_PROFILE,
    SAMPLE_JOINT_GEOMETRY_PROFILE, SAMPLE_JOINT_DITHER_PROFILE, SAMPLE_JOINT_BUFFER_PROFILE, SAMPLE_JOINT_RESOURCE_PROFILE)

ROOT = Path(__file__).resolve().parents[1]


def profile(owner_profile=SAMPLE_PROFILE):
    """Explicit CPU fixture. Never passed off as a live DUT probe."""
    caps = sum(1 << bit for bit in (6, 22, 23, 25, 29)) | 128 << 8
    stage,words=protocol.REPLAY_CONTRACTS[owner_profile]
    return dict(schema=protocol.SCHEMA, ownerProfile=owner_profile,
        ownerResourceStage=stage, ownerResourceVersion=2, fullResourceQualification=False,
        resetCount=1, sourceQualificationRequired=True, gpuExecution=False,
        clockQualified=False, fpsQualified=False, words=copy.deepcopy(words),
        registers=[dict(address=a, value=v) for a, v in
            zip(protocol.AUXILIARY, (0x47550002, caps, 0x160, 1048576, 0x02040810))])


def joint_sample_profiles(*, joint_sample_inputs=False, ordered_dither=False, fragment_buffers=False, resource_bounds=False):
    sample = profile(SAMPLE_JOINT_RESOURCE_PROFILE if resource_bounds else
                     SAMPLE_JOINT_BUFFER_PROFILE if fragment_buffers else
                     SAMPLE_JOINT_DITHER_PROFILE if ordered_dither else SAMPLE_JOINT_GEOMETRY_PROFILE)
    sample['registers'][1]['value'] |= 1 << 18
    geometry = list(SAMPLE_INPUT_PROFILE if joint_sample_inputs else CHECKED_TEXTURE_PROFILE)
    geometry[1] |= 1 << 8
    joint = dict(schema='opengpu-protected-joint-geometry-owner-profile-v1', resetCount=1, gpuExecution=False,
                 words=copy.deepcopy(sample['words']) +
                       [dict(address=0x600 + 4 * i, value=word) for i, word in enumerate(geometry)],
                 registers=copy.deepcopy(sample['registers']))
    return sample, joint


class SampleProtocolTests(unittest.TestCase):
    def test_combined_store_results(self):
        from itertools import permutations
        from native_fragment_buffer_oracle import combined_store_results

        vectors = [tuple(0x81000000 + (unit << 16) + (pos << 8) + c
                         for c, unit in enumerate((3, 0, 2, 3))) for pos in (5, 6, 9, 10)]
        for slot, seed in enumerate((7, 19, 43, 101)):
            for tickets in permutations(range(seed, seed + 4)):
                words = [seed + 4, 0, 0, 0, 0]
                pixels = []
                for ticket, vector in zip(tickets, vectors):
                    words[1 + (ticket & 3)] = vector[slot]
                    pixels.append(tuple(v + ticket for v in vector))
                self.assertEqual(combined_store_results(slot, pixels, words), vectors)
                for index in range(5):
                    words[index] ^= 1
                    with self.assertRaises(ValueError):
                        combined_store_results(slot, pixels, words)
                    words[index] ^= 1
                short = words[:slot + 1] + [0xa5a5a5a5] * (4 - slot)
                self.assertEqual(combined_store_results(slot, pixels, short, robust=True), vectors)
                for index in range(1, 5):
                    short[index] ^= 1
                    with self.assertRaises(ValueError):
                        combined_store_results(slot, pixels, short, robust=True)
                    short[index] ^= 1
                # A ticket displaced by four preserves the store index but is out of range.
                pixels[0] = tuple(v + 4 for v in pixels[0])
                with self.assertRaisesRegex(ValueError, 'atomic return'):
                    combined_store_results(slot, pixels, words)

    def test_combined_draw_storage(self):
        from unittest.mock import Mock
        from native_fragment_buffer_oracle import combined_storage, GALLIUM_SAMPLE_IDENTITY

        ram = bytearray([0xa5] * 20480)
        views = []
        memory = Mock(ranges=[])
        memory.read.side_effect = lambda address, size: ram[address:address + size]
        space = Mock()
        space.read.side_effect = memory.read.side_effect
        space.physical.side_effect = lambda address, size: address - 0x10000
        root = 1024
        for slot, seed in enumerate((7, 19, 43, 101)):
            page = 4096 * (slot + 1)
            memory.ranges.append((page, page + 4096, 0))
            views.append(dict(allocation=dict(physical=page, bytes=4096), offset=256, bytes=16))
            struct.pack_into('<I', ram, page + 256, seed)
            base = page + 256 + 0x10000
            struct.pack_into('<16I', ram, root + 64 * (slot + 1),
                             0x47534201, 64, 1, *GALLIUM_SAMPLE_IDENTITY, slot, 1, 1, 0,
                             base, base + 16, 0, base, base + 64, 0)

        combined_storage(memory, space, [], root, views)
        for bad in (views[:-1], views[::-1], views[:3] + [views[0]]):
            with self.assertRaises(ValueError):
                combined_storage(memory, space, [], root, bad)
        for slot in range(4):
            page = 4096 * (slot + 1)
            with self.assertRaises(ValueError):
                combined_storage(memory, space, [(page + 256, page + 257)], root, views)
            descriptor = root + 64 * (slot + 1)
            for offset in (descriptor + 24, descriptor + 36, descriptor + 44, page + 255, page + 256, page + 272):
                ram[offset] ^= 1
                with self.subTest(offset=offset), self.assertRaises(ValueError):
                    combined_storage(memory, space, [], root, views)
                ram[offset] ^= 1

        writable = []
        for slot, view in enumerate(views):
            base = view['allocation']['physical'] + 256
            view['bytes'] = 32
            descriptor = root + 64 * (slot + 1)
            struct.pack_into('<I', ram, descriptor + 36, 1)
            struct.pack_into('<I', ram, descriptor + 44, base + 0x10000 + 32)
            writable.append((base, base + 32))
        space.physical.side_effect = lambda address, size, *, writable: address - 0x10000 if writable else 0
        combined_storage(memory, space, writable, root, views, stores=True)
        for slot in range(4):
            with self.assertRaises(ValueError):
                combined_storage(memory, space, writable[:slot] + writable[slot+1:], root, views, stores=True)
            ram[root + 64 * (slot + 1) + 36] = 0
            with self.assertRaises(ValueError):
                combined_storage(memory, space, writable, root, views, stores=True)
            ram[root + 64 * (slot + 1) + 36] = 1

        for slot, view in enumerate(views):
            length = 4 * (slot + 1)
            view['bytes'] = length
            base = writable[slot][0]
            writable[slot] = (base, base + length)
            struct.pack_into('<I', ram, root + 64 * (slot + 1) + 44, base + 0x10000 + length)
        combined_storage(memory, space, writable, root, views, stores=True, robust=True)
        for slot in range(4):
            limit = root + 64 * (slot + 1) + 44
            ram[limit] += 4
            with self.assertRaises(ValueError):
                combined_storage(memory, space, writable, root, views, stores=True, robust=True)
            ram[limit] -= 4

    def test_robust_image_coordinates_require_both_neighboring_levels_and_all_operations(self):
        from native_fragment_buffer_oracle import check_image_neighbors, check_image_operations
        import struct

        page = bytearray(4096)
        for p in range(64):
            struct.pack_into('<4I', page, 16 * p, *(0x42020000 + 256 * p + c for c in range(4)))
        for p, offset in enumerate((1280, 1296, 1344, 1360)):
            struct.pack_into('<4I', page, offset, *(0x63020000 + 256 * p + c for c in range(4)))
        check_image_neighbors(page, 2)
        with self.assertRaises(ValueError):
            check_image_neighbors(page, 1)
        for offset in (0, 960, 1023, 1280, 1311, 1344, 1375):
            page[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                check_image_neighbors(page, 2)
            page[offset] ^= 1

        load = struct.pack('<I', (9 << 26) | 0x2b)
        store = struct.pack('<I', (10 << 26) | 0x2b)
        check_image_operations(load * 4 + store * 2, robust=False)
        storage = struct.pack('<I', (15 << 26) | 0x2b) * 4
        check_image_operations(load * 3 + store + storage, robust=False, combined=True)
        for bad in (load * 2 + store, load * 3, load * 4 + store * 2):
            with self.assertRaises(ValueError):
                check_image_operations(bad + storage, robust=False, combined=True)
        ops = b''.join(struct.pack('<I', (op << 26) | (sub << 12) | 0x2b)
                       for op, sub in ((24, 0), (25, 1), (14, 0), (16, 0)))
        program = load * 3 + store + ops * 4
        check_image_operations(program, robust=False, combined=True, stores=True)
        for at in range(16, len(program), 4):
            with self.subTest(offset=at), self.assertRaises(ValueError):
                check_image_operations(program[:at] + program[at+4:], robust=False, combined=True, stores=True)
        wrong = bytearray(program)
        wrong[21] ^= 0x10
        with self.assertRaises(ValueError):
            check_image_operations(wrong, robust=False, combined=True, stores=True)
        width, height = (struct.pack('<I', (27 << 26) | (axis << 12) | 0x2b) for axis in (1, 2))
        check_image_operations(load * 7 + store * 5 + width + height, robust=True)
        for invalid in (b'', width, height, width * 2, height * 2, width + height * 2):
            with self.subTest(axes=invalid), self.assertRaises(ValueError):
                check_image_operations(load * 7 + store * 5 + invalid, robust=True)
        for reads, writes in ((4, 2), (6, 5), (7, 4), (8, 5), (7, 6)):
            with self.subTest(reads=reads, writes=writes), self.assertRaises(ValueError):
                check_image_operations(load * reads + store * writes + width + height, robust=True)

    def test_volume_neighbors_use_four_base_slices_and_one_final_slice(self):
        from native_fragment_buffer_oracle import check_image_neighbors
        import struct

        page = bytearray(8192)
        for z in range(4):
            for p in range(64):
                struct.pack_into('<4I', page, z * 1024 + p * 16,
                                 *(0x42000000 + z * 0x100000 + 256 * p + c for c in range(4)))
        for p, offset in enumerate((4608, 4624, 4672, 4688)):
            struct.pack_into('<4I', page, offset, *(0x63000000 + 256 * p + c for c in range(4)))
        check_image_neighbors(page, 0, volume=True)
        for offset in (0, 1024, 2048, 3072, 4095, 4608, 4639, 4672, 4703):
            page[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                check_image_neighbors(page, 0, volume=True)
            page[offset] ^= 1
        with self.assertRaises(ValueError):
            check_image_neighbors(page, 0, 2)

    def test_fragment_model_and_context_policy(self):
        from native_fragment_buffer_oracle import fragment_profile
        from owner_resource_contract import SAMPLE_JOINT_BUFFER_PROFILE, SAMPLE_JOINT_RESOURCE_PROFILE
        self.assertEqual(fragment_profile(False, False), SAMPLE_JOINT_BUFFER_PROFILE)
        for robust in (False, True):
            self.assertEqual(fragment_profile(True, robust), SAMPLE_JOINT_RESOURCE_PROFILE)
        for bounds in (False, 1, None, 'true'):
            with self.assertRaises(ValueError):
                fragment_profile(bounds, True)

    def test_fragment_atomic_requires_matching_signed_view_and_storage(self):
        from unittest.mock import Mock
        from native_fragment_buffer_oracle import fragment_image_views

        ram = bytearray(5 * 4096)
        root, table = 64, 128
        struct.pack_into('<16I', ram, root, 0x47495201, 64, 1, 1, 1, 1, 1, 1,
                         table, table + 1024, 0, 0, 0, 0, 0, 0)
        views = []
        for unit, binding in enumerate((3, 1, 0, 2)):
            page = (binding + 1) * 4096
            scalar = binding == 1
            offset, components = (512, 1) if scalar else (1024, 4)
            base = page + offset
            views.append(dict(allocation=dict(physical=page, bytes=4096), offset=offset, bytes=256))
            for level, seed in enumerate((0x42000000, 0x81000000, 0x63000000)):
                side = 8 >> level
                start = page + (0, offset, offset + 256)[level]
                for y in range(side):
                    row = start + y * max(64, side * components * 4)
                    words = [seed + (binding << 16) + ((y * side + x) << 8) + c
                             for x in range(side) for c in range(components)]
                    struct.pack_into(f'<{len(words)}I', ram, row, *words)
            fmt = 13 if scalar else 26
            struct.pack_into('<38I', ram, table + unit * 256,
                             0x47495501, 256, 1, 1, 1, 1, unit, 1, 1, 2, 1, int(scalar), fmt, fmt,
                             1, 1, 1, 1, 0, 0, 0, 1, base, base + 256, 0, base, 4, 4, 1, 1,
                             64, 0, 0, 0, 0, 0, 0, components * 4)
        memory = Mock(ranges=[(a, a + 4096, 0) for a in range(4096, len(ram), 4096)],
                      read=lambda address, count: ram[address:address + count],
                      physical=lambda address, count, writable=False: address)
        dst = 8192 + 512

        from itertools import product
        for fmt, storage, view in product((13, 14, 29), repeat=3):
            struct.pack_into('<2I', ram, table + 256 + 48, storage, view)
            with self.subTest(expected=fmt, storage=storage, view=view):
                def check():
                    return fragment_image_views(memory, memory, [(dst, dst + 256)], root, views,
                                                robust=True, atomic=True, atomic_format=fmt)
                if storage == view == fmt:
                    self.assertEqual(check(), dst)
                else:
                    with self.assertRaisesRegex(ValueError, 'GIU1'):
                        check()

    def test_float_exchange_order_and_exact_bits(self):
        from itertools import permutations
        from native_fragment_buffer_oracle import check_float_exchanges, check_image_operations

        exchange = struct.pack('<I', (23 << 26) | 0x2b)
        load = struct.pack('<I', (9 << 26) | 0x2b)
        program = exchange * 6 + load * 3
        check_image_operations(program, robust=True, atomic=True, float_exchange=True)
        for bad in (program[4:], program[:-4], program + exchange,
                    struct.pack('<I', (23 << 26) | 0x102b) + program[4:]):
            with self.assertRaises(ValueError):
                check_image_operations(bad, robust=True, atomic=True, float_exchange=True)

        centers = (5, 6, 9, 10)
        output = bytearray(256)
        for p in centers:
            struct.pack_into('<I', output, 64 * (p // 4) + 4 * (p % 4), 0x3f820000 + 256 * p)
        for order in permutations(centers):
            prior = {}
            current = 0x81010000
            for p in order:
                prior[p] = current
                current = 0x3f830000 + 256 * p
            struct.pack_into('<I', output, 0, current)
            pixels = [(0x81010000 + 256 * p, 0, prior[p], 0x80000000) for p in centers]
            check_float_exchanges(pixels, output)
        for c, value in enumerate((0, 1, pixels[1][2], 0)):
            bad = list(pixels[0])
            bad[c] = value
            with self.subTest(component=c), self.assertRaises(ValueError):
                check_float_exchanges([tuple(bad), *pixels[1:]], output)
        # An isolated cycle can have four distinct returns and a correct last word.
        bad = pixels.copy()
        bad[1], bad[2] = ((*pixels[i][:2], pixels[j][2], pixels[i][3]) for i, j in ((1, 2), (2, 1)))
        with self.assertRaisesRegex(ValueError, 'disconnected'):
            check_float_exchanges(bad, output)
        for offset in (0, 68, 72, 132, 136):
            output[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                check_float_exchanges(pixels, output)
            output[offset] ^= 1

    def test_fragment_atomic_old_values_mips_and_increment(self):
        import struct
        from native_fragment_buffer_oracle import check_atomic_mips, check_atomic_results, check_image_operations

        page = bytearray(4096)
        for start, side, seed in ((0, 8, 0x42010000), (512, 4, 0x81010000), (768, 2, 0x63010000)):
            for p in range(side * side):
                struct.pack_into('<I', page, start + (p // side) * 64 + (p % side) * 4, seed + 256 * p)
        check_atomic_mips(page)
        for offset in (0, 512, 768):
            page[offset] ^= 1
            with self.assertRaises(ValueError):
                check_atomic_mips(page)
            page[offset] ^= 1
        program = struct.pack('<II', (23 << 26) | 0x102b, (9 << 26) | 0x2b) * 3
        program += struct.pack('<II', (23 << 26) | 0x102b, (23 << 26) | 0x702b)
        with self.assertRaises(ValueError):
            check_image_operations(program, robust=True, atomic=True)
        program += struct.pack("<I", (23 << 26) | 0x702b)
        for op in (5, 6, 4, 3, 2, 0):
            with self.assertRaises(ValueError):
                check_image_operations(program, robust=True, atomic=True)
            program += struct.pack("<I", (23 << 26) | (op << 12) | 0x2b)
        check_image_operations(program, robust=True, atomic=True)
        with self.assertRaises(ValueError):
            check_image_operations(program[4:], robust=True, atomic=True)
        pixels = []
        output = page[512:768]
        struct.pack_into('<I', output, 0, 0x81010004)
        struct.pack_into('<I', output, 204, 0x81030900)
        for p, rank in zip((5, 6, 9, 10), (2, 1, 3, 0)):
            old = 0x81010000 + p * 256
            pixels.append((old, 0, (old + 0x10000) ^ (0x81010000 + rank),
                           0x81010f00 if p == 9 else 0x81030900))
            struct.pack_into('<I', output, (p // 4) * 64 + (p % 4) * 4, old ^ 0xdeadbeef)
        check_atomic_results(pixels, output)
        for c in range(4):
            wrong = list(pixels[0])
            wrong[c] ^= 1
            with self.assertRaises(ValueError):
                check_atomic_results([tuple(wrong), *pixels[1:]], output)
        for offset in (0, 136, 204):
            output[offset] ^= 1
            with self.assertRaises(ValueError):
                check_atomic_results(pixels, output)
            output[offset] ^= 1
        for index, prior in ((0, 0x81010f00), (2, 0x81030900)):
            wrong = list(pixels)
            wrong[index] = (*wrong[index][:3], prior)
            with self.assertRaises(ValueError):
                check_atomic_results(wrong, output)

    def test_cube_face_bounds_and_two_axis_size(self):
        from native_fragment_buffer_oracle import (check_fragment_image_results, check_image_neighbors,
                                                   check_image_operations)
        import struct

        page = bytearray(12288)
        for face in range(6):
            for start, side, pitch, seed in ((face * 1024, 8, 128, 0x42010000),
                                             (7680 + face * 128, 2, 64, 0x63010000)):
                for p in range(side * side):
                    offset = start + (p // side) * pitch + (p % side) * 16
                    struct.pack_into('<4I', page, offset,
                                     *(seed + (face << 20) + 256 * p + c for c in range(4)))
        check_image_neighbors(page, 1, 6)
        for offset in (0, 6143, 7680, 8415):
            page[offset] ^= 1
            with self.assertRaises(ValueError):
                check_image_neighbors(page, 1, 6)
            page[offset] ^= 1

        words = [9 << 26] * 6 + [10 << 26] * 4 + [(27 << 26) | (axis << 12) for axis in (1, 2)]
        program = b''.join(struct.pack('<I', word | 0x2b) for word in words)
        check_image_operations(program, robust=True, layered=True, cube=True)
        for bad in (program[4:], program[0:24] + program[28:], program + struct.pack('<I', (27 << 26) | 0x302b)):
            with self.assertRaises(ValueError):
                check_image_operations(bad, robust=True, layered=True, cube=True)

        image, pixels = bytearray(256), []
        for p in range(16):
            if p in (5, 6, 9, 10):
                values = tuple(v + 256 * p for v in (0x81530004, 0x81000005, 0x81520002, 0x81530003))
                pixels.append(values)
            else:
                values = tuple(0x81510000 + 256 * p + c for c in range(4))
            struct.pack_into('<4I', image, p * 16, *values)
        check_fragment_image_results(pixels, image, robust=True, layered=True, cube=True)
        for offset in (0, 80, 160, 255):
            image[offset] ^= 1
            with self.assertRaises(ValueError):
                check_fragment_image_results(pixels, image, robust=True, layered=True, cube=True)
            image[offset] ^= 1

    def test_volume_color_selects_only_the_last_slice_of_mip_one(self):
        from native_fragment_buffer_oracle import volume_color_offset
        from native_sample_owner_oracle import verify_guards
        from unittest.mock import Mock

        page = bytearray(4096)
        struct.pack_into('<256I', page, 0, *range(0x75000000, 0x75000100))
        struct.pack_into('<8I', page, 1024, *range(0x75010000, 0x75010008))
        struct.pack_into('<8I', page, 1088, *range(0x75010008, 0x75010010))
        struct.pack_into('<4I', page, 1280, *range(0x75020000, 0x75020004))
        self.assertEqual(volume_color_offset(page), 1152)
        with self.assertRaises(ValueError):
            volume_color_offset(page[:-1])
        for offset in (0, 1023, 1024, 1119, 1152, 1247, 1280, 1295):
            page[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                volume_color_offset(page)
            page[offset] ^= 1

        def memory(data):
            return Mock(ranges=[(4096, 8192, 0)],
                        read=lambda address, size: data[address - 4096:address - 4096 + size])

        result = page.copy()
        for row in (1152, 1216):
            result[row:row + 32] = bytes([255]) * 32
        allowed = [(4096 + row, 4096 + row + 32) for row in (1152, 1216)]
        verify_guards(memory(page), memory(result), allowed)
        for offset in (0, 1024, 1151, 1184, 1215, 1248, 1280, 4095):
            result[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                verify_guards(memory(page), memory(result), allowed)
            result[offset] ^= 1

    def test_array_image_layer_selection_dimensions_and_mip_guards(self):
        from native_fragment_buffer_oracle import (check_image_neighbors, check_image_operations,
                                                   check_fragment_image_results)
        import struct

        page = bytearray(4096)
        for z in (0, 1):
            for start, side, seed in ((z * 1024, 8, 0x42010000), (2560 + z * 128, 2, 0x63010000)):
                for p in range(side * side):
                    offset = start + (p // side) * max(side * 16, 64) + (p % side) * 16
                    struct.pack_into('<4I', page, offset,
                                     *(seed + z * 0x100000 + 256 * p + c for c in range(4)))
        check_image_neighbors(page, 1, 2)
        for offset in (0, 1023, 1024, 2047, 2560, 2655, 2688, 2783):
            page[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                check_image_neighbors(page, 1, 2)
            page[offset] ^= 1

        words = [9 << 26] * 5 + [10 << 26] * 3 + [(27 << 26) | (axis << 12) for axis in (1, 2, 3)]
        program = b''.join(struct.pack('<I', word | 0x2b) for word in words)
        check_image_operations(program, robust=True, layered=True)
        for i in range(0, len(program), 4):
            with self.subTest(missing=i), self.assertRaises(ValueError):
                check_image_operations(program[:i] + program[i+4:], robust=True, layered=True)
        with self.assertRaises(ValueError):
            check_image_operations(program[:-4] + program[-8:-4], robust=True, layered=True)

        image = bytearray(256)
        pixels = []
        for p in range(16):
            if p in (5, 6, 9, 10):
                values = tuple(v + 256*p for v in (0x81130004, 0x81000005, 0x81120004, 0x81130003))
                pixels.append(values)
            else:
                values = tuple(0x81110000 + 256*p + c for c in range(4))
            struct.pack_into('<4I', image, p * 16, *values)
        check_fragment_image_results(pixels, image, robust=True, layered=True)
        for offset in range(0, 256, 4):
            image[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                check_fragment_image_results(pixels, image, robust=True, layered=True)
            image[offset] ^= 1
        for c, delta in enumerate((-0x100000, 0x100000, -2, -0x100000)):
            wrong = [tuple(v + (delta if k == c else 0) for k, v in enumerate(pixel)) for pixel in pixels]
            with self.subTest(channel=c), self.assertRaises(ValueError):
                check_fragment_image_results(wrong, image, robust=True, layered=True)

    def test_fragment_image_loads_stores_and_untouched_border(self):
        from native_fragment_buffer_oracle import check_fragment_image_results
        import struct

        original = [(0x81010000 + 256*i, 0x81010001 + 256*i, 0x81010002 + 256*i, 0x81010003 + 256*i)
                    for i in range(16)]
        active = (5, 6, 9, 10)
        pixels = [(0x81030000 + 256*i, 0x81000001 + 256*i, 0x81020002 + 256*i, 0x81030003 + 256*i)
                  for i in active]
        for i, pixel in zip(active, pixels):
            original[i] = pixel
        image = bytearray().join(struct.pack('<4I', *v) for v in original)
        check_fragment_image_results(pixels, image)
        with self.assertRaises(ValueError):
            check_fragment_image_results(pixels, image, robust=True)
        sized = [(r + 4, g + 4, b, a) for r, g, b, a in pixels]
        sized_image = image.copy()
        for i, pixel in zip(active, sized):
            struct.pack_into('<4I', sized_image, 16 * i, *pixel)
        check_fragment_image_results(sized, sized_image, robust=True)
        for i in range(0, 256, 4):
            image[i] ^= 1
            with self.subTest(offset=i), self.assertRaises(ValueError):
                check_fragment_image_results(pixels, image)
            image[i] ^= 1
        with self.assertRaises(ValueError):
            check_fragment_image_results(pixels[::-1], image)
        with self.assertRaises(ValueError):
            check_fragment_image_results(pixels[:-1], image)

    def test_fragment_buffer_readback_requires_two_independent_atomic_orders(self):
        from itertools import permutations
        from native_fragment_buffer_oracle import check_fragment_results

        counter = (5, 5, 11, 7, 10, 6, 16, 4)
        short_counter = (5, 5, 11, 7, 10, 6, 4, 12)
        stamps = (0xC6D3B81, 0xD6C4B72, 0xE6B5B63, 0xF6A6B54)
        for sums in permutations((11, 610, 1209, 1808)):
            for tickets in permutations(range(4)):
                pixels = [(599, value, ticket, stamps[i])
                          for i, (value, ticket) in enumerate(zip(sums, tickets))]
                output = [2407, *(sums[tickets.index(i)] for i in range(4))]
                check_fragment_results(pixels, output, counter)
                protected = [(606, 11 + (value - 11) // 599 * 606, ticket, stamp & 0xffffff)
                             for _, value, ticket, stamp in pixels]
                full = [2435, *(protected[tickets.index(i)][1] for i in range(4))]
                guarded = [*full[:4], 0xa5a5a5a5]
                check_fragment_results(protected, guarded, short_counter, robust=True)
                with self.assertRaises(ValueError):
                    check_fragment_results(protected, full, short_counter, robust=True)
                with self.assertRaises(ValueError):
                    check_fragment_results(pixels, guarded, short_counter, robust=True)
                with self.assertRaises(ValueError):
                    check_fragment_results(pixels, [*output[:4], 0xa5a5a5a5], counter)
        with self.assertRaises(ValueError):
            check_fragment_results(protected, guarded, (*short_counter[:-1], 16), robust=True)
        with self.assertRaises(ValueError):
            check_fragment_results([(d, old, t, s | (12 << 24)) for d, old, t, s in protected],
                                   guarded, short_counter, robust=True)
        for index in range(4):
            wrong = list(pixels)
            value = list(wrong[0])
            value[index] = wrong[1][index] if index in (1, 2) else 0
            wrong[0] = tuple(value)
            with self.subTest(channel=index), self.assertRaises(ValueError):
                check_fragment_results(wrong, output, counter)
        for index in range(8):
            wrong = list(pixels)
            wrong[0] = (*wrong[0][:3], wrong[0][3] ^ (1 << (4 * index)))
            with self.subTest(counter_return=index), self.assertRaises(ValueError):
                check_fragment_results(wrong, output, counter)
        for index in range(5):
            wrong = list(output)
            wrong[index] ^= 1
            with self.subTest(word=index), self.assertRaises(ValueError):
                check_fragment_results(pixels, wrong, counter)
        for index in range(8):
            wrong = list(counter)
            wrong[index] ^= 1
            with self.subTest(counter=index), self.assertRaises(ValueError):
                check_fragment_results(pixels, output, tuple(wrong))
        with self.assertRaises(ValueError):
            check_fragment_results(pixels, [2407, *output[2:], output[1]], counter)

    def test_public_fragment_edge_helpers_and_fused_residuals(self):
        from native_sample_owner_oracle import gles32_fragment_pixel, gles32_stage_precision_pixel

        rows = [[tuple(gles32_fragment_pixel(x, y, helpers=True)) for x in range(4)] for y in range(4)]
        clear = (0, 0, 0, 0)
        interior = (64, 64, 0, 64)
        self.assertEqual(rows, [
            [clear, interior, (191, 64, 0, 64), (191, 64, 191, 191)],
            [interior, interior, (191, 64, 64, 191), clear],
            [(64, 191, 0, 64), (64, 191, 191, 191), clear, clear],
            [(64, 191, 64, 191), clear, clear, clear],
        ])
        for y, green in enumerate((4, 36, 100, 195)):
            for x, red in enumerate((4, 36, 100, 195)):
                self.assertEqual(gles32_fragment_pixel(x, y, helpers=False), bytes((red, green, 128, 128)))
                self.assertEqual(gles32_stage_precision_pixel(x, y), bytes((green, red, 128, 128)))

    def test_public_fragment_quad_direction_and_arithmetic_opcodes(self):
        from native_sample_owner_oracle import verify_gles32_fragment_program

        def check(words, helpers=True):
            verify_gles32_fragment_program(struct.pack(f'<{len(words)}I', *words), helpers=helpers)

        # Synthetic instruction fragments for the structural checker only.
        def quad(axis):
            return [0x5208add7, 0x27b03e57 | (31 - axis) << 15, 0x2bc03dd7 | axis << 15,
                    0x33ae0b57, 0x33ad8ed7, 0x0bdb1b57]

        words = (quad(1) + quad(2)) * 2
        check(words)
        for index, mask in ((0, 1 << 15), (1, 1 << 15), (2, 1 << 20), (3, 1 << 15),
                            (4, 1 << 20), (5, 1 << 12), (5, (22 ^ 29) << 15 | (22 ^ 29) << 20)):
            with self.subTest(index=index, mask=mask), self.assertRaises(ValueError):
                changed = words.copy()
                changed[index] ^= mask
                check(changed)
        for wrong in (words[:-1], words[:-6], quad(1) * 4):
            with self.assertRaises(ValueError):
                check(wrong)
        def arithmetic_pair(a, b, bias):
            return [0x02004057 | bias << 20 | 22 << 7,                # copy bias
                    0xb2001057 | a << 20 | b << 15 | 22 << 7,        # fused
                    0x92001057 | b << 20 | a << 15 | 23 << 7,        # multiply
                    0x02004057 | 23 << 20 | 24 << 7,                 # copy product
                    0x02001057 | bias << 20 | 24 << 15 | 25 << 7]    # add

        inputs = [0x5e003057 | reg << 7 | reg << 15 for reg in range(1, 7)]
        arithmetic = inputs + arithmetic_pair(1, 2, 3) + arithmetic_pair(4, 5, 6)
        check(arithmetic, False)
        for i in range(5):
            with self.assertRaises(ValueError):
                check(arithmetic[:6 + i] + arithmetic[7 + i:], False)
        # Same opcode counts, but change a multiplier, copy, bias or consumer order.
        for i, shift in ((7, 20), (8, 15), (9, 20), (10, 20)):
            changed = arithmetic.copy()
            changed[i] ^= 2 << shift
            with self.assertRaises(ValueError):
                check(changed, False)
        with self.assertRaises(ValueError):
            check(arithmetic[:8] + arithmetic[9:11] + [arithmetic[8]] + arithmetic[11:], False)
        with self.assertRaises(ValueError):
            check(inputs + arithmetic_pair(1, 2, 3) * 2, False)

    def test_public_sample_rate_readback_includes_effective_count_and_mask(self):
        from native_sample_owner_oracle import public_gl_sample_rate_pixel, public_gl_sample_rate_resolve_pixel

        self.assertEqual(public_gl_sample_rate_pixel(0, 1), bytes((128, 128, 32, 255)))
        self.assertEqual(public_gl_sample_rate_pixel(0, 2), bytes((64, 64, 64, 255, 0, 0, 0, 0)))
        self.assertEqual(public_gl_sample_rate_pixel(0, 4), bytes((
            64, 64, 128, 255, 0, 0, 0, 0, 64, 191, 191, 255, 0, 0, 0, 0)))
        self.assertEqual(public_gl_sample_rate_resolve_pixel(2), bytes((32, 32, 32, 128)))
        self.assertEqual(public_gl_sample_rate_resolve_pixel(4), bytes((32, 64, 80, 128)))

    def test_public_gles_interpolation_at_partially_covered_pixels(self):
        from native_sample_owner_oracle import public_gles_interpolation_pixel, resolve_rgba8_pixel

        clear = (0, 0, 0, 0)
        # At (0,0), the left edge leaves samples 1 and 3. The centroid must move
        # off the uncovered pixel center, and the explicit offset changes with Y.
        center_sample_centroid = bytes((*clear, 16, 24, 24, 255, *clear, 16, 24, 24, 255))
        self.assertEqual(public_gles_interpolation_pixel(0, 0, 0, 4), center_sample_centroid)
        self.assertEqual(public_gles_interpolation_pixel(1, 0, 0, 4),
                         bytes((*clear, 24, 8, 14, 255, *clear, 24, 8, 22, 255)))
        self.assertEqual(public_gles_interpolation_pixel(2, 0, 0, 4),
                         bytes((*clear, 191, 64, 159, 32, *clear, 191, 191, 223, 128)))
        self.assertEqual(public_gles_interpolation_pixel(3, 0, 0, 4),
                         bytes((*clear, 16, 8, 8, 255, *clear, 16, 24, 8, 255)))
        self.assertEqual(resolve_rgba8_pixel(center_sample_centroid, 4), bytes((8, 12, 12, 128)))
        self.assertEqual(public_gles_interpolation_pixel(4, 1, 0, 4),
                         struct.pack('<4I', 0x5a800000, 0x5a800000, 0x5affffff, 0x5a800000))

    def test_public_gles_minimum_changes_sample_and_resolved_colors(self):
        from native_sample_owner_oracle import public_gles_minimum_sample_pixel, resolve_rgba8_pixel

        center = public_gles_minimum_sample_pixel(0, 0, 0, False)
        per_sample = public_gles_minimum_sample_pixel(0, 0, 0, True)
        self.assertEqual(center, bytes((4, 4, 64, 255)) * 4)
        self.assertEqual(per_sample, bytes((1, 1, 64, 255, 9, 1, 64, 255,
                                           1, 9, 64, 255, 9, 9, 64, 255)))
        self.assertEqual(resolve_rgba8_pixel(center, 4), bytes((4, 4, 64, 255)))
        self.assertEqual(resolve_rgba8_pixel(per_sample, 4), bytes((5, 5, 64, 255)))

    def test_dual_stage_uniform_gem_isolation(self):
        from types import SimpleNamespace
        import native_sample_owner_oracle as oracle

        memory, records, ranges = {}, {}, []
        roots = (4096, 4160)
        table = roots[0] + 128
        end = table + 24 * 64
        ident = oracle.GALLIUM_SAMPLE_IDENTITY
        blocks, defaults = [[], []], []
        base, stride = 0x100000, 16448

        def allocate(address, size):
            ranges.append((address, address + size, None))
            return dict(physical=address, bytes=size)

        shared = allocate(base, 24 * stride)

        def snapshot(address, selector, stage, private, data):
            memory[private] = data
            limit = private + len(data)
            allocation_end = (limit + 63) & ~63
            records[address] = struct.pack('<16I', 0x47554201, 64, 1, *ident, selector,
                                           1 << stage, private, limit, 0, private, allocation_end, 0, 1, 0)

        for stage, root in enumerate(roots):
            default = end + stage * 64
            indices = [sum((12 * stage + group * 6 + j) << (5 * j) for j in range(6))
                       for group in range(2)]
            records[root] = struct.pack('<16I', 0x47555201, 64, 1, *ident, stage, 4095,
                                        *indices, table, end, 0, default, 1, 0)
            for slot in range(12):
                index = stage * 12 + slot
                offset = index * stride
                blocks[stage].append(dict(allocation=shared, offset=offset, bytes=16384))
                data = struct.pack('<4096f', *(oracle.gl_uniform_block_word(stage, slot, i) / 256
                                               for i in range(4096)))
                memory[base + offset] = data
                snapshot(table + index * 64, index, stage, 0x200000 + index * 16384, data)
            source = 0x300000 + stage * 4096
            defaults.append(dict(allocation=allocate(source, 4096), offset=0, bytes=4096))
            memory[source] = struct.pack('<1024f', *(oracle.gl_default_uniform_word(stage, i) / 256
                                                     for i in range(1024)))
            snapshot(default, 31, stage, source + 8192, memory[source])

        def check(writable, *, desktop=False, translate=lambda a, n: a):
            program = struct.pack('<I', 0x1e00002b) if desktop else b''
            return oracle.verify_gl_uniform_blocks(
                SimpleNamespace(ranges=ranges, read=lambda a, n: memory[a][:n]),
                SimpleNamespace(read=lambda a, n: records[a][:n], physical=translate),
                dict(uniformBlocks=blocks, defaults=defaults), (program, program), roots, writable,
                full_defaults=not desktop)

        limit = base + shared['bytes']
        self.assertEqual(check([(base - 1, base), (limit, limit + 1)]), {base, 0x300000, 0x301000})
        for address in (base + 16384, base + 12 * stride - 1, limit - 1, 0x200000):
            with self.subTest(address=address), self.assertRaisesRegex(ValueError, 'overlap'):
                check([(address, address + 1)])
        blocks[1][-1]['offset'] = blocks[1][-2]['offset']
        with self.assertRaisesRegex(ValueError, 'distinct maximal windows'):
            check([])

        # Desktop GL uses a four-byte dynamic index. Even a byte-identical
        # private copy must not resolve into padding in the shared UBO.
        blocks[1][-1]['offset'] = 23 * stride
        index_word = struct.pack('<I', 1023)
        for stage, view in enumerate(defaults):
            source = view['allocation']['physical']
            view['bytes'] = 4
            memory[source] = index_word
            snapshot(end + stage * 64, 31, stage, source + 8192, index_word)
        self.assertEqual(check([], desktop=True), {base, 0x300000, 0x301000})
        padding = base + 16384
        memory[padding] = index_word
        with self.assertRaisesRegex(ValueError, 'overlap'):
            check([], desktop=True, translate=lambda a, n: padding if a == 0x303000 else a)

    def test_public_projective_rejects_missing_pairs_and_substituted_lod(self):
        from native_sample_owner_oracle import verify_projective_program

        words = [0x83bd1d57]
        for channel, mode in enumerate((0, 1, 2, 0)):
            words.extend(0x0fbd002b | pair << 12 for pair in range(8))
            words.extend((0x5e003dd7 | mode << 15, 0x5e003d57, 0x13bd0b2b | channel << 12))

        def check(code):
            verify_projective_program(struct.pack(f'<{len(code)}I', *code))

        check(words)
        for index, bit in ((0, 26), (5, 12), (11, 15), (20, 15), (31, 16), (44, 12)):
            changed = words.copy()
            changed[index] ^= 1 << bit
            with self.subTest(word=index), self.assertRaises(ValueError):
                check(changed)

    def test_public_projective_offsets_and_contiguous_integer_fetch(self):
        from native_sample_owner_oracle import projective_pixel, verify_projective_program

        self.assertEqual([projective_pixel(x, 3, offsets=True) for x in range(4)], [
            bytes((20, 109, 145, 121)), bytes((21, 109, 145, 121)),
            bytes((13, 113, 141, 121)), bytes((13, 113, 141, 121))])
        self.assertEqual(projective_pixel(0, 0, offsets=True), bytes((24, 113, 141, 121)))
        words = [0x83bd1d57]
        controls = []
        for channel, packed in enumerate((0x78, 0x1f, 1, 0x2f)):
            if channel == 3:
                words.extend((0x5e00bdd7, 0x5e003d57, 0x1bbd0b2b, 0x1bbd1bab))
            words.extend(0x0fbd002b | pair << 12 for pair in range(4))
            controls.append(len(words))
            if channel == 2:
                words.extend((0x0fcdc02b, 0x0fbd502b, 0x5e00bdd7, 0x0fbe602b))
            else:
                words.extend((packed << 20 | 0x513, 0x5e054d57, 0x0fbdc02b, 0x0fbdd02b, 0x0fade02b))
            words.extend((0x0fbdf02b, 0x5e003dd7 | (channel % 3) << 15, 0x5e003d57))
            if channel == 3:
                words.extend(0x17bd0b2b + c * 0x1080 for c in range(4))
            else:
                words.append(0x13bd0b2b + channel * 0x1080)

        def check(code):
            verify_projective_program(struct.pack(f'<{len(code)}I', *code), offsets=True)

        check(words)
        for index, bit in ((controls[0], 23), (controls[1], 24), (controls[2] + 2, 15),
                           (controls[3], 24), (controls[3] - 8, 15), (controls[3] - 5, 12),
                           (-3, 15), (-1, 12)):
            changed = words.copy()
            changed[index] ^= 1 << bit
            with self.subTest(word=index), self.assertRaises(ValueError):
                check(changed)
        with self.assertRaises(ValueError):
            check(words[:-1])

    def test_public_projective_coordinates_lod_and_original_mip_views(self):
        from types import SimpleNamespace
        from native_sample_owner_oracle import projective_pixel, verify_rgba8_mips

        # The right quad divides by four. Negative S repeats in reverse.
        self.assertEqual([projective_pixel(x, 3) for x in range(4)], [
            bytes((24, 172, 144, 123)), bytes((25, 172, 144, 122)),
            bytes((17, 172, 140, 114)), bytes((17, 172, 140, 114))])
        root, image, sampler, levels, base = 4096, 4288, 4416, 4480, 8192
        fields = (0x47585201, 128, 1, 1, 1, 1, 1, 1, root + 128, image, 0, image, sampler, 0,
                  sampler, 0, levels, 0) + (0,) * 14
        data = bytearray(12288)
        struct.pack_into('<8I', data, root + 128, 0x47584201, 64, 1, 1, 1, 1, 1, 0)
        struct.pack_into('<14I', data, sampler, 0x47585301, 64, 1, 1, 1, 1, 0, 2, 0, 0, 0, 0, 0, 0x40000000)
        struct.pack_into('<28I', data, image, 0x47584901, 128, 1, 1, 1, 1, 0, 0, 3, 0, 2, 4, 4, 1, 1,
                         base, base + 388, 0, 1, levels, levels + 2048, 0, 0, 1, 0, 1, 2, 3)
        for mip, (offset, width) in enumerate(((0, 4), (256, 2), (384, 1))):
            struct.pack_into('<19I', data, levels + mip * 128, 0x47584c01, 128, 1, 1, 1, 1, mip, 0, mip,
                             base, base + 388, 0, base + offset, width, width, 1, 1, 64, 0)
            data[levels + mip * 128 + 96] = 4
            for y in range(width):
                for x in range(width):
                    value = 12 + mip * 64 + 4 * y + x
                    struct.pack_into('4B', data, base + offset + y * 64 + x * 4,
                                     value, value + 32, value + 64, value + 96)
        space = SimpleNamespace(physical=lambda a, n: a, read=lambda a, n: data[a:a+n],
                                ranges=[(base, base + 4096, 0)])
        view = dict(allocation=dict(physical=base, bytes=4096), offset=0, bytes=388)

        def check(writable=(), *, filtered=False, generated=False):
            verify_rgba8_mips(space, dict(textures=[view]), space, writable, root, fields,
                              filtered=filtered, generated=generated)

        check()
        with self.assertRaisesRegex(ValueError, 'read-only'):
            check([(base + 385, base + 386)])
        for address in (root + 156, sampler + 28, image + 40, levels + 128 + 68, base, base + 256, base + 387):
            data[address] ^= 1
            with self.subTest(address=address), self.assertRaises(ValueError):
                check()
            data[address] ^= 1

        # Bind a separate sampler and replace the middle of level zero.
        struct.pack_into('<5Iff', data, sampler + 28, 5, 1, 2, 1, 0, 0.5, 1.5)
        struct.pack_into('<4I', data, image + 96, 2, 0, 3, 1)
        for offset, rows in (
            (0, ((8, 12, 16, 20), (24, 36, 40, 36), (40, 52, 56, 52), (56, 60, 64, 68))),
            (256, ((72, 76), (88, 92))),
            (384, ((136,),)),
        ):
            for y, row in enumerate(rows):
                for x, value in enumerate(row):
                    struct.pack_into('4B', data, base + offset + y * 64 + x * 4,
                                     value, value + 32, value + 64, value + 96)
        check(filtered=True)
        for address in (sampler + 28, sampler + 36, sampler + 40, sampler + 48, sampler + 52,
                        image + 100, base + 68, base + 136, base + 324):
            data[address] ^= 1
            with self.subTest(address=address), self.assertRaises(ValueError):
                check(filtered=True)
            data[address] ^= 1

        # The update adds eight to one texel in each 2x2 footprint.
        # Both lower levels must therefore change by exactly two.
        lower = ((256, 20), (260, 28), (320, 52), (324, 60), (384, 40))
        for offset, value in lower:
            struct.pack_into('4B', data, base + offset, value, value + 32, value + 64, value + 96)
        check(filtered=True, generated=True)
        for offset, value in lower:
            data[base + offset] = value - 2
            with self.subTest(stale=offset), self.assertRaisesRegex(ValueError, 'mip .* row'):
                check(filtered=True, generated=True)
            data[base + offset] = value

    def test_regenerated_mips_use_patch_at_both_lod_clamps(self):
        from native_sample_owner_oracle import sampler_pixel

        self.assertEqual(sampler_pixel(0, 0, generated=True), bytes((79, 15, 126, 62)))
        self.assertEqual(sampler_pixel(1, 1, generated=True), bytes((84, 20, 136, 72)))
        self.assertEqual(sampler_pixel(2, 2, generated=True), bytes((124, 60, 146, 82)))
        self.assertEqual(sampler_pixel(3, 3, generated=True), bytes((127, 63, 144, 80)))

    def test_public_sampler_trilinear_mirror_clamp_and_swizzle(self):
        from native_sample_owner_oracle import sampler_pixel

        self.assertEqual(sampler_pixel(0, 0), bytes((105, 41, 200, 136)))
        self.assertEqual(sampler_pixel(1, 1), bytes((110, 46, 205, 141)))
        self.assertEqual(sampler_pixel(2, 2), bytes((140, 76, 210, 146)))
        self.assertEqual(sampler_pixel(3, 3), bytes((143, 79, 209, 145)))

    def test_public_texture_uploads_cover_exact_storage_widths_and_depth_packing(self):
        from native_sample_owner_oracle import GLES_UPLOAD_FORMATS, gles_upload_row

        self.assertCountEqual([fmt for group in GLES_UPLOAD_FORMATS.values() for fmt, _, _ in group], range(54))
        payloads = {}
        for group in GLES_UPLOAD_FORMATS.values():
            self.assertLessEqual(len(group), 15)
            for slot, (fmt, size, red) in enumerate(group):
                row = gles_upload_row(fmt, size, red, slot)
                self.assertEqual(len(row), 4 * size)
                payloads[fmt] = [int.from_bytes(row[i:i + size], 'little') for i in range(0, len(row), size)]
        self.assertEqual(payloads[4], [0xf800, 0, 0xf800, 0])
        self.assertEqual(payloads[5], [0, 0xf000, 0xf000, 0])
        self.assertEqual(payloads[46], [0, 255, 255, 255])
        self.assertEqual(payloads[44], [0, 0, 0xffffffff, 0xffffffff])
        self.assertEqual(payloads[52], [0x5a000000, 0x5a000000, 0x5affffff, 0x5a000000])
        self.assertEqual(payloads[53], [0x5a3f800000, 0x5a00000000, 0x5a3f800000, 0x5a00000000])

    def test_public_expanded_rgb_uploads_distinguish_padding_and_converted_alpha(self):
        from native_sample_owner_oracle import GLES_UPLOAD_FORMATS, gles_upload_row, gles_upload_storage

        expanded = {
            2: (3, 4, bytes.fromhex('ff000000 ff000000 00000000 00000000')),
            5: (3, 4, bytes.fromhex('00000000 ff000000 ff000000 00000000')),
            38: (39, 4, bytes.fromhex('0000007f 0000007f 7f00007f 7f00007f')),
            46: (8, 4, bytes.fromhex('000000ff ff0000ff ff0000ff ff0000ff')),
        }
        for group in GLES_UPLOAD_FORMATS.values():
            for slot, (fmt, size, red) in enumerate(group):
                with self.subTest(fmt=fmt):
                    native = (fmt, size, gles_upload_row(fmt, size, red, slot))
                    self.assertEqual(gles_upload_storage(fmt, size, red, slot), expanded.get(fmt, native))

    def test_split_fragment_texture_table_requires_reversed_high_units(self):
        from types import SimpleNamespace
        from native_sample_owner_oracle import verify_combo_texture_table

        # Independent fragment table for units 111..96. The low sixteen
        # allocations are the vertex inputs and must never satisfy a read.
        va = 0x1000
        bindings, images, samplers = va + 128, va + 1152, va + 3200
        root = (0x47585201, 128, 1, 1, 1, 1, 1, 16, bindings, images, 0,
                images, samplers, 0, samplers, 0, samplers + 1024, 0) + (0,) * 14
        records, views, ranges = {}, [], []

        def record(address, count, *fields):
            records[address] = struct.pack(f'<{count}I', *fields, *([0] * (count - len(fields))))

        for index in range(32):
            base = 0x10000 + index * 4096
            ranges.append((base, base + 4096, None))
            views.append(dict(allocation=dict(physical=base, bytes=4096), offset=0, bytes=8))
            if index < 16:
                continue
            slot = 31 - index
            level = 0x4000 + slot * 128
            record(bindings + slot * 64, 16, 0x47584201, 64, 1, 1, 1, 1, 1, slot, slot, slot)
            record(samplers + slot * 64, 16, 0x47585301, 64, 1, 1, 1, 1, slot, 0, 0, 1, 1)
            record(images + slot * 128, 32, 0x47584901, 128, 1, 1, 1, 1, slot, 0, 3, 0, 0,
                   2, 1, 1, 1, base, base + 8, 0, 0, level)
            record(level, 32, 0x47584c01, 128, 1, 1, 1, 1, 0, 0, 0, base, base + 8, 0,
                   base, 2, 1, 1, 1, 8, 0, 0, 0, 0, 0, 0, 4)
            records[base] = bytes((20 - slot, 159 - slot, 224, 255, 36 - slot, 159 - slot, 225, 255))

        def check(inputs, writable=()):
            space = SimpleNamespace(read=lambda a, n: records[a][:n], physical=lambda a, n: a)
            return verify_combo_texture_table(SimpleNamespace(ranges=ranges), space, writable, set(),
                                              inputs, 1, va, root, True, split=True)

        self.assertEqual(check(views), {start for start, _, _ in ranges[16:]})
        for name, inputs in (('missing', views[:-1]), ('vertex alias', views[:-1] + [views[0]]),
                             ('swapped', views[:-2] + views[-2:][::-1]),
                             ('offset', views[:-1] + [dict(views[-1], offset=4)])):
            with self.subTest(name=name), self.assertRaises(ValueError):
                check(inputs)
        end = ranges[-1][1]
        with self.assertRaisesRegex(ValueError, 'texture allocation'):
            check(views, [(end - 1, end)])

    def test_dual_stage_targets_and_indexed_masks(self):
        from native_sample_owner_oracle import dual_stage_indexed_pixel, dual_stage_pixel

        self.assertEqual([tuple(dual_stage_pixel(i)) for i in range(4)],
                         [(210, 8, 45, 238), (218, 24, 125, 190), (39, 40, 41, 42), (40, 41, 42, 42)])
        self.assertEqual([tuple(dual_stage_pixel(i, split=True)) for i in range(4)],
                         [(210, 8, 45, 238), (218, 24, 157, 222), (39, 40, 41, 42), (40, 41, 42, 42)])
        self.assertEqual([tuple(dual_stage_indexed_pixel(i)) for i in range(4)],
                         [(242, 72, 117, 238), (186, 64, 53, 9), (0, 24, 31, 51), (40, 41, 42, 9)])

    def test_dual_stage_masked_samples_and_attachment_one_resolve(self):
        from native_sample_owner_oracle import dual_stage_sample_row, resolve_rgba8_pixel

        clear = bytes((32, 64, 72, 9))
        for slot, color in enumerate(((242, 72, 117, 238), (186, 64, 85, 9),
                                      (0, 24, 31, 51), (40, 41, 42, 9))):
            with self.subTest(slot=slot):
                for row in (0, 3):
                    self.assertEqual(dual_stage_sample_row(slot, row, 4), clear * 16)
                for row in (1, 2):
                    self.assertEqual(dual_stage_sample_row(slot, row, 4),
                                     clear * 2 + bytes(color) * 2 + clear * 12)
        pixel = dual_stage_sample_row(1, 2, 4)[:16]
        self.assertEqual(resolve_rgba8_pixel(pixel, 4), bytes((109, 64, 79, 9)))
        clear_depth = (0x01ffffff, 0x01400000, 0x02ffffff, 0x02400000)
        tested_depth = (0xfe800000, 0x00400000, 0x03ffffff, 0x03400000)
        self.assertEqual(dual_stage_sample_row(4, 1, 1), struct.pack('<4I', *tested_depth))
        for x, (old, new) in enumerate(zip(clear_depth, tested_depth, strict=True)):
            self.assertEqual(struct.unpack_from('<4I', dual_stage_sample_row(4, 0, 4), x * 16),
                             (old, old, old, old))
            self.assertEqual(struct.unpack_from('<4I', dual_stage_sample_row(4, 2, 4), x * 16),
                             (old, old, new, new))

    def test_dual_stage_program_rejects_wrong_offsets_units_and_parameter_pairs(self):
        from native_sample_owner_oracle import verify_dual_stage_program

        # Minimal sequences observed by the oracle, not an executable shader.
        words = [0x01f00593, 0x00000613, 0x0ec5868b,  # defaults[0].x
                 0x01f00593, 0x00001637, 0xffc60613, 0x0ec5868b]  # defaults[255].w
        for block in range(12):
            words.extend((block << 20 | 0x593, 0x4637, 0xffc60613, 0x0ec5868b))
        for unit in range(16):
            if unit % 8 == 0:
                words.extend(0x0e00002b | pair << 12 for pair in range(8))
            words.extend((0x5e003d57 | unit << 15, 0x13bd0b2b))

        def check(sequence):
            verify_dual_stage_program(struct.pack(f'<{len(sequence)}I', *sequence))

        check(words)
        for label, index, mask in (('default offset', 5, 4 << 20), ('block offset', 9, 4 << 20),
                                   ('block selector', 7, 1 << 20), ('second parameter tuple', -17, 1 << 12),
                                   ('unit', -2, 1 << 15), ('component', -1, 1 << 12)):
            with self.subTest(label=label), self.assertRaises(ValueError):
                changed = words.copy()
                changed[index] ^= mask
                check(changed)
        with self.assertRaises(ValueError):
            check(words[:-2])

    def test_resource_bounds_require_both_probes_to_match_all_three_banks(self):
        sample, joint = joint_sample_profiles(joint_sample_inputs=True, resource_bounds=True)
        wire = protocol.bridge_profile_bytes(sample, owner_profile=SAMPLE_JOINT_RESOURCE_PROFILE, joint_profile=joint)
        self.assertEqual(wire[:12], b'OGNP0004' + struct.pack('<I', 116))
        for address, value, mask in ((0x368, 0xfbfe7ff, 1 << 25), (0x368, 0xfbfe7ff, 1 << 27),
                                     (0x3ac, 255, 128), (0x4f8, 127, 64)):
            for side in ('sample', 'joint'):
                a, b = copy.deepcopy((sample, joint))
                word = next(w for w in (a if side == 'sample' else b)['words'] if w['address'] == address)
                self.assertEqual(word['value'], value)
                word['value'] ^= mask
                with self.assertRaises(ValueError):
                    protocol.bridge_profile_bytes(a, owner_profile=SAMPLE_JOINT_RESOURCE_PROFILE, joint_profile=b)

    def test_fragment_buffers_require_matching_sample_and_joint_discovery(self):
        sample, joint = joint_sample_profiles(joint_sample_inputs=True, fragment_buffers=True)
        ordinary, previous = joint_sample_profiles(joint_sample_inputs=True, ordered_dither=True)
        wire = protocol.bridge_profile_bytes(sample, owner_profile=SAMPLE_JOINT_BUFFER_PROFILE, joint_profile=joint)
        self.assertEqual(wire[:12], b'OGNP0004' + struct.pack('<I', 116))
        self.assertEqual([(a, b) for a, b in zip(joint['words'], previous['words']) if a != b],
                         [({'address': 0x4f8, 'value': 31}, {'address': 0x4f8, 'value': 15})])
        for selected, other in ((sample, previous), (ordinary, joint), (sample, None),
                                (sample, joint_sample_profiles(fragment_buffers=True)[1])):
            with self.assertRaises(ValueError):
                protocol.bridge_profile_bytes(selected, owner_profile=selected['ownerProfile'], joint_profile=other)
        for side in ('sample', 'joint'):
            a, b = copy.deepcopy((sample, joint))
            next(w for w in (a if side == 'sample' else b)['words'] if w['address'] == 0x4f8)['value'] ^= 16
            with self.assertRaises(ValueError):
                protocol.bridge_profile_bytes(a, owner_profile=SAMPLE_JOINT_BUFFER_PROFILE, joint_profile=b)

    def test_ordered_dither_requires_matching_sample_and_joint_discovery(self):
        old_sample, old_joint = joint_sample_profiles(joint_sample_inputs=True)
        sample, joint = joint_sample_profiles(joint_sample_inputs=True, ordered_dither=True)
        wire = protocol.bridge_profile_bytes(sample, owner_profile=SAMPLE_JOINT_DITHER_PROFILE, joint_profile=joint)
        self.assertEqual(wire[:8], b'OGNP0004')
        differences = [(b['address'], b['value']) for a, b in zip(old_sample['words'], sample['words']) if a != b]
        self.assertEqual(differences, [(0x520, 0x47535307), (0x528, 7), (0x52c, 2047)])
        for owner, selected, other in (
                (SAMPLE_JOINT_GEOMETRY_PROFILE, old_sample, joint),
                (SAMPLE_JOINT_DITHER_PROFILE, sample, old_joint),
                (SAMPLE_JOINT_DITHER_PROFILE, old_sample, joint),
                (SAMPLE_JOINT_DITHER_PROFILE, sample, None),
                (SAMPLE_JOINT_DITHER_PROFILE, sample, joint_sample_profiles(ordered_dither=True)[1])):
            with self.assertRaises(ValueError):
                protocol.bridge_profile_bytes(selected, owner_profile=owner, joint_profile=other)

    def test_shared_bridge_binds_both_observations(self):
        for joint_sample_inputs, magic in ((False, 0x474a5005), (True, 0x474a5006)):
            with self.subTest(joint_sample_inputs=joint_sample_inputs):
                sample, joint = joint_sample_profiles(joint_sample_inputs=joint_sample_inputs)
                wire = protocol.bridge_profile_bytes(sample, owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE,
                                                     joint_profile=joint)
                self.assertEqual(wire[:12], b'OGNP0004' + struct.pack('<I', 116))
                self.assertEqual(len(wire), 984)
                self.assertEqual(struct.unpack_from('<II', wire, 12 + 112 * 8), (0x600, magic))
                with self.assertRaisesRegex(ValueError, 'requires joint and sample discovery'):
                    protocol.bridge_profile_bytes(sample, owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE)
                joint['registers'][-1]['value'] ^= 2 << 16
                with self.assertRaisesRegex(ValueError, 'different auxiliary registers'):
                    protocol.bridge_profile_bytes(sample, owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE,
                                                  joint_profile=joint)
        self.assertEqual(protocol.bridge_profile_bytes(profile(), owner_profile=SAMPLE_PROFILE),
                         protocol.profile_bytes(profile()))

    def test_exact_profile_and_no_cross_factory_relabel(self):
        good = profile()
        wire = protocol.profile_bytes(good)
        self.assertEqual(wire[:12], b'OGNP0002' + struct.pack('<I', 112))
        self.assertEqual(len(wire), 952)
        for n in range(112):
            bad = copy.deepcopy(good); bad['words'][n]['value'] ^= 1
            with self.assertRaises(ValueError): protocol.profile_bytes(bad)
        for key, value in [('schema', 'opengpu-compute-owner-profile-v3'),
                ('ownerProfile', 'two-cu-vga60-owner-v2'), ('ownerResourceStage', 'geometry-compute'),
                ('fullResourceQualification', True), ('gpuExecution', True), ('resetCount', True)]:
            bad = copy.deepcopy(good); bad[key] = value
            with self.assertRaises(ValueError): protocol.profile_bytes(bad)
        for field in ('words', 'registers'):
            bad = copy.deepcopy(good); bad[field].reverse()
            with self.assertRaises(ValueError): protocol.profile_bytes(bad)
        for n in range(5):
            bad = copy.deepcopy(good); bad['registers'][n]['value'] = 0
            with self.assertRaises(ValueError): protocol.profile_bytes(bad)
        floating=profile(IMAGE_FLOAT_PROFILE)
        with self.assertRaises(ValueError):protocol.profile_bytes(floating)
        self.assertNotEqual(protocol.profile_bytes(floating,owner_profile=IMAGE_FLOAT_PROFILE),wire)
        coverage=profile(SAMPLE_COVERAGE_PROFILE)
        self.assertNotEqual(protocol.profile_bytes(coverage,owner_profile=SAMPLE_COVERAGE_PROFILE),wire)
        interpolation=profile(SAMPLE_INTERPOLATION_PROFILE)
        raster_mask=profile(SAMPLE_RASTER_MASK_PROFILE)
        pixel_mask=profile(SAMPLE_PIXEL_MASK_PROFILE)
        center_coverage=profile(SAMPLE_CENTER_COVERAGE_PROFILE)
        self.assertNotEqual(protocol.profile_bytes(interpolation,owner_profile=SAMPLE_INTERPOLATION_PROFILE),
                            protocol.profile_bytes(coverage,owner_profile=SAMPLE_COVERAGE_PROFILE))
        for original,other in ((good,floating),(floating,good),(good,coverage),(coverage,good),
                               (coverage,interpolation),(interpolation,coverage),
                               (interpolation,raster_mask),(raster_mask,interpolation),
                               (raster_mask,pixel_mask),(pixel_mask,raster_mask),
                               (pixel_mask,center_coverage),(center_coverage,pixel_mask)):
            bad=copy.deepcopy(original)
            bad.update(ownerProfile=other['ownerProfile'],ownerResourceStage=other['ownerResourceStage'])
            with self.assertRaises(ValueError):protocol.profile_bytes(bad,owner_profile=original['ownerProfile'])
            bad=copy.deepcopy(original);bad['words']=copy.deepcopy(other['words'])
            with self.assertRaises(ValueError):protocol.profile_bytes(bad,owner_profile=original['ownerProfile'])

    def test_cpp_actual_mmio_observation_and_wire_interoperation(self):
        self.check_cpp_actual_mmio_observation([],SAMPLE_PROFILE)
        self.check_cpp_actual_mmio_observation(['-DOPENGPU_OWNER_IMAGE_FLOAT_STAGE=1'],IMAGE_FLOAT_PROFILE)
        self.check_cpp_actual_mmio_observation(['-DOPENGPU_OWNER_SAMPLE_COVERAGE_STAGE=1'],SAMPLE_COVERAGE_PROFILE)
        self.check_cpp_actual_mmio_observation(['-DOPENGPU_OWNER_SAMPLE_INTERPOLATION_STAGE=1'],SAMPLE_INTERPOLATION_PROFILE)
        self.check_cpp_actual_mmio_observation(['-DOPENGPU_OWNER_SAMPLE_RASTER_MASK_STAGE=1'],SAMPLE_RASTER_MASK_PROFILE)
        self.check_cpp_actual_mmio_observation(['-DOPENGPU_OWNER_SAMPLE_PIXEL_MASK_STAGE=1'],SAMPLE_PIXEL_MASK_PROFILE)
        self.check_cpp_actual_mmio_observation(['-DOPENGPU_OWNER_SAMPLE_CENTER_COVERAGE_STAGE=1'],
                                              SAMPLE_CENTER_COVERAGE_PROFILE)
        self.check_cpp_actual_mmio_observation(['-DOPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE=1'],
                                              SAMPLE_JOINT_GEOMETRY_PROFILE)

    def test_cpp_resource_bounds_discovery(self):
        self.check_cpp_actual_mmio_observation(['-DOPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE=1',
                                                '-DOPENGPU_OWNER_ORDERED_DITHER_STAGE=1',
                                                '-DOPENGPU_OWNER_FRAGMENT_BUFFERS_STAGE=1',
                                                '-DOPENGPU_OWNER_RESOURCE_BOUNDS_STAGE=1'],
                                               SAMPLE_JOINT_RESOURCE_PROFILE)

    def test_cpp_fragment_buffer_discovery(self):
        self.check_cpp_actual_mmio_observation(['-DOPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE=1',
                                                '-DOPENGPU_OWNER_ORDERED_DITHER_STAGE=1',
                                                '-DOPENGPU_OWNER_FRAGMENT_BUFFERS_STAGE=1'],
                                               SAMPLE_JOINT_BUFFER_PROFILE)

    def test_cpp_ordered_dither_discovery(self):
        self.check_cpp_actual_mmio_observation(['-DOPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE=1',
                                                '-DOPENGPU_OWNER_ORDERED_DITHER_STAGE=1'],
                                               SAMPLE_JOINT_DITHER_PROFILE)

    def check_cpp_actual_mmio_observation(self,selection,owner_profile):
        parent = ROOT / '.artifacts'; parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='sample-owner-cpu-', dir=parent) as temporary:
            compiler = shlex.split(os.environ.get('CXX', 'c++'))
            flags = ['-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-pedantic']
            if os.environ.get('OPENGPU_TEST_SANITIZERS') == '1':
                flags += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
            binary = Path(temporary) / 'peer'
            env = dict(os.environ, TMPDIR=temporary)
            subprocess.run([*compiler, *flags, *selection, '-I', str(ROOT/'scripts/test_stubs/native_host'),
                str(ROOT/'scripts/test_native_sample_owner.cpp'), '-o', str(binary)], env=env, check=True)
            output = subprocess.check_output([str(binary), '--json'], env=env, text=True, timeout=60)
            def unique(pairs):
                result = {}
                for key, value in pairs:
                    self.assertNotIn(key, result, 'duplicate C++ receipt key')
                    result[key] = value
                return result
            observed, held, retired = [json.loads(line, object_pairs_hook=unique) for line in output.splitlines()]
            self.assertEqual(protocol.profile_bytes(observed,owner_profile=owner_profile),
                             protocol.profile_bytes(profile(owner_profile),owner_profile=owner_profile))
            held_wire=protocol.held_bytes(held,owner_profile=owner_profile)
            retired_wire=protocol.retired_bytes(retired,held,owner_profile=owner_profile)
            self.assertEqual((len(held_wire), len(retired_wire)), (92, 108))
            self.assertEqual(held_wire[:8], b'OGNSH001')
            self.assertEqual(retired_wire[:8], b'OGNSR001')
            words = struct.unpack('<15IQ4I', held_wire[8:])
            self.assertEqual(words[5:7], (0x12345678, 0x89abcdef))
            self.assertEqual(words[15], 0x100000040)
            if owner_profile == SAMPLE_RASTER_MASK_PROFILE:
                continued = dict(held, record=1)
                resolved = dict(retired, record=1)
                self.assertEqual(protocol.held_bytes(continued, owner_profile=owner_profile, record=1)[8:12],
                                 struct.pack('<I', 1))
                self.assertEqual(protocol.retired_bytes(resolved, continued, owner_profile=owner_profile,
                                                        record=1)[8:12], struct.pack('<I', 1))
                with self.assertRaises(ValueError):
                    protocol.retired_bytes(resolved, held, owner_profile=owner_profile, record=1)
                with self.assertRaises(ValueError):
                    protocol.held_bytes(continued, owner_profile=owner_profile)
            bad=copy.deepcopy(retired)
            bad['ownerProfile']=IMAGE_FLOAT_PROFILE if owner_profile==SAMPLE_PROFILE else SAMPLE_PROFILE
            with self.assertRaises(ValueError):protocol.retired_bytes(bad,held,owner_profile=owner_profile)
            for n in range(12):
                bad = copy.deepcopy(retired); bad['gnx'][n] ^= 1
                with self.assertRaises(ValueError): protocol.retired_bytes(bad,held,owner_profile=owner_profile)
            for key, value in [('appendReadBytes', 1), ('heldStatus', 2|4), ('heldIrqAsserted', 1),
                    ('ownerProfile', 'two-cu-vga60-owner-v1'), ('clockQualified', True),
                    ('schema', 'opengpu-compute-owner-held-v1')]:
                bad = copy.deepcopy(held); bad[key] = value
                with self.assertRaises(ValueError): protocol.held_bytes(bad,owner_profile=owner_profile)
            self.assertNotEqual(protocol.cleanup_authorization()[:8], held_wire[:8])
            self.assertEqual(protocol.final_authorization(), b'OGNSOK01\x01\x00\x00\x00')
            subprocess.run([*compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pedantic',
                '-fsyntax-only', '-I', str(ROOT/'scripts/test_stubs/native_host'),
                str(ROOT/'scripts/native_sample_owner_driver.cpp')], env=env, check=True)


if __name__ == '__main__':
    unittest.main()
