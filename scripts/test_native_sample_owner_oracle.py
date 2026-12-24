#!/usr/bin/env python3
"""Actual Linux live capture plus synthetic returned-byte rejection tests.

The CEASE packets and hand-filled memory below are CPU unit inputs. No ESSL
compiler, shader DUT, genuine completion or successful owner cleanup executes.
"""
import copy
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import Mock, call, patch

import native_sample_owner_controller as controller
from native_public_geometry_oracle import (capacity_uniforms, shader_fetch_line, fragment_uniform_line, joint_uniform_line,
                                           joint_uniform_source,
                                           joint_uniforms, selector_line,
                                           vertex_line, verify_public_patch_images)
from native_joint_geometry_mesa_oracle import expected_image, mesa_records, verify_mesa_images
import native_sample_owner_oracle as oracle
from native_sample_owner_protocol import profile_bytes
from test_native_sample_owner import profile
from test_native_sample_submit_bridge import build_bridge
from test_native_sample_gny2_oracle import fixture as completion_fixture

ROOT = Path(__file__).resolve().parents[1]


class PublicPatchTests(unittest.TestCase):
    def test_joint_uniform_selection_and_stage_sharing(self):
        records = {}
        identity = (1, 2, 3)
        roots = (64, 128, 192)
        for i, stage in enumerate((4, 5, 3)):
            version, table, mask = (3, 4096, 48) if stage != 3 else (2, 8192, 8)
            default = 256 + i * 64
            records[roots[i]] = [0x47555280 + version, 64, 128 + version, *identity, stage, 1,
                                 0, 0, table, table + 1536, 0, default, 1, 0]
            for address, slot, bits, values in (
                    (table, 0, mask, struct.unpack('<8I', struct.pack('<8f', 16, 32, -47, 99, 4, 8, -12, 77))),
                    (default, 31, 1 << stage, (1,))):
                base = address * 256
                records[address] = [0x47554200 + version, 64, version, *identity, slot, bits, base,
                                    base + len(values) * 4, 0, base, base + 64, 0, 1, 0]
                records[base] = list(values)

        def check(selector=1, range_bytes=None):
            blocks, selectors = joint_uniforms(lambda a, n: tuple(records[a][:n]), roots, identity, selector,
                                   range_bytes=range_bytes)
            self.assertEqual(blocks, [4096 * 256, 4096 * 256, 8192 * 256])
            self.assertEqual(selectors, {4: 256 * 256, 5: 320 * 256, 3: 384 * 256})

        check()
        with self.assertRaises(ValueError):
            check(0)
        for address, index in ((64, 2), (128, 7), (192, 5), (4096, 7), (8192, 9),
                               (4096 * 256, 4), (8192 * 256, 2), (320 * 256, 0)):
            records[address][index] ^= 1
            with self.subTest(address=address, index=index), self.assertRaises(ValueError):
                check()
            records[address][index] ^= 1

        for table in (4096, 8192):
            records[table * 256] = list(struct.unpack('<8I', struct.pack('<8f', 16, 32, -44, 99, 4, 8, -11, 77)))
        for size, other in ((16, 32), (32, 16)):
            for table in (4096, 8192):
                records[table][9] = table * 256 + size
            check(range_bytes=size)
            with self.assertRaises(ValueError):
                check(0, size)
            for table in (4096, 8192):
                records[table][9] = table * 256 + other
                with self.subTest(size=size, table=table), self.assertRaises(ValueError):
                    check(range_bytes=size)
                records[table][9] = table * 256 + size

    def test_original_uniform_buffer_includes_the_excluded_vector(self):
        ram = bytearray(4096)
        struct.pack_into('<8f', ram, 256, 16, 32, -44, 99, 4, 8, -11, 77)
        memory = Mock(ranges=[(8192, 12288, 0)])
        memory.read.side_effect = lambda start, size: ram[start-8192:start-8192+size]
        joint_uniform_source(memory, 8192, [(4096, 8192), (12288, 16384)])
        for address, writable in ((8196, []), (4096, []), (8192, [(12287, 12288)])):
            with self.assertRaises(ValueError):
                joint_uniform_source(memory, address, writable)
        for index in (255, 256, 272, 276, 280):
            ram[index] ^= 1
            with self.subTest(index=index), self.assertRaises(ValueError):
                joint_uniform_source(memory, 8192, [])
            ram[index] ^= 1

    def test_fragment_uniform_fault_requires_short_private_read_only_snapshot(self):
        memory = Mock(ranges=[(8192, 12288, 0)])
        memory.read.return_value = bytes(256) + struct.pack('<4I', 19, 61, 127, 233)
        identity = (7, 2, 3)
        records = {
            64: (0x47555281, 64, 0x81, *identity, 1, 1, 0, 0, 128, 1664, 0, 0, 0, 0),
            128: (0x47554201, 64, 1, *identity, 0, 2, 2048, 2060, 0, 2048, 2112, 0, 1, 0),
            2048: (19, 61, 127),
        }

        def check(line=4096):
            with patch('native_public_geometry_oracle.physical', return_value=line) as translate:
                result = fragment_uniform_line(memory, 11, lambda va, n: records[va][:n], 64, identity,
                                               8192, [(4160, 4224)], [(4032, 4096)])
                translate.assert_called_once_with(memory, 11, 2048, 64, 3)
                return result

        self.assertEqual(check(), 4096)
        for line in (0, 4032, 4100, 4160, 8448):
            with self.subTest(line=line), self.assertRaises(ValueError):
                check(line)
        for address, index, value in ((64, 2, 1), (64, 4, 1), (128, 7, 1), (128, 9, 2064),
                                      (128, 9, 2056), (2048, 2, 0)):
            original = records[address]
            records[address] = (*original[:index], value, *original[index + 1:])
            with self.subTest(address=address, index=index, value=value), self.assertRaises(ValueError):
                check()
            records[address] = original
        memory.read.return_value = memory.read.return_value[:-4] + bytes(4)
        with self.assertRaises(ValueError):
            check()

    def test_shader_fetch_requires_a_private_executable_line(self):
        programs = [(64, 128), (128, 192), (192, 256), (256, 320), (320, 336)]
        for stage, (line, _) in enumerate(programs):
            self.assertEqual(shader_fetch_line(programs, [(384, 4096)], stage), line)
            for interval in ((line - 4, line + 1), (line + 63, line + 64), (line - 4, line + 80)):
                with self.subTest(stage=stage, interval=interval), self.assertRaises(ValueError):
                    shader_fetch_line(programs, [interval], stage)
                for other in range(5):
                    if other != stage:
                        aliased = programs.copy()
                        aliased[other] = interval
                        with self.assertRaises(ValueError):
                            shader_fetch_line(aliased, [], stage)
        for start in (0, 324):
            with self.assertRaises(ValueError):
                shader_fetch_line([*programs[:-1], (start, start + 16)], [], 4)
        for stage in (-1, 5, None, True):
            with self.assertRaises(ValueError):
                shader_fetch_line(programs, [], stage)
        with self.assertRaises(ValueError):
            shader_fetch_line(programs[:-1], [], 0)

    def test_selector_fault_rejects_physical_aliases_across_distinct_virtual_pages(self):
        ram = bytearray(8 * 4096)
        struct.pack_into('<I', ram, 4096, 2 << 10 | 1)
        memory = Mock()
        memory.read.side_effect = lambda start, size: ram[start:start + size]
        selectors = {4: 16 << 12, 5: 17 << 12, 3: 18 << 12}
        blocks = [19 << 12, 19 << 12, 20 << 12]

        def resolve(stage, pages):
            for vpn, ppn in enumerate(pages, 16):
                struct.pack_into('<I', ram, 8192 + 4 * vpn, ppn << 10 | 3)
            return selector_line(memory, 0x80400001, blocks, selectors, stage, ())

        for stage, page in ((4, 3), (5, 4), (3, 5)):
            self.assertEqual(resolve(stage, (3, 4, 5, 6, 6)), page << 12)
        for pages in ((3, 3, 5, 6, 7), (3, 4, 5, 4, 7), (3, 4, 5, 6, 5)):
            with self.subTest(pages=pages), self.assertRaises(ValueError):
                resolve(5, pages)
        with self.assertRaises(ValueError):
            resolve(2, (3, 4, 5, 6, 7))

    def test_joint_uniform_fault_uses_exact_read_only_line(self):
        ram = bytearray(16384)
        struct.pack_into('<I', ram, 4096, 2 << 10 | 1)
        memory = Mock()
        memory.read.side_effect = lambda start, size: ram[start:start + size]

        def check(access=3, offset=256, writable=()):
            struct.pack_into('<I', ram, 8192 + 16, 3 << 10 | access)
            return joint_uniform_line(memory, 0x80400001, 16384 + offset, writable)

        line = 12288 + 256
        self.assertEqual(check(writable=((line - 64, line), (line + 64, line + 128))), line)
        for access in (0, 7, 11):
            with self.subTest(access=access), self.assertRaises(ValueError):
                check(access=access)
        with self.assertRaises(ValueError):
            check(offset=260)
        for byte in (line, line + 63):
            with self.subTest(byte=byte), self.assertRaises(ValueError):
                check(writable=((byte, byte + 1),))

    def test_vertex_fault_requires_an_in_range_original_position(self):
        ram = bytearray(16384)
        struct.pack_into('<I', ram, 4096, 2 << 10 | 1)
        struct.pack_into('<I', ram, 8192 + 16, 3 << 10 | 3)
        struct.pack_into('<12f', ram, 12288, -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)
        memory = Mock(ranges=[(12288, 16384, 0)])
        memory.read.side_effect = lambda start, size: ram[start:start + size]
        draw = [0] * 512
        draw[0] = 0x474e4401
        draw[35:38] = 1, 0, 4
        draw[42] = 1
        draw[185:190] = 16384, 0, 16384 + 48, 0, 16
        draw[311] = 3
        draw[325:328] = 1, 0, 0x82

        def check(allocation=12288, writable=()):
            return vertex_line(memory, 0x80400001, tuple(draw), allocation, writable)

        self.assertEqual(check(), 12288)
        with self.assertRaises(ValueError):
            vertex_line(memory, 0x80400001, tuple(draw), 12288, (), bounded=False)
        draw[327] = 2
        self.assertEqual(vertex_line(memory, 0x80400001, tuple(draw), 12288, (), bounded=False), 12288)
        draw[327] = 0x82
        for index, value in ((187, 16384 + 47), (189, 12), (311, 2), (317, 2), (322, 20480), (327, 2)):
            original, draw[index] = draw[index], value
            with self.subTest(word=index), self.assertRaises(ValueError):
                check()
            draw[index] = original
        with self.assertRaises(ValueError):
            check(allocation=4096)
        with self.assertRaises(ValueError):
            check(writable=((16383, 16384),))
        ram[12288 + 47] ^= 1
        with self.assertRaises(ValueError):
            check()
        ram[12288 + 47] ^= 1
        ram[8192 + 16] |= 4
        with self.assertRaisesRegex(ValueError, 'permissions'):
            check()

    def test_capacity_uniform_order_sharing_and_last_words(self):
        identity = (1, 2, 3)
        roots = [64 * (i + 1) for i in range(5)]
        records, blocks = {}, []
        for index, (stage, version) in enumerate(((0, 1), (4, 3), (5, 3), (3, 2), (1, 1))):
            # Both tessellation stages share slot 0 of a single 24-entry table.
            table = (2 if stage == 5 else index + 1) * 4096
            default = roots[index] + 512
            offset = 11 if stage == 5 else 0
            slots = [0] + list(range(offset + 1, offset + 12))
            mapping = [sum(slot << (5 * j) for j, slot in enumerate(group))
                       for group in (slots[:6], slots[6:])]
            records[roots[index]] = [0x47555200 + version, 64, version, *identity, stage, 4095, *mapping,
                                     table, table + 1536, 0, default, 1, 0]
            # Deliberately differ from source order, including the last binding.
            assigned = [0] + list(range(index * 12 + 11, index * 12, -1))
            blocks.extend(assigned)
            for slot, block in zip([*slots, 31], [*assigned, None], strict=True):
                address = default if block is None else table + 64 * slot
                mask = 48 if version == 3 and slot == 0 else 1 << stage
                base = address * 256
                end = base + (4096 if block is None else 16384)
                records[address] = [0x47554200 + version, 64, version, *identity, slot, mask, base, end, 0,
                                    base, end, 0, 1, 0]
                tail = [1, 2, 3, index + 4] if block is None else [block + 1]
                count = len(tail)
                records[base] = [0] * ((end - base) // 4 - count) + list(
                    struct.unpack(f'<{count}I', struct.pack(f'<{count}f', *tail)))

        def verify():
            capacity_uniforms(lambda address, count: tuple(records[address][:count]), roots, identity, 'shared', blocks)

        verify()
        blocks[1], blocks[2] = blocks[2], blocks[1]
        with self.assertRaisesRegex(ValueError, 'contents'):
            verify()
        blocks[1], blocks[2] = blocks[2], blocks[1]
        for address, word in ((8192, 7), (roots[2], 8), (8192 * 256, -1), ((roots[-1] + 512) * 256, -1)):
            records[address][word] ^= 1
            with self.subTest(address=address, word=word), self.assertRaises(ValueError):
                verify()
            records[address][word] ^= 1

    def test_capacity_matches_each_stage_and_rejects_a_wrong_shared_block_or_sample(self):
        bases = [4096 * i for i in range(1, 5)]
        cleared = b''.join(expected_image(i, pixel_mask=True, ordinary=True, rendered=False) for i in range(4))
        output = bytearray(cleared)
        ranges = [(base, base + 4096, 0) for base in bases]
        writable = [(base, base + 1024) for base in bases]
        before, after = Mock(ranges=ranges), Mock(ranges=ranges)
        before.read.side_effect = lambda start, size: cleared[start-4096:start-4096+size]
        after.read.side_effect = lambda start, size: output[start-4096:start-4096+size]
        row = dict(images=[dict(allocation=base, allocationBytes=4096, imageOffset=0, imageBytes=1024)
                           for base in bases])

        row.update(row['images'][0])

        def verify(layout):
            verify_public_patch_images(before, after, row, writable, rendered=True, capacity=layout)

        for layout, stages in (('distinct', (714, 1115, 1516, 1917, 2318)), ('shared', (714, 1103, 1492, 1881, 2270))):
            for index, color in enumerate((stages[:4], (stages[4], *stages[:3]), stages[1:], (stages[4],) * 4)):
                for pixel in (5, 6, 9, 10):
                    start = index * 4096 + 64 * pixel
                    output[start:start + 64] = struct.pack('<4I', *color) * 4
            verify(layout)
            with self.assertRaisesRegex(ValueError, 'wrong public patch'):
                verify('shared' if layout == 'distinct' else 'distinct')
            for offset in (0, 5 * 64, 4096 + 6 * 64, 8192 + 9 * 64 + 11, 12288 + 10 * 64 + 63, 16383):
                output[offset] ^= 1
                with self.subTest(offset=offset, layout=layout), self.assertRaises(ValueError):
                    verify(layout)
                output[offset] ^= 1

    def test_retry_requires_new_pass_and_all_four_multisample_targets(self):
        bases = [4096 * i for i in range(1, 5)]
        cleared = b''.join(expected_image(i, pixel_mask=True, ordinary=True, rendered=False) for i in range(4))
        output = bytearray(cleared)
        ranges = [(base, base + 4096, 0) for base in bases]
        writable = [(base, base + 1024) for base in bases]
        before, after = Mock(ranges=ranges), Mock(ranges=ranges)
        before.read.side_effect = lambda start, size: cleared[start-4096:start-4096+size]
        after.read.side_effect = lambda start, size: output[start-4096:start-4096+size]
        images = [dict(allocation=base, allocationBytes=4096, imageOffset=0, imageBytes=1024) for base in bases]
        raw = {'record': 1, 'domain': 1, 'pass': 2, 'generation': 2, 'images': images}
        layout = dict(context=5, ordinaryDraw=True, galliumInputs=True, cpuPreflight=False, records=[raw])

        def parse():
            return mesa_records(layout, before, ordinary_domain=1, pixel_mask=True, ordinary_retry=True)

        for key in ('record', 'pass', 'generation'):
            raw[key] -= 1
            with self.subTest(key=key), self.assertRaises(ValueError):
                parse()
            raw[key] += 1
        _, (row,) = parse()
        verify_public_patch_images(before, after, row, writable)
        for base in bases:
            for pixel in (5, 6, 9, 10):
                start = base - 4096 + 64 * pixel
                output[start:start + 64] = struct.pack('<4I', 255, 0, 0, 255) * 4
        verify_public_patch_images(before, after, row, writable, rendered=True)
        with self.assertRaisesRegex(ValueError, 'failed attachment'):
            verify_public_patch_images(before, after, row, writable, rendered=True, previous=row)
        with self.assertRaises(ValueError):
            verify_public_patch_images(before, after, row, writable)
        for offset in (0, 5 * 64, 10 * 64 + 63, 1024, 4095):
            for base in bases:
                byte = base - 4096 + offset
                output[byte] ^= 1
                with self.subTest(base=base, offset=offset), self.assertRaises(ValueError):
                    verify_public_patch_images(before, after, row, writable, rendered=True)
                output[byte] ^= 1

        with self.assertRaises(ValueError):
            verify_public_patch_images(before, after, row, writable, rendered=True, shifted=True)
        for base in bases:
            for pixel in (5, 9):
                start = base - 4096 + 64 * pixel
                output[start:start + 64] = cleared[start:start + 64]
        verify_public_patch_images(before, after, row, writable, rendered=True, shifted=True)
        with self.assertRaises(ValueError):
            verify_public_patch_images(before, after, row, writable, rendered=True)

        for base in bases:
            for pixel in (5, 6, 9, 10):
                start = base - 4096 + 64 * pixel
                output[start:start + 64] = struct.pack('<4I', 19, 61, 127, 0) * 4
        verify_public_patch_images(before, after, row, writable, rendered=True, fragment_ubo=True)
        for base in bases:
            for sample in range(4):
                alpha = base - 4096 + 64 * 10 + 16 * sample + 12
                output[alpha] = 233
                with self.subTest(base=base, sample=sample), self.assertRaises(ValueError):
                    verify_public_patch_images(before, after, row, writable, rendered=True, fragment_ubo=True)
                output[alpha] = 0


