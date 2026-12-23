#!/usr/bin/env python3
"""CPU-only oracle rejection tests. These fabricated bytes never qualify a DUT."""
from pathlib import Path
import struct
import tempfile
import unittest
from compute_checked_gather_source import public_image_fault_plan, check_indirect_counts, verify_flow_program, verify_offset_program, verify_public_gles31
from compute_owner_cases import (COMPUTE_LOOP_SCHEMAS, LOOP_BARRIER_CASE, SHARED_BARRIER_MASK_CASE,
                                 STORAGE_LOOP_CASE, STORAGE_LOOP_SCHEMA, WORKGROUP_BARRIER_CASES)
from compute_owner_oracle import SparseMemory, expected_shared, fp32_fma_bits, verify, union_original_memory

ROOT = Path(__file__).resolve().parents[1]


def memory(path, output=None, corrupt=()):
    pages = {0x1000: bytearray(4096), 0x2000: bytearray(struct.pack('<I', 0xdeadbeef) * 1024),
             0x3000: bytearray(struct.pack('<I', 0xdeadbeef) * 1024)}
    if output is not None:
        for offset in range(0, len(output), 4096):
            chunk = output[offset:offset + 4096]
            pages[0x2000 + offset][:len(chunk)] = chunk
    for address, value in corrupt:
        pages[address & ~4095][address & 4095] ^= value
    with path.open('wb') as f:
        f.write(b'OGMEM001' + struct.pack('<II', 2, 3))
        f.write(struct.pack('<QQII', 0x1000, 0x2000, 0, 0))
        f.write(struct.pack('<QQII', 0x2000, 0x4000, 0, 0))
        for address, page in pages.items():
            f.write(struct.pack('<Q', address) + page)