class ReplayCleanupTests(unittest.TestCase):
    def test_idle_timeout_peer_requires_original_empty_vm(self):
        active, idle = 0x80400001, 0x80800002
        memory = Mock(ranges=[(8192, 12288, 0)])
        memory.read.return_value = bytes(4096)

        def check(owner=7, peer=8, satp=active, other=idle, writable=(), extra=b''):
            packet = b'OGJVM001' + struct.pack('<4I', owner, peer, satp, other) + extra
            controller.check_timeout_peer(packet, memory, 7, active, writable)

        check(writable=[(4096, 8192), (12288, 16384)])
        for case in (dict(owner=6), dict(peer=0), dict(peer=7), dict(satp=idle),
                     dict(other=0x00800002), dict(other=0x80000002), dict(other=0x80400002),
                     dict(other=0x80800001), dict(other=0x80800003), dict(extra=b'x'),
                     dict(writable=[(12287, 12289)])):
            with self.subTest(case=case), self.assertRaises(ValueError):
                check(**case)
        memory.read.return_value = bytes(4095) + b'\x01'
        with self.assertRaises(ValueError):
            check()

        def page(entry):
            return bytes(4092) + struct.pack('<I', entry)

        pages = {4096: page(3 << 10 | 1), 8192: bytes(4096), 12288: page(4 << 10 | 3)}
        memory.read.side_effect = lambda address, size: pages[address][:size]
        check()
        for flags in (3, 7):
            pages[12288] = page(2 << 10 | flags)
            with self.assertRaisesRegex(ValueError, 'active mapping aliases'):
                check()
        pages[4096] = page(2 << 10 | 1)
        with self.assertRaisesRegex(ValueError, 'active page table'):
            check()

    def test_cancelled_geometry_preserves_every_original_byte(self):
        before, after = Mock(), Mock()
        before.ranges = after.ranges = [(4096, 4160, 0), (8192, 8256, 0xa5)]
        before.read.side_effect = after.read.side_effect = lambda address, size: bytes(size)
        controller.verify_cancelled_geometry(before, after)
        after.read.side_effect = [bytes(64), bytes(63) + b'\x01']
        with self.assertRaisesRegex(ValueError, 'protected memory'):
            controller.verify_cancelled_geometry(before, after)
        after.ranges = before.ranges[:-1]
        with self.assertRaisesRegex(ValueError, 'allocation map'):
            controller.verify_cancelled_geometry(before, after)

    def test_shader_hold_permits_workspace_but_preserves_each_image_and_guard(self):
        images = [dict(allocation=i * 4096, allocationBytes=4096, imageOffset=0, imageBytes=1024)
                  for i in range(1, 5)]
        row = dict(record=0, images=images, **images[0])
        ranges = [(i * 4096, (i + 1) * 4096, 0) for i in range(1, 6)]
        writable = [(base, base + 1024) for base, _, _ in ranges]
        before, after = Mock(ranges=ranges), Mock(ranges=ranges)
        memory = bytearray(6 * 4096)
        before.read.side_effect = lambda start, size: bytes(size)
        after.read.side_effect = lambda start, size: memory[start:start + size]
        memory[5 * 4096] = 1
        verify_mesa_images(before, after, (row,), row, writable, mode='cancel')
        with self.assertRaisesRegex(ValueError, 'protected memory'):
            controller.verify_cancelled_geometry(before, after)
        guards = [end for _, end in writable]
        last_image_bytes = [end - 1 for _, end in writable[:-1]]
        for address in guards + last_image_bytes:
            memory[address] ^= 1
            with self.subTest(address=address), self.assertRaises(ValueError):
                verify_mesa_images(before, after, (row,), row, writable, mode='cancel')
            memory[address] ^= 1

    def test_only_proven_exit_releases_ipc(self):
        for failure in (None, 'executor', 'bridge', 'container'):
            with self.subTest(failure=failure), tempfile.TemporaryDirectory() as root:
                directory = Path(root) / 'ipc'
                directory.mkdir()
                packet = directory / 'profile.bin'
                packet.write_bytes(b'owned')
                lock = Mock()
                previous = object()

                def stop(consumer):
                    self.assertTrue(packet.exists())
                    if failure == consumer:
                        raise controller.CleanupIncomplete(consumer)

                with patch.object(controller, 'stop_group', side_effect=stop) as groups, \
                        patch.object(controller, 'remove_container', side_effect=stop) as docker, \
                        patch.object(controller.signal, 'signal') as restore, redirect_stdout(StringIO()):
                    args = directory, 'executor', 'bridge', 'container', [lock], previous
                    if failure is None:
                        controller.finish_replay(*args)
                        self.assertFalse(directory.exists())
                    else:
                        with self.assertRaisesRegex(controller.CleanupIncomplete, failure):
                            controller.finish_replay(*args)
                        self.assertEqual(packet.read_bytes(), b'owned')
                self.assertEqual(groups.call_args_list, [call('executor'), call('bridge')])
                docker.assert_called_once_with('container')
                lock.close.assert_called_once_with()
                restore.assert_called_once_with(controller.signal.SIGTERM, previous)


class VertexFetchOracleTests(unittest.TestCase):
    def test_short_vertex_requires_exact_view_and_original_bytes(self):
        positions = struct.pack('<12i', -1, -1, 0, 0, 3, -1, 0, 0, -1, 3, 0x010101, 0)[:43]
        contents = {4096: positions, 8192: b'vert', 12288: b'frag'}
        memory = Mock(ranges=[(p, p + 4096, 0) for p in contents])
        memory.read.side_effect = lambda p, n: contents[p][:n]
        space = Mock()
        space.physical.side_effect = lambda p, n, **kwargs: p
        description = dict(bindings=[dict(physical=4096, bytes=4096)], programs=[
            dict(allocation=dict(physical=p, bytes=4096), offset=0, entry=0, codeBytes=4)
            for p in (8192, 12288)])
        fields = dict(ATTRIBUTESLOTS=1, INPUT_COUNT=3, INPUT_INSTANCES=1, INPUT_ATTRIBUTES0_ENABLED=1,
                      INPUT_ATTRIBUTES0_COMPONENTS=4, INPUT_ATTRIBUTES0_FORMAT=13, INPUT_BINDINGS0_STRIDE=16,
                      INPUT_BINDINGS0_BASE=4096, INPUT_BINDINGS0_LIMIT=4096 + 43, SHADERPC=8192, INPUT_VERSION=0x82)

        def check(missing):
            oracle.public_gl_draw_inputs(memory, space, [], description, [b'vert', b'frag'],
                lambda key: fields.get(key, 0), 12288, positions, vertex_offset=0,
                attr_format=13, short_vertex_bytes=missing)

        check(5)
        with self.assertRaises(ValueError):
            check(0)
        for length in (40, 44, 48):
            fields['INPUT_BINDINGS0_LIMIT'] = 4096 + length
            with self.assertRaises(ValueError):
                check(5)
        fields['INPUT_BINDINGS0_LIMIT'] = 4096 + 43
        contents[4096] = positions[:-3] + bytes(3)
        with self.assertRaises(ValueError):
            check(5)

    def test_restart_precedes_signed_bias_and_resets_topology(self):
        from native_vertex_fetch_oracle import FORMATS, index_stream, triangles

        self.assertEqual(set().union(*FORMATS.values()), set(range(25)))
        for width, expected in (
            (1, [(2, 0, 3), (5, 7, 4)]),
            (2, [(2, 0, 3), (3, 0, 1), (5, 7, 4), (4, 7, 6)]),
            (4, [(2, 0, 3), (2, 3, 1), (5, 7, 4), (5, 4, 6)]),
        ):
            with self.subTest(width=width):
                self.assertEqual(list(triangles(width, index_stream(width))), expected)

    def test_signed_fixed_point_packed_alpha_defaults_and_last_byte(self):
        from native_vertex_fetch_oracle import attribute, binding_bytes, images, index_stream

        buffers = [binding_bytes(2, slot) for slot in range(16)]
        self.assertEqual(attribute(2, buffers, 14, 3, 1), (10/16, -13/16, 1, -19/16))
        self.assertEqual(attribute(2, buffers, 14, 3, 2), (-15/16, 18/16, -2/16, 5/16))
        self.assertEqual(attribute(2, buffers, 11, 3, 0)[3], -1)
        self.assertEqual(attribute(2, buffers, 3, 3, 0)[2:], (0, 1))
        self.assertEqual(len(buffers[15]), 16 + 8 * 2048)
        self.assertEqual(attribute(2, buffers, 15, 7, 0), (buffers[15][-1], 0, 0, 1))
        # The right strip uses vertex 4 as provoking vertex. A one-byte
        # change there must affect only the red channel of the last attachment.
        before = images(2, index_stream(2), buffers)
        buffers[15] = bytearray(buffers[15])
        buffers[15][16 + 5 * 2048 - 1] += 1
        after = images(2, index_stream(2), buffers)
        self.assertEqual(before[:3], after[:3])
        self.assertEqual([b-a for a, b in zip(before[3], after[3])], ([0]*12 + [1, 0, 0, 0])*4)

    def test_center_coverage_gap_and_provoking_vertex(self):
        from native_vertex_fetch_oracle import binding_bytes, images, index_stream

        for width, red in ((1, [81, 0, 0, 111]), (2, [81, 96, 0, 111]), (4, [88, 89, 0, 123])):
            with self.subTest(width=width):
                outputs = images(width, index_stream(width), [binding_bytes(width, i) for i in range(16)])
                self.assertEqual(list(outputs[0][:16:4]), red)
                for rgba in outputs:
                    for row in range(4):
                        self.assertEqual(rgba[row*16+8:row*16+12], bytes(4))