class OracleTests(unittest.TestCase):
    def test_cross_page_indirect_counts(self):
        va = 0xb2000000
        args = dict(version=2, flags=1, context=7, handle=8, size=8192, offset=4092,
                    snapshot_size=8192, va=va, snapshot_offset=4092, x=1, y=1, z=1,
                    source=0x4000, snapshot=0x6000)
        registers = {0xf4: va, 0xfc: 8192, 0x104: 4092, 0xd0: va + 4092, 0x14c: 0x80400001}
        data = bytearray(0x8000)
        data[0x4000:0x6000] = b'\x6b' * 8192
        for base in (0x4000, 0x6000):
            struct.pack_into('<3I', data, base + 4092, 1, 1, 1)
        struct.pack_into('<I', data, 0x1000 + (va >> 22) * 4, 2 << 10 | 1)
        struct.pack_into('<II', data, 0x2000, 6 << 10 | 0x243, 7 << 10 | 0x243)

        class Counts:
            ranges = [(0x4000, 0x6000, 0), (0x6000, 0x8000, 0)]

            @staticmethod
            def read(address, size):
                return data[address:address + size]

        check_indirect_counts(Counts, 7, args, [], registers)
        for address in (0x4000, 0x4ffc, 0x5004, 0x6ffc, 0x7004, 0x2000, 0x2004):
            data[address] ^= 4
            with self.assertRaises(ValueError):
                check_indirect_counts(Counts, 7, args, [], registers)
            data[address] ^= 4
        with self.assertRaises(ValueError):
            check_indirect_counts(Counts, 7, args, [(0x7000, 0x7004)], registers)
        with self.assertRaises(ValueError):
            check_indirect_counts(Counts, 7, args, [], {**registers, 0xd0: va})

    def test_fp32_exact_fused_rounding(self):
        # Fixed bit patterns include ties on both sides of the normal
        # threshold, exact cancellation and a product that overflows alone.
        cases = (
            (0x3f800001, 0x3f7ffffe, 0xbf800000, 0xa8800000),
            (0xbf800001, 0x3f7ffffe, 0x3f800000, 0x28800000),
            (0x7f7fffff, 0x40000000, 0xff7fffff, 0x7f7fffff),
            (0xff7fffff, 0x40000000, 0, 0xff800000),
            (1, 0x3f000000, 0, 0), (1, 0x3f000000, 1, 2),
            (0x80000001, 0x3f000000, 0, 0x80000000),
            (1, 0x3f000000, 0x007fffff, 0x00800000),
            (1, 0x3f000000, 0x00800001, 0x00800002),
            (0x3f800000, 0x3f800000, 0xbf800000, 0),
            (0x80000000, 0x40000000, 0x80000000, 0x80000000),
            (0, 0xc0000000, 0, 0),
            (0x7f800000, 0, 1, 0x7fc00000),
            (0xff800000, 0x3f800000, 0x7f800000, 0x7fc00000),
            (0xbf800000, 0x7f800000, 1, 0xff800000),
            (0x7f800001, 0x40000000, 0, 0x7fc00000),
            (0x3f800000, 0x3f800000, 0xffc12345, 0x7fc00000),
        )
        for a, b, c, expected in cases:
            with self.subTest(a=a, b=b, c=c):
                self.assertEqual(fp32_fma_bits(a, b, c), expected)

    def test_compute_flow_order_and_termination(self):
        fence, join = 0x0330000f, 0x205b
        write = [0x3a0b002b, 0x437c002b, fence]
        # Loop at 0..14, nested conditional at 5..12 and backedge 13 -> 1.
        program = [0x02003c5b, 0x02001a5b, *write, 0x00003e5b, 0x00000a5b,
                   *write, join, join, join, 0xfd1ff06f, join, fence,
                   *write, *write, fence, 0x30500073, 0xa5a5a5a5]
        verify_flow_program(program)
        for index, replacement in ((1, 0x0200185b), (6, 0x0000045b), (7, 0), (8, 0), (9, 0),
                                   (12, 0), (13, 0xfd5ff06f), (14, 0), (15, 0), (17, 0x30500073),
                                   (22, 0), (23, 0), (24, 1)):
            with self.subTest(index=index), self.assertRaises(ValueError):
                changed = program.copy()
                changed[index] = replacement
                verify_flow_program(changed)

    def test_compute_offset_captures_before_each_sample(self):
        tail = [0x5e054b57, 0x0f9cb02b, 0x0f9cc02b, 0x0f9cd02b, 0x0f6ce02b, 0x0f9cf02b, 0x137c0d2b]
        program = [0x01f00513, *tail, 0x0e100513, *tail]
        verify_offset_program(program)
        for i in range(len(program)):
            with self.subTest(word=i), self.assertRaises(ValueError):
                changed = program.copy()
                changed[i] ^= 0x100000 if i % 8 == 0 else 1
                verify_offset_program(changed)
        with self.assertRaises(ValueError):
            verify_offset_program(program[:7] + program[8:] + program[7:8])

    def test_bounded_fetch_preserves_endpoints_and_zeroes_both_misses(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='compute-bounds-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            memory(initial)
            description = dict(outputPhysical=0x2000, gather={'bounded': 1})
            expected = b''.join(struct.pack('<4I', red, 65536, 40, 43) for red in (11, 37, 0, 0))
            memory(returned, expected)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify_public_gles31(before, after, description)
            # Missing X drops 13 from the first gather result. Reading
            # past the four-byte block adds the original 53 to the second.
            mutations = [(offset, 91) for offset in (0, 16, 32, 48, 64)]
            for lane in range(4):
                mutations.extend(((16 * lane + 8, 40 ^ 27), (16 * lane + 12, 43 ^ 96)))
            for offset, mask in mutations:
                memory(returned, expected, [(0x2000 + offset, mask)])
                with self.subTest(offset=offset), SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, description)

    def test_indirect_counter_accepts_only_two_in_range_increments(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='counter-tail-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            description = dict(outputPhysical=0x2000, gather=dict(bounded=1, counterPhysical=0x1000))
            memory(initial, corrupt=[(0x1010, 3), (0x1014, 19)])
            for first, second in ((3, 4), (4, 3)):
                expected = b''.join(struct.pack('<4I', red, 65536, 40, 43 + old)
                                    for red, old in zip((11, 37, 0, 0), (first, 0, second, 0)))
                valid = [(0x1010, 5), (0x1014, 19)]
                memory(returned, expected, valid)
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    verify_public_gles31(before, after, description)
                # Duplicate old values, excluded lanes, final count and neighboring word.
                for address in (0x200c, 0x202c, 0x201c, 0x203c, 0x1010, 0x1014):
                    memory(returned, expected, [*valid, (address, 1)])
                    with self.subTest(address=address), SparseMemory(initial) as before, SparseMemory(returned) as after:
                        with self.assertRaises(ValueError):
                            verify_public_gles31(before, after, description)

    def test_fetch_watchdog_excludes_data_and_rejects_even_admitted_image_updates(self):
        from compute_checked_gather_source import fetch_line_plan
        from compute_owner_oracle import verify_byte_changes
        recipe = dict(codePhysical=0x1000, codeBytes=128)
        self.assertEqual(fetch_line_plan(recipe, [(0x1080, 0x1100)]),
                         struct.pack('<8sQQ', b'OGCFS001', 0x1000, 0x1040))
        for addr in (0x1000, 0x1040, 0x107c):
            with self.subTest(addr=addr), self.assertRaises(ValueError):
                fetch_line_plan(recipe, [(addr, addr + 4)])
        with self.assertRaises(ValueError):
            fetch_line_plan(dict(recipe, codePhysical=0x1004), [])
        with tempfile.TemporaryDirectory() as directory:
            src, dst = Path(directory) / 'before', Path(directory) / 'after'
            memory(src, bytes(32))
            with SparseMemory(src) as before:
                for changes in ([(0x2000, 1), (0x2010, 1)], [(0x1000, 1)], [(0x3fff, 1)]):
                    memory(dst, bytes(32), changes)
                    with self.subTest(changes=changes), SparseMemory(dst) as after, self.assertRaises(ValueError):
                        verify_byte_changes(before, after, [])

    def test_watchdog_guards_other_lanes_outputs_and_descriptors(self):
        from compute_checked_gather_source import verify_watchdog_memory
        with tempfile.TemporaryDirectory() as directory:
            src, dst = Path(directory) / 'before', Path(directory) / 'after'
            memory(src, bytes(32))
            source = dict(inputPhysical=0x2000)
            with SparseMemory(src) as before:
                valid = [(0x2000, 1), (0x2010, 1)]
                memory(dst, bytes(32), valid)
                with SparseMemory(dst) as after:
                    verify_watchdog_memory(before, after, source)
                for changes in ([], valid[:1], valid[1:], *([*valid, (addr, 2)]
                                for addr in (0x2004, 0x2000, 0x1000, 0x3000))):
                    memory(dst, bytes(32), changes)
                    with self.subTest(changes=changes), SparseMemory(dst) as after, self.assertRaises(ValueError):
                        verify_watchdog_memory(before, after, source)

    def test_public_image_fault_targets_only_original_r32ui_line(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='image-fault-', dir=parent) as directory:
            path = Path(directory) / 'original'
            memory(path, struct.pack('<8I', 0, *range(0x3f800001, 0x3f800007), 0x80000000))
            source = dict(imageAtomics=True, inputPhysical=0x2000)
            with SparseMemory(path) as initial:
                self.assertEqual(public_image_fault_plan(initial, source),
                                 struct.pack('<8sQQ', b'OGCFS001', 0x2000, 0x2040))
                for change in (dict(inputPhysical=0x2004), dict(inputPhysical=0x2040),
                               dict(imageTarget=1), dict(imageBounds=True), dict(imageContention=True)):
                    with self.subTest(change=change), self.assertRaises(ValueError):
                        public_image_fault_plan(initial, dict(source, **change))

    def test_compute_image_atomic_old_values_and_guard_bytes(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='image-atomics-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            description = dict(imageAtomics=True, inputPhysical=0x2000,
                               gather=dict(physical=0x2040), outputPhysical=0x2080)
            counts = list(range(17, 25))
            floats = [0x80000000, 0, 0xbf800000, 0x3f800000] * 2
            guard = bytes([0xa5]) * 32
            memory(initial, struct.pack('<8I', *counts) + guard + struct.pack('<8I', *floats) + guard + bytes(64))
            expected = (struct.pack('<8I', *range(18, 26)) + guard + struct.pack('<8I', *counts) + guard +
                        b''.join(struct.pack('<II', count, bits) for count, bits in zip(counts, floats)))
            memory(returned, expected)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify_public_gles31(before, after, description)
            for offset in (0, 28, 32, 64, 92, 96, 128, 135, 188, 192):
                memory(returned, expected, [(0x2000 + offset, 0x80)])
                with self.subTest(offset=offset), SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, description)

    def test_full_image_group_checks_last_lane_and_guards(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='image-group-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            description = dict(imageAtomics=True, imageGroup=(4, 4, 8), inputPhysical=0x2000,
                               gather=dict(physical=0x2200), outputPhysical=0x2400)
            counts = struct.pack('<128I', *range(1, 129))
            floats = struct.pack('<128I', *range(0xbf800000, 0xbf800080))
            memory(initial, counts + floats + bytes(1024))
            pairs = b''.join(struct.pack('<II', i + 1, 0xbf800000 + i) for i in range(128))
            expected = struct.pack('<128I', *range(2, 130)) + counts + pairs
            memory(returned, expected)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify_public_gles31(before, after, description)
            for address in (0x21fc, 0x23fc, 0x2400, 0x25fc, 0x27f8, 0x27fc, 0x2800):
                memory(returned, expected, [(address, 1)])
                with self.subTest(address=address), SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, description)

    def test_shared_group_checks_peer_contribution(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='shared-image-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            description = dict(imageAtomics=True, imageGroup=(128, 1, 1), sharedGroup=True,
                               inputPhysical=0x2000, gather=dict(physical=0x2200), outputPhysical=0x2400)
            memory(initial, bytes(2048))
            for peer, stripes in ((16, 32), (0, 32), (16, 31)):
                sums = [(stripes * (0xa1000000 + (i ^ peer) + 64 * (stripes - 1))) & 0xffffffff
                        for i in range(128)]
                memory(returned, struct.pack('<128I', *sums) + bytes(1536))
                with self.subTest(peer=peer, stripes=stripes), SparseMemory(initial) as before, SparseMemory(returned) as after:
                    if peer == 16 and stripes == 32:
                        verify_public_gles31(before, after, description)
                    else:
                        with self.assertRaises(ValueError):
                            verify_public_gles31(before, after, description)

    def test_shared_xyz_group_rejects_transposed_coordinates(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='shared-xyz-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            for height in (3, 4):
                description = dict(imageAtomics=True, imageGroup=(4, height, 8), sharedGroup=True,
                                   inputPhysical=0x2000, gather=dict(physical=0x2200), outputPhysical=0x2400)
                memory(initial, bytes(2048))
                for transposed in (False, True):
                    sums = []
                    for z in range(8):
                        for y in range(height):
                            for x in range(4):
                                peer = ((z * height + y) * 4 + x) ^ 16
                                tag = (z << 16) | ((x << 8) | y if transposed else (y << 8) | x)
                                sums.append((32 * (0xa1000000 + peer + 16 * height * 31) + tag) & 0xffffffff)
                    memory(returned, struct.pack(f'<{len(sums)}I', *sums).ljust(2048, b'\0'))
                    with SparseMemory(initial) as before, SparseMemory(returned) as after:
                        if transposed:
                            with self.assertRaises(ValueError):
                                verify_public_gles31(before, after, description)
                        else:
                            verify_public_gles31(before, after, description)

    def test_compute_image_bounds_require_zero_returns_and_untouched_texels(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='image-bounds-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            description = dict(imageAtomics=True, imageBounds=True, inputPhysical=0x2000,
                               gather=dict(physical=0x2040), outputPhysical=0x2080)
            data = bytearray([0xa5] * 192)
            struct.pack_into('<8I', data, 0, *range(10, 18))
            struct.pack_into('<8I', data, 64, *range(20, 28))
            memory(initial, data)
            struct.pack_into('<8I', data, 0, 11, 12, 13, 13, 14, 16, 17, 18)
            struct.pack_into('<8I', data, 64, 10, 11, 12, 23, 24, 15, 16, 17)
            struct.pack_into('<16I', data, 128, 0, 0, 10, 20, 11, 21, 12, 22,
                             15, 25, 16, 26, 17, 27, 0, 0)
            memory(returned, data)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify_public_gles31(before, after, description)
            for offset in (0, 12, 16, 28, 32, 60, 76, 80, 96, 128, 132, 184, 188):
                memory(returned, data, [(0x2000 + offset, 1)])
                with self.subTest(offset=offset), SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, description)

    def test_compute_image_y_bounds_reject_row_aliases_and_stale_returns(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='image-y-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            for mip, start, span in ((0, 0, 128), (2, 768, 960)):
                description = dict(imageAtomics=True, imageBounds=True, imageBoundsY=True,
                                   imageMip=mip, imageTarget=0, inputPhysical=0x2000,
                                   gather=dict(physical=0x2000 + span), outputPhysical=0x2000 + 2 * span)
                data = bytearray([0xa5] * (2 * span + 64))
                for base, seed in ((start, 10), (start + span, 20)):
                    struct.pack_into('<4I', data, base, *range(seed, seed + 4))
                    struct.pack_into('<4I', data, base + 64, *range(seed + 4, seed + 8))
                memory(initial, data)
                struct.pack_into('<2I', data, start + 4, 12, 13)
                struct.pack_into('<2I', data, start + 68, 16, 17)
                struct.pack_into('<2I', data, start + span + 4, 11, 12)
                struct.pack_into('<2I', data, start + span + 68, 15, 16)
                struct.pack_into('<16I', data, 2 * span, 0, 0, 0, 0, 11, 21, 12, 22,
                                 15, 25, 16, 26, 0, 0, 0, 0)
                memory(returned, data)
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    verify_public_gles31(before, after, description)
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, dict(description, imageMip=2 - mip))
                for offset in range(0, len(data), 4):
                    memory(returned, data, [(0x2000 + offset, 1)])
                    with self.subTest(mip=mip, offset=offset), SparseMemory(initial) as before, SparseMemory(returned) as after:
                        with self.assertRaises(ValueError):
                            verify_public_gles31(before, after, description)

    def test_compute_image_layer_bounds_require_distinct_slices_and_zero_returns(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='image-z-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            for target, mip, span in ((1, 0, 256), (3, 0, 256), (1, 512, 896), (3, 1024, 1344)):
                description = dict(imageAtomics=True, imageBounds=True, imageTarget=target,
                                   imageMip=bool(mip), inputPhysical=0x2000,
                                   gather=dict(physical=0x2000 + span), outputPhysical=0x2000 + 2 * span)
                data = bytearray([0xa5] * (2 * span + 64))
                for row in range(4):
                    start = mip + row * 64
                    struct.pack_into('<2I', data, start, 10 + 2 * row, 11 + 2 * row)
                    struct.pack_into('<2I', data, span + start, 20 + 2 * row, 21 + 2 * row)
                memory(initial, data)
                for row, old in enumerate((11, 13, 15, 17)):
                    start = mip + row * 64 + 4
                    struct.pack_into('<I', data, start, old + 1)
                    struct.pack_into('<I', data, span + start, old)
                struct.pack_into('<16I', data, 2 * span, 0, 0, 0, 0, 11, 21, 13, 23,
                                 15, 25, 17, 27, 0, 0, 0, 0)
                memory(returned, data)
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    verify_public_gles31(before, after, description)
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, dict(description, imageMip=not mip))
                # Corrupt both neighboring levels, each selected row and the SSBO.
                offsets = range(0, len(data), 4) if not mip else (
                    0, mip - 4, mip + 4, mip + 68, mip + 132, mip + 196, mip + 256, span - 4,
                    span, span + mip - 4, span + mip + 4, span + mip + 256, 2 * span - 4, 2 * span)
                for offset in offsets:
                    memory(returned, data, [(0x2000 + offset, 1)])
                    with self.subTest(target=target, mip=mip, offset=offset), SparseMemory(initial) as before, SparseMemory(returned) as after:
                        with self.assertRaises(ValueError):
                            verify_public_gles31(before, after, description)

    def test_mip_plane_preserves_sibling_and_neighboring_levels(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='image-plane-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            for target, mip in ((1, 512), (3, 1024)):
                description = dict(imageAtomics=True, imageBounds=True, imageTarget=target,
                                   imageMip=True, imagePlane=True, inputPhysical=0x2000,
                                   gather=dict(physical=0x2600), outputPhysical=0x2c00)
                data = bytearray([0xa5] * 3136)
                for base, first in ((mip, 10), (1536 + mip, 20)):
                    for row in range(4):
                        struct.pack_into('<2I', data, base + row * 64, first + 2 * row, first + 2 * row + 1)
                memory(initial, data)
                for row, old in ((128, 14), (192, 16)):
                    struct.pack_into('<2I', data, mip + row, old + 1, old + 2)
                    struct.pack_into('<2I', data, 1536 + mip + row, old, old + 1)
                struct.pack_into('<16I', data, 3072, 0, 0, 0, 0, 14, 24, 15, 25,
                                 16, 26, 17, 27, 0, 0, 0, 0)
                memory(returned, data)
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    verify_public_gles31(before, after, description)
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, dict(description, imagePlane=False))
                for base in (mip, 1536 + mip):
                    for offset in (-64, 0, 64, 128, 136, 196, 256):
                        memory(returned, data, [(0x2000 + base + offset, 1)])
                        with SparseMemory(initial) as before, SparseMemory(returned) as after:
                            with self.assertRaises(ValueError):
                                verify_public_gles31(before, after, description)

    def test_compute_image_cube_bounds_require_six_distinct_faces(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='image-cube-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            description = dict(imageAtomics=True, imageBounds=True, imageTarget=2, inputPhysical=0x2000,
                               gather=dict(physical=0x2180), outputPhysical=0x2300)
            data = bytearray([0xa5] * 832)
            for face in range(6):
                struct.pack_into('<I', data, face * 64, 10 + face)
                struct.pack_into('<I', data, 384 + face * 64, 20 + face)
            memory(initial, data)
            for face in range(6):
                struct.pack_into('<I', data, face * 64, 11 + face)
                struct.pack_into('<I', data, 384 + face * 64, 10 + face)
            struct.pack_into('<16I', data, 768, 0, 0, 10, 20, 11, 21, 12, 22,
                             13, 23, 14, 24, 15, 25, 0, 0)
            memory(returned, data)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify_public_gles31(before, after, description)
            for offset in (*range(0, 768, 64), *range(4, 768, 64), *range(768, 832, 4)):
                memory(returned, data, [(0x2000 + offset, 1)])
                with self.subTest(offset=offset), SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, description)

    def test_cube_mip_separates_faces_rows_and_neighboring_levels(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='cube-mip-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            span = 2688
            for plane in (0, 5):
                description = dict(imageAtomics=True, imageBounds=True, imageTarget=2,
                                   imageMip=1, imagePlane=plane, inputPhysical=0x2000,
                                   gather=dict(physical=0x2000 + span), outputPhysical=0x2000 + 2 * span)
                data = bytearray([0xa5] * (2 * span + 64))
                for unit in range(2):
                    for row in range(12):
                        first = 100 * (unit + 1) + 2 * row
                        struct.pack_into('<2I', data, unit * span + 1536 + 64 * row, first, first + 1)
                memory(initial, data)
                indices = ([None, None, 20, 21, 22, 23, None, None] if plane else
                           [None, 3, 7, 11, 15, 19, 23, None])
                for lane, index in enumerate(indices):
                    pair = (0, 0)
                    if index is not None:
                        pair = (100 + index, 200 + index)
                        offset = 1536 + 64 * (index // 2) + 4 * (index % 2)
                        struct.pack_into('<I', data, offset, pair[0] + 1)
                        struct.pack_into('<I', data, span + offset, pair[0])
                    struct.pack_into('<2I', data, 2 * span + 8 * lane, *pair)
                memory(returned, data)
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    verify_public_gles31(before, after, description)
                    for wrong in (dict(imagePlane=5 - plane), dict(imagePlane=1), dict(imageMip=0)):
                        with self.assertRaises(ValueError):
                            verify_public_gles31(before, after, dict(description, **wrong))
                # Check every face, neighboring mips, padding and all returned words.
                for offset in (*range(0, 2 * span, 64), *range(4, 2 * span, 64),
                               *range(8, 2 * span, 64), *range(2 * span, len(data), 4)):
                    memory(returned, data, [(0x2000 + offset, 1)])
                    with self.subTest(plane=plane, offset=offset), SparseMemory(initial) as before, SparseMemory(returned) as after:
                        with self.assertRaises(ValueError):
                            verify_public_gles31(before, after, description)

    def test_compute_image_contention_requires_two_legal_histories(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='image-contention-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            description = dict(imageAtomics=True, imageContention=True, inputPhysical=0x2000,
                               gather=dict(physical=0x2040), outputPhysical=0x2080)
            data = bytearray(192)
            count, value = 0x3f800003, 0xbf800003
            struct.pack_into('<I', data, 12, count)
            struct.pack_into('<I', data, 76, value)
            memory(initial, data)
            # Different legal serializations of the two images.
            old = [None] * 8
            for lane in (4, 5, 1, 6, 2, 7, 0, 3):
                old[lane] = count
                count += 1 << lane
            for lane in (1, 4, 7, 0, 6, 3, 5, 2):
                struct.pack_into('<II', data, 128 + lane * 8, old[lane], value)
                value = old[lane]
            struct.pack_into('<I', data, 12, count)
            struct.pack_into('<I', data, 76, value)
            memory(returned, data)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify_public_gles31(before, after, description)
            for offset in (8, 12, 16, 72, 76, 80, 128, 132, 184, 188, 192):
                memory(returned, data, [(0x2000 + offset, 1)])
                with self.subTest(offset=offset), SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, description)
            # Preserve the multiset and final word but disconnect a cycle:
            # 4 now returns its own operand, and 7 bypasses 4.
            a, b = 132 + 4 * 8, 132 + 7 * 8
            data[a:a + 4], data[b:b + 4] = data[b:b + 4], data[a:a + 4]
            memory(returned, data)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                with self.assertRaisesRegex(ValueError, 'no legal source linearization'):
                    verify_public_gles31(before, after, description)

    def test_partial_storage_vector_preserves_three_excluded_words(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='storage-tail-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            memory(initial)
            description = dict(outputPhysical=0x2000, gather=dict(bounded=1), shortStorage=True)
            seed = 0xdeadbeef
            expected = b''.join(struct.pack('<4I', (red + seed + seed) & 0xffffffff, 65536, seed + 7, 83)
                                for red in (11, 37, 0)) + struct.pack('<4I', 0, seed, seed, seed)
            memory(returned, expected)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify_public_gles31(before, after, description)
            for offset in (8, 48, 52, 56, 60):
                memory(returned, expected, [(0x2000 + offset, 1)])
                with self.subTest(offset=offset), SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, description)

    def test_compute_offset_results_and_guards(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='compute-offset-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            memory(initial)
            expected = struct.pack('<8I', 11, 65536, 43, 19, 37, 65536, 43, 19) * 2
            description = dict(outputPhysical=0x2000, gather={'offset': 1})
            memory(returned, expected)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify_public_gles31(before, after, description)
            for offset in (8, 12, 56, 60, 64):
                memory(returned, expected, [(0x2000 + offset, 1)])
                with self.subTest(offset=offset), SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, description)

    def test_compute_flow_checks_inactive_and_returned_lanes(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='compute-flow-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            memory(initial)
            guard = 0xdeadbeef
            expected = struct.pack('<16I', 65547, guard, guard, 27, 196762, 196762, guard, 28,
                                   590096, 590096, 590096, 29, 1771035, 1771035, 590330, 30)
            description = dict(outputPhysical=0x2000, gather={})
            memory(returned, expected)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify_public_gles31(before, after, description, flow=True)
                with self.assertRaises(ValueError):
                    verify_public_gles31(before, after, description)
            for offset in (*range(0, 64, 4), 64, 4096):
                memory(returned, expected, [(0x2000 + offset, 1)])
                with self.subTest(offset=offset), SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify_public_gles31(before, after, description, flow=True)

    def test_workgroup_barriers_check_distinct_groups_and_guard(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='workgroup-barrier-oracle-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            memory(initial)
            for case, first, second in zip(WORKGROUP_BARRIER_CASES, (100, 103), (103, 106)):
                with self.subTest(case=case):
                    description = dict(schema=COMPUTE_LOOP_SCHEMAS[case], sourceCase=case,
                        groups=2, local=128, viewBytes=8192, guard=0xdeadbeef,
                        output=dict(globalBinding=0, allocationPhysical=0x2000,
                                    allocationBytes=8192, offset=0, bytes=8192))
                    expected = struct.pack('<256I', *range(first, first + 128), *range(second, second + 128))
                    memory(returned, expected)
                    with SparseMemory(initial) as before, SparseMemory(returned) as after:
                        verify(before, after, description)
                    for word in (0, 128, 256):
                        memory(returned, expected, [(0x2000 + 4 * word, 1)])
                        with SparseMemory(initial) as before, SparseMemory(returned) as after:
                            with self.assertRaises(ValueError):
                                verify(before, after, description)

    def test_shared_barrier_mask_checks_peer_warp_and_lane_masks(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='shared-mask-oracle-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            memory(initial)
            description = dict(schema=COMPUTE_LOOP_SCHEMAS[SHARED_BARRIER_MASK_CASE],
                sourceCase=SHARED_BARRIER_MASK_CASE, groups=1, local=128, viewBytes=8192,
                guard=0xdeadbeef, output=dict(globalBinding=0, allocationPhysical=0x2000,
                                             allocationBytes=8192, offset=0, bytes=8192))
            expected = [0xdeadbeef] * 2048
            peers = [0xa1000000 + warp * 16 + lane for warp in (1, 0, 3, 2, 5, 4, 7, 6)
                     for lane in range(16)]
            expected[512:640] = range(0xa1000003, 0xa1000003 + 128)
            expected[1:128:2] = [peer + 1 for peer in peers[1::2]]
            expected[128:256:2] = [peer ^ 7 for peer in peers[::2]]
            data = struct.pack('<2048I', *expected)
            memory(returned, data)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify(before, after, description)
            for offset, mask in ((0, 1), (4, 16), (512 * 4, 16), (8191, 1)):
                memory(returned, data, [(0x2000 + offset, mask)])
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify(before, after, description)

    def test_masked_loop_fence_preserves_skipped_words(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='loop-fence-oracle-', dir=parent) as directory:
            initial, returned = (Path(directory) / name for name in ('initial', 'returned'))
            memory(initial)
            description = dict(schema=COMPUTE_LOOP_SCHEMAS[LOOP_BARRIER_CASE],
                sourceCase=LOOP_BARRIER_CASE, groups=1, local=4, viewBytes=8192, guard=0xdeadbeef,
                output=dict(globalBinding=0, allocationPhysical=0x2000, allocationBytes=8192,
                            offset=0, bytes=8192))
            expected = bytearray(struct.pack('<I', 0xdeadbeef) * 2048)
            for word, value in ((1, 1), (3, 3), (5, 4), (7, 6), (16, 1), (18, 3),
                                (20, 4), (22, 6), (33, 3), (35, 1), (37, 6), (39, 4)):
                struct.pack_into('<I', expected, word * 4, value)
            memory(returned, expected)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify(before, after, description)
            for word in (0, 5):
                memory(returned, expected, [(0x2000 + 4 * word, 1)])
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify(before, after, description)

    def test_storage_loop_rejects_wrong_lane_and_guard_changes(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='storage-loop-oracle-', dir=parent) as temporary:
            initial_path, returned_path = (Path(temporary) / name for name in ('initial', 'returned'))
            original = Path(temporary) / 'original'
            memory(original)
            fixture = bytearray(original.read_bytes())
            # Extend the source allocation to two pages and initialize distinct input words.
            struct.pack_into('<II', fixture, 8, 2, 4)
            struct.pack_into('<QQ', fixture, 16, 0, 8192)
            guard = struct.pack('<I', 0xdeadbeef)
            values = tuple(range(0x1000, 0x1080))
            fixture[64:64 + 4104] = (struct.pack('<Q128I', 0, *values) + guard * 896 +
                                      struct.pack('<Q', 4096) + guard * 1024)
            initial_path.write_bytes(fixture)
            view = dict(allocationBytes=8192, offset=0, bytes=8192)
            description = dict(schema=STORAGE_LOOP_SCHEMA, sourceCase=STORAGE_LOOP_CASE,
                viewBytes=8192, groups=1, local=128, guard=0xdeadbeef,
                input=dict(view, globalBinding=1, allocationPhysical=0),
                output=dict(view, globalBinding=0, allocationPhysical=8192))
            start = 64 + 2 * 4104 + 8
            result = struct.pack('<384I', *values, *(value ^ 1 for value in values),
                                 *(value ^ 2 for value in values))
            fixture[start:start + len(result)] = result
            returned_path.write_bytes(fixture)
            with SparseMemory(initial_path) as initial:
                with SparseMemory(returned_path) as returned:
                    verify(initial, returned, description)
                for offset in (72, start + 4, start + len(result)):
                    corrupted = bytearray(fixture)
                    corrupted[offset] ^= 1
                    returned_path.write_bytes(corrupted)
                    with SparseMemory(returned_path) as returned, self.assertRaises(ValueError):
                        verify(initial, returned, description)

    def test_union_retains_old_bytes_and_new_original_uploads_without_aliases(self):
        parent=ROOT/'.artifacts';parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='retained-input-union-',dir=parent) as d:
            root=Path(d);old=root/'old';upload=root/'upload';merged=root/'merged'
            memory(old)
            data=bytearray(old.read_bytes())
            for index in range(2):
                a,b=struct.unpack_from('<QQ',data,16+24*index)
                struct.pack_into('<QQ',data,16+24*index,a+0x10000,b+0x10000)
            cursor=16+2*24
            for _ in range(3):
                a,=struct.unpack_from('<Q',data,cursor);struct.pack_into('<Q',data,cursor,a+0x10000)
                cursor+=4104
            upload.write_bytes(data)
            with SparseMemory(old) as previous,SparseMemory(upload) as new:
                merged.write_bytes(union_original_memory(previous,new))
                with SparseMemory(merged) as combined:
                    self.assertEqual(combined.ranges,sorted(previous.ranges+new.ranges))
                    for source in (previous,new):
                        for a,b,_ in source.ranges:self.assertEqual(source.read(a,b-a),combined.read(a,b-a))
                with self.assertRaises(ValueError):union_original_memory(previous,previous)

    def test_nonuniform_add_and_cas_match_miss_reject_lost_xor_and_permuted_addresses(self):
        parent = ROOT / '.artifacts'; parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='address-oracle-', dir=parent) as temporary:
            root = Path(temporary); initial = root / 'initial'; returned = root / 'returned'
            memory(initial)
            for kind in ('add', 'cas-match', 'cas-miss'):
                description = dict(schema='opengpu-compute-shared-address-oracle-v1',
                    sourceCase='shared-address-' + kind, outputPhysical=0x2000,
                    allocationBytes=8192, viewBytes=8192, groups=4, local=128,
                    seedBase=0xa1000000, groupShift=16, addend=257, replaceValue=0xfedcba98,
                    compareXor=int(kind == 'cas-miss'), guard=0xdeadbeef)
                def output(wrong=None, reverse=False):
                    words = [0] * 2048
                    for group in range(4):
                        # Derive the synthetic oracle-test bytes directly from
                        # the authored source, without decoding/evaluating its
                        # shader or importing the production expected values.
                        seeds = [0xa1000000 + group * 65536 + address for address in range(4096)]
                        final = list(seeds)
                        for lane in range(0, 128, 2):
                            target = lane ^ 16
                            if wrong == 'first-permutation': target ^= 2
                            words[group * 512 + lane] = seeds[target]
                            if kind == 'add': final[target] += 257
                            elif kind == 'cas-match': final[target] = 0xfedcba98
                        for lane in range(1, 128, 2): words[group * 512 + lane] = 0xfeedface
                        for bucket in range(16):
                            target = 4080 + (bucket ^ 8 if wrong == 'tail-permutation' else bucket)
                            lanes = [lane for lane in range(128) if
                                     (lane ^ (0 if wrong == 'lost-group-xor' else group)) & 15 == bucket]
                            value = seeds[target]
                            if kind == 'add':
                                old = [value + n * 257 for n in range(8)]; final[target] = value + 8 * 257
                            elif kind == 'cas-match':
                                final[target] = 0xfedcba98; old = [value] + [final[target]] * 7
                            else: old = [value] * 8
                            for lane, value in zip(lanes, reversed(old) if reverse else old):
                                words[group * 512 + 128 + lane] = value
                        for lane in range(128):
                            words[group * 512 + 256 + lane] = final[lane]
                            words[group * 512 + 384 + lane] = final[3968 + lane]
                    return struct.pack('<2048I', *words)
                for reverse in (False, True):
                    memory(returned, output(reverse=reverse))
                    with SparseMemory(initial) as before, SparseMemory(returned) as after:
                        verify(before, after, description)
                for wrong in ('lost-group-xor', 'tail-permutation', 'first-permutation'):
                    memory(returned, output(wrong))
                    with SparseMemory(initial) as before, SparseMemory(returned) as after:
                        with self.subTest(kind=kind, wrong=wrong), self.assertRaises(ValueError):
                            verify(before, after, description)
                for data, corruption in ((None, ()), (output(), ((0x1000, 1),)), (output(), ((0x3fff, 1),))):
                    memory(returned, data, corruption)
                    with SparseMemory(initial) as before, SparseMemory(returned) as after:
                        with self.assertRaises(ValueError): verify(before, after, description)

    def test_all_dynamic_shared_overloads_old_values_final_planes_and_guards(self):
        parent = ROOT / '.artifacts'; parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='atomic-oracle-', dir=parent) as temporary:
            root = Path(temporary); initial = root / 'initial'; returned = root / 'returned'
            memory(initial)
            for operation, signed in [(i, i in (5, 6)) for i in range(10)] + [(i, True) for i in (0, 1, 2, 3, 4, 9)]:
                seed, mask = 0x80000000, 0xffffffff
                if operation == 1: history = [seed - i for i in range(8)]; final = seed - 8
                elif operation == 2: history = [seed, seed ^ mask] * 4; final = seed
                elif operation in (4, 5, 7): history = [seed] * 8; final = seed
                else: history = [seed] + [mask] * 7; final = mask
                words = [0] * 2048
                for group in range(4):
                    for lane in range(128):
                        words[group * 512 + lane] = seed if lane % 2 == 0 else 0xfeedface
                        words[group * 512 + 256 + lane] = history[1] if lane % 2 == 0 else seed
                        words[group * 512 + 384 + lane] = final if lane >= 112 else seed
                    for bucket in range(16):
                        lanes = [lane for lane in range(128) if (lane ^ group) % 16 == bucket]
                        # Either legal per-address order must pass, not a CPU
                        # reconstruction of the CU's chosen arbitration.
                        for lane, value in zip(lanes, reversed(history)):
                            words[group * 512 + 128 + lane] = value
                output = struct.pack('<2048I', *words)
                description = dict(schema='opengpu-compute-shared-dynamic-oracle-v1',
                    outputPhysical=0x2000, allocationBytes=8192, viewBytes=8192,
                    groups=4, local=128, seed=seed, operand=mask, compare=seed,
                    operation=operation, signed=signed, guard=0xdeadbeef)
                memory(returned, output)
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    verify(before, after, description)
                for address in (0x2000, 0x2004, 0x2200, 0x2400, 0x2404, 0x27fc, 0x1004):
                    memory(returned, output, corrupt=((address, 1),))
                    with SparseMemory(initial) as before, SparseMemory(returned) as after:
                        with self.assertRaises(ValueError): verify(before, after, description)

    def test_all_original_uniform_sources_and_four_outputs(self):
        parent = ROOT / '.artifacts'; parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='compute-uniform-oracle-', dir=parent) as temporary:
            root = Path(temporary)
            initial, returned = root / 'initial', root / 'returned'
            allocations, cursor = [], 0x1000
            for binding, size in [(0, 4096)] + [(i + 24, 16384) for i in range(12)] + [(i, 8192) for i in range(4)]:
                data = bytearray(struct.pack('<I', 0xdeadbeef) * (size // 4))
                if len(allocations) < 13:
                    data[:] = b''.join(struct.pack('<I', (cursor * 17 + i * 0x1234567) & 0xffffffff)
                                     for i in range(size // 4))
                allocations.append((cursor, data, dict(globalBinding=binding, allocationPhysical=cursor,
                    allocationBytes=size, offset=0, bytes=size)))
                cursor += size
            description = dict(schema='opengpu-compute-uniform-oracle-v1', viewBytes=8192, groups=4,
                local=128, guard=0xdeadbeef, defaults=allocations[0][2],
                blocks=[a[2] for a in allocations[1:13]], outputs=[a[2] for a in allocations[13:]])
            def emit(path, compute=False, corrupt=None):
                accumulator = struct.unpack_from('<I', allocations[0][1], 8)[0] ^ struct.unpack_from('<I', allocations[0][1], 4092)[0]
                for _, data, _ in allocations[1:13]:
                    accumulator = ((accumulator * 33) ^ struct.unpack_from('<I', data)[0] ^ struct.unpack_from('<I', data, 16380)[0]) & 0xffffffff
                pages = []
                for index, (address, original, _) in enumerate(allocations):
                    data = bytearray(original)
                    if compute and index >= 13:
                        data[:2048] = b''.join(struct.pack('<I', accumulator ^ lane ^ ((index - 13) * 0x10203)) for lane in range(512))
                    if corrupt and index == corrupt[0]:
                        data[corrupt[1]] ^= 1
                    pages.extend((address + offset, data[offset:offset + 4096]) for offset in range(0, len(data), 4096))
                with path.open('wb') as stream:
                    stream.write(b'OGMEM001' + struct.pack('<II', len(allocations), len(pages)))
                    for address, data, _ in allocations:
                        stream.write(struct.pack('<QQII', address, address + len(data), 0, 0))
                    for address, page in pages:
                        stream.write(struct.pack('<Q', address) + page)
            emit(initial); emit(returned, True)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify(before, after, description)
            for computed, corruption in ((False, None), (True, (0, 0)), (True, (12, 16380)),
                                        (True, (13, 0)), (True, (16, 8191))):
                emit(returned, computed, corruption)
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify(before, after, description)
            emit(returned, True)
            for key, replacement in (('blocks', description['blocks'][:-1]), ('outputs', description['outputs'][:-1]),
                                     ('blocks', list(reversed(description['blocks'])))):
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify(before, after, dict(description, **{key: replacement}))

    def test_full_shared_and_every_other_byte_guard(self):
        parent = ROOT / '.artifacts'; parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='compute-oracle-', dir=parent) as temporary:
            root = Path(temporary)
            initial, returned = root / 'initial', root / 'returned'
            description = dict(schema='opengpu-compute-shared-oracle-v1', outputPhysical=0x2000,
                allocationBytes=8192, viewBytes=8192, groups=4, local=128, seed=0xa1000000, guard=0xdeadbeef)
            output = b''.join(struct.pack('<I', expected_shared(g, lane)) for g in range(4) for lane in range(128))
            memory(initial); memory(returned, output)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                verify(before, after, description)
            # Bad returned arithmetic, skipped peer exchange, untouched output,
            # argument/PT/source mutation and writes past the actual results.
            wrong_peer = b''.join(struct.pack('<I', expected_shared(g, lane ^ 16))
                                  for g in range(4) for lane in range(128))
            for result, corruption in ((None, ()), (wrong_peer, ()), (output, ((0x2000, 1),)),
                                       (output, ((0x1000, 1),)), (output, ((0x2800, 1),)),
                                       (output, ((0x3fff, 1),))):
                memory(returned, result, corruption)
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify(before, after, description)
            memory(returned, output)
            for key, value in (('outputPhysical', 0x2004), ('allocationBytes', 4096), ('groups', 2), ('local', 16)):
                wrong = dict(description, **{key: value})
                with SparseMemory(initial) as before, SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        verify(before, after, wrong)
            # Pre-computing the right output on the producer side is forbidden.
            memory(initial, output)
            with SparseMemory(initial) as before, SparseMemory(returned) as after:
                with self.assertRaises(ValueError):
                    verify(before, after, description)


if __name__ == '__main__':
    unittest.main()