class ScreenLinearOracleTests(unittest.TestCase):
    def test_notequal_compares_stored_codes_on_both_sides_of_clear(self):
        positions, colors, codes = oracle.d24_notequal_columns()
        self.assertEqual(len(positions), 24)
        self.assertEqual([z for _, _, z, _ in positions[::6]], [2**-22, 2**-23, 0, -2**-24])
        self.assertEqual(colors, bytes.fromhex('ff0000ff 00000000 00000000 ff0000ff'))
        self.assertEqual(codes, bytes.fromhex('01008000 00008000 00008000 ffff7f00'))

    def test_d24_plane_translation_straddles_the_half_depth_tie(self):
        positions = oracle.d24_plane_positions()
        self.assertEqual(oracle.d24_plane_codes(positions), (0x7fffff, 0x800000))
        with self.assertRaisesRegex(ValueError, 'common resolution step'):
            oracle.d24_plane_codes(positions[:3] * 2)

    def test_six_plane_clip_preserves_shared_edge_owner_at_both_scales(self):
        for clockwise, alpha in ((False, 64), (True, 32)):
            rows = oracle.shared_edge_clip_rows(clockwise)
            for y, row in enumerate(rows):
                for x, rgba in enumerate(struct.iter_unpack('<4B', row)):
                    if abs(x - y) == 3:
                        self.assertEqual(rgba, (0, 0, 0, 0))
                    else:
                        self.assertEqual(rgba, ((44, 49, 56, 65)[x], 20 if x + y <= 3 else 60,
                                                50 + (x - y) * 20, alpha))

    def test_clipped_triangle_mixes_window_and_perspective_weights(self):
        clear = bytes(16)
        self.assertEqual(oracle.qualifier_draw_sample(1, 0, 0, 0, 4, clear, screen_linear=True),
                         struct.pack('<4f', -21 / 16, -543 / 176, -29 / 32, -35 / 32))
        self.assertEqual(oracle.qualifier_draw_sample(1, 3, 0, 3, 4, clear, screen_linear=True), clear)


class IntegerArithmeticTests(unittest.TestCase):
    def test_wrap_borrow_and_sign_boundaries(self):
        expected = {
            'carry-borrow': [(0xfffffffe, 0, 0xfffffffc, 1), (0xfffffffb, 0, 1, 0),
                             (0, 1, 0xfffffffe, 1), (0xfffffffd, 0, 3, 0)],
            'minmax': [(0x7ffffffd, 0x80000001, 0x80000001, 0x7ffffffd),
                       (0x7ffffffd, 0x7ffffffe, 0x7ffffffd, 0x7ffffffe),
                       (0x7fffffff, 0x80000001, 0x80000001, 0x7fffffff),
                       (0x7ffffffd, 0x80000000, 0x80000000, 0x7ffffffd)],
            'abs-sign': [(3, 1, 0xffffffff, 0xffffffff), (2, 0, 0xffffffff, 0),
                         (1, 1, 0xffffffff, 1), (0, 2, 0, 1)],
        }
        for case, row in expected.items():
            for stage in ('vertex', 'fragment'):
                with self.subTest(case=case, stage=stage), patch.object(oracle, 'verify_gallium_integer_shader') as verify:
                    oracle.verify_gallium_arithmetic(None, None, None, None, None, None,
                        owner_profile=None, stage=stage, case=case)
                    pixels = list(struct.iter_unpack('<4I', verify.call_args.kwargs['pixels']))
                    self.assertEqual(pixels, [row[2]] * 16 if stage == 'vertex' else row * 4)


class NormalizedPackingOracleTests(unittest.TestCase):
    def test_signed_ff_byte_is_one_negative_step_in_both_graphics_stages(self):
        for stage in ('vertex', 'fragment'):
            with self.subTest(stage=stage), patch.object(oracle, 'verify_gallium_integer_shader') as verify:
                oracle.verify_gallium_normalized_packing(None, None, None, None, None, None,
                    owner_profile=None, stage=stage, case='pack-snorm4x8')
                pixels = verify.call_args.kwargs['pixels']
                self.assertEqual(len(pixels), 256)
                self.assertEqual([color[2] for color in struct.iter_unpack('<4I', pixels)],
                                 [0xbc010204] * 16)


class SampleByteOracleTests(unittest.TestCase):
    def test_srgb_decode_checks_both_views_and_original_storage(self):
        ident = oracle.GALLIUM_SAMPLE_IDENTITY
        root = (0x47585201, 128, 1, *ident, 1, 2, 128, 256, 0, 256, 512, 0, 512, 0, 640, 0) + (0,) * 14
        data = bytearray(1040)
        for slot, fmt in enumerate((8, 3)):
            struct.pack_into('<11I', data, 128 + slot * 64, 0x47584201, 64, 1, *ident, 1, slot, slot, slot, 0)
            struct.pack_into('<20I', data, 256 + slot * 128, 0x47584901, 128, 1, *ident, slot, 0, fmt, 0, 0,
                             4, 1, 1, 1, 1024, 1040, 0, 0, 640)
            struct.pack_into('<12I', data, 512 + slot * 64, 0x47585301, 64, 1, *ident, slot, 0, 0, 1, 1, 0)
        struct.pack_into('<19I', data, 640, 0x47584c01, 128, 1, *ident, 0, 0, 0, 1024, 1040, 0, 1024, 4, 1, 1, 1, 64, 0)
        struct.pack_into('<I', data, 640 + 24 * 4, 4)
        data[1024:] = bytes((10, 0, 0, 17, 64, 0, 0, 81, 128, 0, 0, 129, 192, 0, 0, 239))
        view = dict(allocation=dict(physical=4096, bytes=64), offset=0, bytes=16)
        space = Mock()
        space.read.side_effect = lambda addr, size: data[addr:addr + size]
        space.physical.return_value = 4096
        writable = []

        def check():
            oracle.verify_public_gles_srgb_decode_draw(Mock(ranges=[(4096, 4160, None)]), None,
                {'textures': [view, dict(view)]}, None, None, None, owner_profile=None)

        job = (None, space, None, None, None, writable, 0, root)
        with patch.object(oracle, 'public_gles_textured_job', return_value=job), \
                patch.object(oracle, 'verify_public_gles_textured_pixels') as pixels:
            check()
            self.assertEqual(pixels.call_args.args[-1], bytes((1, 10, 17, 17, 13, 64, 81, 81,
                                                               55, 128, 129, 129, 134, 192, 239, 239)))
            for offset in (256 + 8 * 4, 384 + 8 * 4, 640 + 17 * 4, 1024):
                data[offset] ^= 1
                with self.subTest(offset=offset), self.assertRaises(ValueError):
                    check()
                data[offset] ^= 1
            writable.append((4096, 4100))
            with self.assertRaisesRegex(ValueError, 'read-only'):
                check()
            pixels.assert_called_once()

    def test_dither_ranks_coverage_and_resolved_colors(self):
        enabled = [oracle.public_dither_image(i, True) for i in range(5)]
        disabled = [oracle.public_dither_image(i, False) for i in range(5)]
        self.assertEqual(enabled[4], disabled[4])
        self.assertEqual(enabled[4], oracle.public_multisample_pixels(
            struct.pack('<I', 0x5affffff), struct.pack('<I', 0x5a800000)))
        for slot, color in enumerate(((63, 128, 191, 191), (128, 191, 63, 191),
                                      (191, 63, 128, 191), (191, 191, 63, 128))):
            self.assertEqual(disabled[slot], oracle.public_multisample_pixels(bytes(4), bytes(color)))
            self.assertNotEqual(enabled[slot], disabled[slot])
            self.assertEqual(len(enabled[slot]), 256)
        # Test row zero and row one on both sides of the red, green and blue thresholds.
        self.assertEqual(enabled[0][36:40], bytes((62, 127, 191, 191)))
        self.assertEqual(enabled[0][100:104], bytes((63, 128, 192, 192)))
        for image, red in ((enabled[0], 31), (disabled[0], 32)):
            for y in range(3):
                for x in range(4):
                    start = (4 * y + x) * 16
                    resolved = oracle.resolve_rgba8_pixel(image[start:start + 16], 4)
                    expected = bytes((red if x == 2 and y != 1 else 32, 64, 96, 96)) if x else bytes(4)
                    self.assertEqual(resolved, expected)

    @classmethod
    def setUpClass(cls):
        (ROOT / '.artifacts').mkdir(exist_ok=True)
        cls.tmp = tempfile.TemporaryDirectory(prefix='sample-byte-unit-', dir=ROOT / '.artifacts')
        cls.out = Path(cls.tmp.name)
        cls.binary = build_bridge(cls.out, os.environ.get('OPENGPU_TEST_SANITIZERS') == '1', live=True)
        cls.observed = profile()
        cls.wire = cls.out / 'profile.bin'; cls.wire.write_bytes(profile_bytes(cls.observed))

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def fixture(self, case, samples):
        directory = Path(tempfile.mkdtemp(prefix=case, dir=self.out))
        packet = b'OGNSF001' + struct.pack('<16I', 1, 6, 75, 512, 93 * 512,
            *oracle.CASES[case], 1, 0, 128, 16, 4, 1, 0x30500073)
        path = directory / 'unit.ognsf'; path.write_bytes(packet)
        owner_profile = oracle.case_owner_profile(case)
        observed = profile(owner_profile)
        wire = directory / 'profile.bin'
        wire.write_bytes(profile_bytes(observed, owner_profile=owner_profile))
        process = subprocess.Popen([self.binary, path, wire, directory, str(samples), case],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=dict(os.environ, OPENGPU_NATIVE_HOST_TIMEOUT='15'))
        try:
            deadline = time.monotonic() + 15
            while not (directory / 'READY').exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(.01)
            self.assertTrue((directory / 'READY').exists(), process.communicate(timeout=1) if process.poll() is not None else '')
            description = json.loads((directory / 'sample-inputs.json').read_text())
            captured = (directory / 'record-0.capture').read_bytes()
            with oracle.SparseMemory(directory / 'union.memory') as initial:
                oracle.verify(initial, None, description, packet, captured, observed)
            # End the pending owner by a foreign receipt. Never invent actual
            # held/retired/ACK success to finish this CPU fixture.
            (directory / 'record-0.held.response').write_bytes(b'OGCMH001')
            stdout, stderr = process.communicate(timeout=5)
            self.assertNotEqual(process.returncode, 0)
            self.assertIn(b'wrong private wire magic', stderr)
            self.assertNotIn(b'completed', stdout)
            self.assertFalse((directory / 'cleanup.done').exists())
            return directory, description, packet, captured
        finally:
            if process.poll() is None:
                process.kill(); process.communicate()

    def test_live_capture_preflight_all_case_sample_pairs(self):
        for case in oracle.CASES:
            counts = (4,) if case == oracle.ALPHA_COVERAGE_TILES_CASE else (1, 2, 4)
            for samples in counts:
                with self.subTest(case=case, samples=samples):
                    directory, *_ = self.fixture(case, samples)
                    shutil.rmtree(directory)

    def test_known_source_arithmetic_and_exact_raw_samples(self):
        # Independent fixed examples from the committed ESSL, not a native
        # interpreter. All sample locations are subpixel positions.
        cases = [
            ('sample', 0, 0, 1, (0, .5, .5, 1)),
            ('sample', 0, 1, 2, (1, .75, .75, 2)),
            ('sample', 0, 2, 4, (2, .25, .75, 4)),
            ('sample', 0, 3, 4, (3, .75, .75, 8)),
            ('mrt', 3, 2, 4, (.25, .75, 5, 1)),
            ('varying', 3, 3, 4, (4.5625, 4.625, 3.9375, 4)),
            ('varying', 0, 0, 1, (.25,) * 4),
            ('mask-depth', 0, 1, 4, (.25,) * 4),
            ('mask-depth', 4, 3, 4, (1,)),
            ('mask-depth-keep', 4, 1, 2, (.5,)),
            ('mask-depth-keep', 0, 1, 2, (.75, .75, .25, 1)),
            ('truncation', 0, 1, 2, (2, 3, .75, .75)),
            ('signedness', 0, 3, 4, (2147483656, -2147483640, 3, 1)),
            ('sample-qualifier', 0, 3, 4, (3.8125, 3.875, 3.9375, 8)),
            ('alpha-to-coverage', 0, 0, 1, (.5, .5, .25, .5)),
            ('alpha-to-coverage', 1, 0, 2, (.25, .25, 0, .75)),
            ('alpha-to-coverage', 1, 1, 2, (.25,) * 4),
            ('alpha-to-coverage', 0, 1, 4, (.25,) * 4),
            ('alpha-to-coverage', 4, 0, 4, (.5,)),
            ('alpha-to-coverage', 4, 2, 4, (1,)),
            (oracle.ALPHA_COVERAGE_TILES_CASE, 0, 0, 4, (.25, .25, .25, .5)),
            (oracle.ALPHA_COVERAGE_TILES_CASE, 0, 2, 4, (.25,) * 4),
        ]
        for case, slot, sample, samples, expected in cases:
            self.assertEqual(oracle.sample_value(case, slot, sample, samples), expected)

    def test_interpolation_images_distinguish_locations_and_uncovered_samples(self):
        self.assertEqual(oracle.interpolation_value(0, 0, 0, 0, 1), (-.75, -.75, -.75, -.6875))
        self.assertEqual(oracle.interpolation_value(2, 0, 0, 0, 2), (.25, .125, .125, -.71875))
        self.assertEqual(oracle.interpolation_value(2, 0, 4, 1, 2), (1.0,))
        self.assertEqual(oracle.interpolation_value(1, 0, 0, 3, 4), (-.25, -.375, -.125, -.65625))
        unsigned, signed, *_ = oracle.sample_value('signedness', 0, 3, 4)
        self.assertEqual(struct.unpack('<2I', struct.pack('<2f', unsigned, signed)), (0x4f000000, 0xcf000000))

    def write_physical(self, source, destination, changes):
        shutil.copyfile(source, destination)
        with oracle.SparseMemory(source) as memory, destination.open('r+b') as output:
            for physical, data in changes:
                offset = 0
                while offset < len(data):
                    at = physical + offset; page = at & ~4095
                    size = min(len(data) - offset, 4096 - (at & 4095))
                    output.seek(memory.pages[page] + (at & 4095))
                    output.write(data[offset:offset + size]); offset += size

    def test_returned_images_completion_and_every_other_physical_byte(self):
        directory, description, packet, captured = self.fixture('sample', 4)
        try:
            source, returned = directory / 'union.memory', directory / 'synthetic.memory'
            command, _, _ = oracle.capture(captured, self.observed)
            # Hand-fill the four known sample tuples, independently of the
            # production sample_value implementation. Other MRTs retain clear.
            tuples = ((0, .25, .25, 1), (1, .75, .25, 2), (2, .25, .75, 4), (3, .75, .75, 8))
            expected = b''.join(struct.pack('<4f', *t) for t in tuples) * 16
            changes = []
            for image in description['images']:
                slot = image['slot']; size = image['viewBytes']
                raw = expected if slot == 0 else struct.pack('<f', .25) * (size // 4)
                changes.append((image['allocationPhysical'] + image['offset'], raw))
            completed = description['completionOriginal']
            changes.append((completed['allocationPhysical'] + completed['offset'], completion_fixture(command, 4)))
            self.write_physical(source, returned, changes)
            with oracle.SparseMemory(source) as before, oracle.SparseMemory(returned) as after:
                oracle.verify(before, after, description, packet, captured, self.observed)
                with self.assertRaises(ValueError):
                    oracle.verify(before, before, description, packet, captured, self.observed)
            # Sample lane swap, depth, inactive MRT, original RX, PTE,
            # descriptor and page-rounded image tail must each fail closed.
            addresses = [image['allocationPhysical'] + image['offset'] for image in description['images']]
            addresses += [description['images'][0]['allocationPhysical'] + description['images'][0]['viewBytes'],
                description['pteRanges'][0]['first']]
            addresses += [s['physical'] for s in description['privateSegments']]
            for index, address in enumerate(addresses):
                bad = directory / 'bad.memory'
                with oracle.SparseMemory(returned) as m:
                    byte = bytes([m.read(address, 1)[0] ^ 1])
                self.write_physical(returned, bad, [(address, byte)])
                with oracle.SparseMemory(source) as before, oracle.SparseMemory(bad) as after:
                    with self.assertRaises(ValueError, msg=str(index)):
                        oracle.verify(before, after, description, packet, captured, self.observed)
                bad.unlink()
            for key, value in [('caseId', 'mrt'), ('samples', 2), ('fragmentPC', 0), ('vertexWords', 1), ('gpuExecuted', True)]:
                bad = copy.deepcopy(description); bad[key] = value
                with oracle.SparseMemory(source) as before, oracle.SparseMemory(returned) as after:
                    with self.assertRaises(ValueError):
                        oracle.verify(before, after, bad, packet, captured, self.observed)
        finally:
            shutil.rmtree(directory)

    def test_four_tile_alpha_coverage_resolve_and_last_pixel_guard(self):
        case = oracle.ALPHA_COVERAGE_TILES_CASE
        directory, description, packet, captured = self.fixture(case, 4)
        try:
            owner_profile = oracle.case_owner_profile(case)
            observed = profile(owner_profile)
            command, _, _ = oracle.capture(captured, observed, owner_profile=owner_profile)
            source, returned = directory / 'union.memory', directory / 'synthetic.memory'
            colors = ((.25, .25, .25, .5), (.25, .25, 0, .75), (.25,) * 4, (.25,) * 4)
            changes = []
            for image in description['images']:
                slot = image['slot']
                pixel = (struct.pack('<4f', .5, 1, 1, 1) if slot == 4 else
                         struct.pack('<4f', *colors[slot]) + struct.pack('<f', .25) * 12)
                changes.append((image['allocationPhysical'], pixel * 25))
            resolve = next(view for view in description['frameResources'] if view['role'] == 2)
            address = resolve['allocationPhysical']
            changes.append((address, struct.pack('<4f', .25, .25, .25, .3125) * 25))
            completed = description['completionOriginal']['allocationPhysical']
            changes.append((completed, completion_fixture(command, 4, width=25, height=1, tiles=4,
                                                          resolved_bytes=400)))
            self.write_physical(source, returned, changes)
            with oracle.SparseMemory(source) as before, oracle.SparseMemory(returned) as after:
                oracle.verify(before, after, description, packet, captured, observed)
            bad = directory / 'bad.memory'
            for offset, message in [(384, 'alpha-to-coverage resolve differs'), (400, 'guard changed')]:
                self.write_physical(returned, bad, [(address + offset, b'\x01')])
                with oracle.SparseMemory(source) as before, oracle.SparseMemory(bad) as after:
                    with self.assertRaisesRegex(ValueError, message):
                        oracle.verify(before, after, description, packet, captured, observed)
        finally:
            shutil.rmtree(directory)

    def test_resolve_load_bytes_share_words_and_clip_partial_rows(self):
        expected = {'rgba8': 4624, 'rgba8-srgb': 4624, 'rgba8-srgb-sample0': 2312, 'rgba32f': 9248,
                    'r8-sample0': 1156, 'rg8-sample0': 2312, 'rgba16f-sample0': 2312,
                    'rgb8-sample0': 51, 'rgb16f-sample0': 102, 'rgb32f-sample0': 204,
                    'rgba32f-sample0': 4624, 'd24s8': 2312, 'color-3-reuse': 96,
                    'd16': 48, 'd24': 48, 'd32f': 48, 'd32fs8': 48, 's8': 24}
        for fmt, size in enumerate(oracle.COLOR_RESOLVE_BYTES):
            # Three source pixels in each of two rows. R8 and R16
            # integer selections touch every word, including the tail.
            expected[f'color-{fmt}'] = 6 * (max(8, size) if 9 <= fmt <= 27 and size >= 4 else 4 * size)
        self.assertEqual({case: oracle.resolve_load_bytes(case) for case in oracle.GALLIUM_RESOLVE_CASES}, expected)

    def test_typed_mrt_attachment_bits(self):
        formats = {fmt for group in oracle.TYPED_MRT_GROUPS for fmt in group}
        self.assertEqual(formats, set(range(36)) - {32, 33})
        self.assertEqual((formats - {2}) | set(oracle.GALLIUM_RGB_TARGETS), set(range(36)))
        for group in (*oracle.TYPED_MRT_GROUPS, oracle.GALLIUM_RGB_TARGETS):
            self.assertEqual(len(set(group)), 4)
            for fmt in group:
                kind, texel = oracle.typed_mrt_texel(fmt)
                self.assertEqual(len(texel), oracle.COLOR_RESOLVE_BYTES[fmt])
                self.assertEqual(kind, 2 if fmt in range(9, 26, 2) else 1 if 9 <= fmt <= 27 else 0)
        for fmt, expected in ((2, 'ff40bf'), (4, '17fa'), (5, 'bff4'), (6, '2ffa'), (8, 'ff89e1ff'),
                              (17, 'f9ff0d00'), (22, '05112603'), (27, '054460c2'), (34, '00b80034003e003c')):
            self.assertEqual(oracle.typed_mrt_texel(fmt)[1], bytes.fromhex(expected))

    def test_recycled_resolve_handle_cannot_replace_or_alias_the_source(self):
        memory = Mock(ranges=[(0x1000, 0x2000, 0), (0x2000, 0x3000, 4096)])
        memory.read.return_value = b'\x3c' * 4096
        desc = {'source': {'physical': 0x1000, 'bytes': 4096},
                'replacement': {'physical': 0x2000, 'bytes': 4096},
                'resourceMaps': [{'physical': 0x1000, 'bytes': 4096}], 'privateSegments': []}
        oracle.verify_replacement_gem(memory, desc, [(0x3000, 0x4000)])
        memory.read.assert_called_once_with(0x2000, 4096)
        with self.assertRaisesRegex(ValueError, 'distinct'):
            oracle.verify_replacement_gem(memory, dict(desc, replacement=desc['source']), [])
        with self.assertRaisesRegex(ValueError, 'write authority'):
            oracle.verify_replacement_gem(memory, desc, [(0x2fff, 0x3001)])
        for name in ('resourceMaps', 'privateSegments'):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, 'mapped'):
                oracle.verify_replacement_gem(memory, {**desc, name: [{'physical': 0x1fff, 'bytes': 2}]}, [])
        memory.read.return_value = b'\x3c' * 4095 + b'\xa5'
        with self.assertRaisesRegex(ValueError, 'distinct'):
            oracle.verify_replacement_gem(memory, desc, [])

    def test_all_color_resolves_distinguish_selected_and_averaged_samples(self):
        self.assertEqual(len(oracle.COLOR_RESOLVE_BYTES), 36)
        for fmt, size in enumerate(oracle.COLOR_RESOLVE_BYTES):
            case = f'color-{fmt}'
            with self.subTest(fmt=fmt):
                samples = [oracle.resolve_source_sample(case, 1, 2, i) for i in range(4)]
                result = oracle.resolved_pixel(case, 1, 2)
                self.assertEqual([len(v) for v in samples + [result]], [size] * 5)
                if 9 <= fmt <= 27:
                    self.assertEqual(result, samples[0])
                    self.assertNotIn(result, samples[1:])
                else:
                    self.assertNotIn(result, samples)
        for fmt, expected in ((4, '17ba'), (5, 'b4b4'), (6, '2eba'), (7, 'ff02f46f'),
                              (8, 'e189e140'), (27, '6f8091a2'), (28, '003a'), (31, '0000403f0000803e')):
            self.assertEqual(oracle.resolved_pixel(f'color-{fmt}', 1, 2), bytes.fromhex(expected))

    def test_depth_resolves_keep_the_original_first_sample_bits(self):
        for case in ('s8', 'd16', 'd24', 'd32f', 'd32fs8'):
            samples = [oracle.resolve_source_sample(case, 1, 2, i) for i in range(oracle.GALLIUM_RESOLVE_CASES[case][2])]
            self.assertEqual(oracle.resolved_pixel(case, 1, 2), samples[0])
            self.assertNotIn(samples[0], samples[1:])
        self.assertEqual(oracle.resolved_pixel('d32fs8', 1, 2), struct.pack('<fI', 66 / 1024, 0xbaddad66))
        self.assertEqual(oracle.resolved_pixel('s8', 1, 2), b'\x66')

    def test_sample_zero_preserves_half_payloads_and_short_pixels(self):
        self.assertEqual(oracle.resolved_pixel('r8-sample0', 1, 2), bytes((7,)))
        self.assertEqual(oracle.resolved_pixel('rg8-sample0', 17, 18), bytes((71, 82)))
        self.assertEqual(oracle.resolved_pixel('rgb8-sample0', 1, 2), bytes((7, 18, 29)))
        self.assertEqual(oracle.resolved_pixel('rgb16f-sample0', 1, 2), bytes.fromhex('0080 a47e a500'))
        self.assertEqual(oracle.resolved_pixel('rgb32f-sample0', 1, 2),
                         bytes.fromhex('00000000 a400c07f dd130000'))
        self.assertEqual(oracle.resolved_pixel('rgba16f-sample0', 1, 2), bytes.fromhex('0080 527e 5300 52bc'))
        self.assertEqual(oracle.resolve_source_sample('rgba16f-sample0', 1, 2, 1),
                         bytes.fromhex('0000 537e 5400 53bc'))

    def test_srgb_resolve_distinguishes_linear_light_mean_and_sample_zero(self):
        self.assertEqual(oracle.resolved_pixel('rgba8-srgb', 3, 3), bytes((188, 137, 225, 18)))
        self.assertEqual(oracle.resolved_pixel('rgba8-srgb-sample0', 3, 3), bytes((0, 255, 255, 12)))
        self.assertEqual(oracle.resolved_pixel('rgba8-srgb-sample0', 4, 3), bytes((255, 0, 0, 13)))


class VertexFeedbackTests(unittest.TestCase):
    def test_two_triangles_and_guard_bytes(self):
        from native_vertex_feedback import feedback_bytes
        position = (-1., -1., 0., 1.)
        captured = (-.5, 0., 2., 4.)
        record = struct.pack('<9f', *position, *captured, 4.)
        packed, separate = (feedback_bytes(split, 2) for split in (False, True))
        self.assertEqual(packed[64:100], record)
        self.assertEqual(packed[64:172], packed[172:280])
        self.assertEqual(packed[280:], b'\x5a' * 232)
        self.assertEqual(separate[64:80], record[:16])
        self.assertEqual(separate[320:336], record[16:32])
        self.assertEqual(separate[448:472], struct.pack('<6f', 4, 8, 4, 4, 8, 4))
        self.assertEqual(separate[160:320], b'\x5a' * 160)
        self.assertEqual(separate[416:448], b'\x5a' * 32)
        self.assertEqual(separate[472:], b'\x5a' * 40)

    def test_eviction_and_restore_reject_stale_counts_or_varyings(self):
        from native_vertex_feedback import check_checkpoint
        root = 0x80401234
        control = [0] * 128
        control[:14] = (0x47544601, 512, 1, 4, 1, 19, 31, 2, 2, 3, 4, 4, 1, 0)
        control[28:42] = (48, 0, 48, 0, 12, 0, 0, 0, 1, 0, 3, 0, 0, root)
        control[48:57] = (*range(8), 68)
        final = control.copy()
        final[3] = 5
        final[28:44] = (96, 0, 96, 0, 24, 0, 0, 0, 2, 0, 6, 0, 0, root, 0, 6)
        check_checkpoint(tuple(control), tuple(final), root, True, 1)
        for words in (control, final):
            for index in (3, 8, 28, 32, 36, 37, 38, 41, 56):
                words[index] ^= 1
                with self.subTest(record='restore' if words is control else 'evict', index=index):
                    with self.assertRaises(ValueError):
                        check_checkpoint(tuple(control), tuple(final), root, True, 1)
                words[index] ^= 1


class SampleControllerGuardTests(unittest.TestCase):
    def test_public_extension_draw_profiles_and_readback(self):
        args = ['--executor', 'executor', '--executor-qualification', 'executor.json',
                '--bridge-command', 'bridge', '--joint-verilator-rtl', 'rtl']
        cube = controller.verify_public_gles31_cube_array_draw
        gather = controller.verify_public_gles_runtime_gather_draw
        blend = controller.verify_public_gles31_four_attachments_independent_blend_draw
        for mode, verify, profile in (
                ('31-cube-array-texture-fetch', cube, controller.SAMPLE_JOINT_GEOMETRY_PROFILE),
                ('32-srgb-decode-draw', controller.verify_public_gles_srgb_decode_draw,
                 controller.SAMPLE_JOINT_RESOURCE_PROFILE),
                ('32-cube-array-draw', cube, controller.SAMPLE_JOINT_RESOURCE_PROFILE),
                ('31-runtime-gather', gather, controller.SAMPLE_JOINT_GEOMETRY_PROFILE),
                ('31-four-attachments-independent-blend-draw', blend, controller.SAMPLE_JOINT_GEOMETRY_PROFILE),
                ('32-android-gather-draw', gather, controller.SAMPLE_JOINT_RESOURCE_PROFILE),
                ('32-indexed-blend-draw', blend, controller.SAMPLE_JOINT_RESOURCE_PROFILE)):
            with self.subTest(mode=mode), patch.object(controller, 'run') as run, redirect_stdout(StringIO()):
                controller.main([*args, f'--public-gles{mode}'])
                run.assert_called_once()
                selected = run.call_args.kwargs
                self.assertEqual(selected['owner_profile'], profile)
                self.assertEqual(selected['verify_case'].keywords['owner_profile'], profile)
                self.assertIs(selected['verify_case'].func, verify)
                self.assertTrue(selected['gl_color_readback'])
        with patch.object(controller, 'run_public_geometry_live') as run, redirect_stdout(StringIO()):
            controller.main([*args, '--public-gles32-bounding-box-draw'])
            run.assert_called_once()
            self.assertEqual(run.call_args.kwargs, dict(es32=True, uniforms='box'))
        for mode, layout in (('capacity', 'distinct'), ('shared', 'shared')):
            with self.subTest(mode=mode), patch.object(controller, 'run_public_geometry_live') as run, redirect_stdout(StringIO()):
                controller.main([*args, f'--public-gles32-joint-{mode}-draw'])
                run.assert_called_once()
                self.assertEqual(run.call_args.kwargs, dict(es32=True, capacity=layout))

    def test_patch_entry_hold_requires_a_reset_path(self):
        args = ['--executor', 'executor', '--executor-qualification', 'executor.json',
                '--bridge-command', 'bridge', '--joint-verilator-rtl', 'rtl', '--hold-patch-fetch', 'fs']
        with patch.object(controller, 'run_public_geometry_live') as run, redirect_stdout(StringIO()), redirect_stderr(StringIO()):
            for mode in ('geometry', 'vertex-fault', 'fragment-fetch-fault'):
                with self.subTest(mode=mode), self.assertRaises(SystemExit):
                    controller.main([*args, f'--public-gles32-{mode}-draw'])
            run.assert_not_called()
            for mode, fault in (('reset', 'admin'), ('timeout', 'watchdog'), ('scheduler-timeout', 'scheduler')):
                controller.main([*args, f'--public-gles32-{mode}-draw'])
                self.assertEqual(run.call_args.args[0].hold_patch_fetch, 'fs')
                self.assertEqual(run.call_args.kwargs, dict(es32=True, fault=fault))
                run.reset_mock()

    def test_gles_dither_controller_selects_gss7_for_both_variants(self):
        args = ['--executor', 'executor', '--executor-qualification', 'executor.json',
                '--bridge-command', 'bridge', '--public-gles-multisample-dither']
        for case in ('dither-on', 'dither-off'):
            with patch.object(controller, 'run') as run, redirect_stdout(StringIO()), redirect_stderr(StringIO()):
                with self.assertRaises(SystemExit):
                    controller.main([*args, case])
                with self.assertRaises(SystemExit):
                    controller.main([*args, case, '--joint-verilator-rtl', 'rtl', '--samples', '2'])
                run.assert_not_called()
                controller.main([*args, case, '--joint-verilator-rtl', 'rtl'])
                run.assert_called_once()
                selected = run.call_args.kwargs
                self.assertEqual(selected['owner_profile'], controller.SAMPLE_JOINT_DITHER_PROFILE)
                self.assertEqual(selected['public_multisample'], case)
                self.assertIs(selected['verify_case'].keywords['dither'], case == 'dither-on')
                self.assertEqual(selected['verify_case'].keywords['samples'], 4)

    def test_missing_model_qualification_and_copied_checker_never_probe(self):
        parent = ROOT / '.artifacts'; parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='sample-controller-unit-', dir=parent) as temp:
            directory = Path(temp)
            sessions = directory / 'sessions'
            sessions.mkdir()
            launched = directory / 'unexpected-launch'
            fake = directory / 'unqualified-executor'
            fake.write_text('#!' + sys.executable + '\nfrom pathlib import Path\nPath(' +
                            repr(str(launched)) + ').write_text("unqualified probe")\n')
            fake.chmod(0o755)
            qualification = directory / 'qualification.json'; qualification.write_text('{}\n')
            bridge = directory / 'bridge.json'
            bridge.write_text(json.dumps([sys.executable, '-c', 'raise RuntimeError("unqualified bridge")', '{ipc}']))
            copied = directory / 'copied-checker.py'; copied.write_text('raise SystemExit(0)\n')
            checker = ROOT / 'scripts/prepare_owner_executor.py'
            args = [controller.__file__, '--executor', str(fake), '--executor-qualification', str(qualification),
                    '--executor-checker-python', sys.executable, '--bridge-command', str(bridge),
                    '--program', str(directory / 'absent.ognsf'), '--case', 'sample', '--timeout', '30']
            with patch.object(controller, 'tempfile') as temporary:
                temporary.mkdtemp.side_effect = lambda *, prefix, dir: tempfile.mkdtemp(prefix=prefix, dir=sessions)
                with patch.object(sys, 'argv', [*args, '--executor-checker', str(checker)]), redirect_stdout(StringIO()):
                    with self.assertRaises(subprocess.CalledProcessError):
                        controller.main()
                self.assertFalse(launched.exists())
                self.assertEqual(list(sessions.iterdir()), [])

                temporary.reset_mock()
                with patch.object(sys, 'argv', [*args, '--executor-checker', str(copied)]):
                    with self.assertRaisesRegex(ValueError, 'original guarded source checker'):
                        controller.main()
                for command in (["docker", "run", "--name", "owned", "--name", "other", "image", "{ipc}"],
                                ["docker", "run", "--name=owned", "image", "{ipc}"],
                                ["docker", "exec", "--name", "owned", "image", "{ipc}"]):
                    bridge.write_text(json.dumps(command))
                    with patch.object(sys, 'argv', [*args, '--executor-checker', str(checker),
                                                   '--bridge-container-name', 'owned']):
                        with self.assertRaisesRegex(ValueError, 'one exact owned container name'):
                            controller.main()
                temporary.mkdtemp.assert_not_called()


if __name__ == '__main__':
    unittest.main()
