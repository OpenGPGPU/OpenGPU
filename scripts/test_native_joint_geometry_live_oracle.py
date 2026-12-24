#!/usr/bin/env python3
from pathlib import Path
import json
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

from five_stage_frame_oracle import bits
from five_stage_inputs import BINDINGS, FRAME_CLEAR, FRAME_PITCH, STAGES
from native_joint_geometry_mesa_oracle import (
    COMPRESSED_FORMAT_SET_COUNT, CONTEXT_SWITCH_RECORDS, IMAGE_OFFSET, ORDINARY_MASK_PITCH, PIXEL_MASK_PITCH, POINT_X, POINT_Y,
    UNIFORM_RECOVERY_RECORDS,
    amplified_primitives, checked_texture_graph, compressed_catalog_texel, compressed_signature,
    expected_image, feedback_step, mesa_case, mesa_records,
    observe_context_mapping, uniform_graph,
    tessellation_coordinate_words, verify_geometry_continuation, verify_mesa_images, verify_patch_variant_code,
    verify_stage_precision_programs,
)

from native_graphics_uniform_oracle import SparseMemory
from native_joint_geometry_live_oracle import (
    CHECKED_TEXTURE_PROFILE, FEEDBACK_PROFILE, FRAGMENT_FETCH_FAULT, FRAGMENT_READ_FAULT, GEOMETRY_BASE, GeometryPair, MAGIC, MODES,
    PIXEL_MASK_PROFILE, PROFILE, RECORDS,
    RECOVERY_RECORDS, TAIL_BASE,
    VERTEX_READ_FAULT, WORDS,
    address, capture, cleanup_checked, decode, detail_prefix, geometry_read_line, original_records,
    WRITE_FAULT_OFFSET, owned_writable, paired_capture, patch_failure_mode, physical, profile_words, receipt_words,
    record_mode, reset_receipt,
    retired_receipt, verify_guards,
)

ROOT = Path(__file__).resolve().parents[1]


def sparse(path, pages):
    data = bytearray(b'OGMEM001' + struct.pack('<II', len(pages), len(pages)))
    for base, contents in sorted(pages.items()):
        if len(contents) != 4096:
            raise ValueError('invalid sparse fixture page')
        data.extend(struct.pack('<QQII', base, base + 4096, 0xa5, 0))
    for base, contents in sorted(pages.items()):
        data.extend(struct.pack('<Q', base) + contents)
    path.write_bytes(data)


def profile():
    blocks = (
        (0x360, (0x47435201, 16, 0x8b67ff, 2, 16, 8, 128, 128, 0xffffffff, 16384, 16, 8,
                 0x10000000, 32, 131072, 4)),
        (0x160, (0x474e4305, 8, 0x474e4a02, 0x08000200, 0xc2100800, 0x08000800, 0xe4908000, 0x8813db02)),
        (0x340, (0x47434901, 8, 0x7f, 14, 12, 4, 0xffffffff, 128)),
        (0x240, (0x47515601, 8, 0x0b0a0908, 0x47514f01, 64, 8, 0x01001001, 63)),
        (0x260, (0x47464301, 8, 0x1003010c, 0x47544601, 512, 0x04400408, 69, 255)),
        (0x280, (0x47515001, 8, 0x0010040d, 0x47504f01, 64, 0x00204008, 0x8c88, 63)),
        (0x3a0, (0x47554301, 16, 1, 0x7f, 3, 12, 24, 16384, 1024, 1024, 256, 64,
                 0x0e00000b, 0x1c00002b, 0x1e00002b, 31)),
        (0x4e0, (0x474e5001, 8, 512, 2048, 2048, 512, 15, 0)),
        (0x300, (0x47534c01, 8, 31, 32, 1048576, 0x04051918, 0x320, 0x138)),
        (0x500, (0x47475301, 8, 0x1f, 0x474e4a02, 0x474e4603, 0x474e5902, 0xff840206, 0x04001000)),
        (0x600, PROFILE),
    )
    words = [dict(address=base + 4 * index, value=value)
             for base, values in blocks for index, value in enumerate(values)]
    registers = [dict(address=item[0], value=item[1]) for item in (
        (0, 0x47550002), (0x60, 0x22c08040), (0x68, 0x160), (0x320, 1048576), (0x158, 0x02020810))]
    return dict(schema='opengpu-protected-joint-geometry-owner-profile-v1',
                resetCount=1, gpuExecution=False, words=words, registers=registers)


def held(row, mode='normal', read_fault_line=0):
    detail = list(detail_prefix(mode, 7, row)) + [0] * 38
    completion = 0x11f05 if mode == 'write-fault' else 0x10f05 if mode == 'read-fault' else 0x18705
    return dict(phase='held', record=row['record'], commandId=5, completion=completion,
                gnz3=detail, physicalWriteFaults=int(mode == 'write-fault'),
                physicalReadFaults=int(mode == 'read-fault'), physicalReadFaultLine=read_fault_line,
                heldIrq=3, heldIrqAsserted=True, heldLegacyStatus=0, heldStatus=0x22,
                metadataReadBytes=64, heldCompletionDrained=True,
                readOnlyGuards=True, sourceQualificationRequired=True)


def packet(profile_value, row, *, recovery=False, mode=None):
    if mode is None:
        mode = record_mode(row['record'], recovery)
    detail = () if mode == 'cancel' else detail_prefix(mode, 7, row)
    trace = [(1, 0xc4, 5, 0), (1, 0xc8, 15, 0), (1, 0xfc, 512, 0),
             (1, 0x108, 7, 0), (1, 0x10c, row['pass'], 0), (1, 0x110, row['generation'], 0),
             (1, 0x100, 0x474a0200 | (row['domain'] << 1), 0),
             (1, 0x14c, 0x80400011, 0), (1, 0x150, 0x80400011, 0), (1, 0xf4, 0x4000, 0),
             (1, 0x11c, 1, 0)]
    fault_completion = {'write-fault': 0x11f05, 'read-fault': 0x10f05, VERTEX_READ_FAULT: 0x11705}
    checks = [] if mode == 'cancel' else [(0x124, 0xffffffff, fault_completion.get(mode, 0x18705))]
    if checks:
        checks += [(address(index), 0xffffffff if index < 8 else 0,
                    detail[index] if index < 8 else 0) for index in range(WORDS)]
    magic = b'OGCAP008' if mode == 'write-fault' else b'OGCAP010' if mode == 'read-fault' else \
            b'OGCAP009' if mode == 'cancel' else b'OGCAP012' if mode == VERTEX_READ_FAULT else b'OGCAP007'
    data = bytearray(magic)
    if mode == 'write-fault':
        data.extend(struct.pack('<QI', row['allocation'] + row['imageOffset'] + WRITE_FAULT_OFFSET, 0x8000))
    data.extend(struct.pack('<QII', 1000000, 16, 5))
    for fmt, rows in (('II', profile_value.discovery), ('QQ', [(0x1000, 0x2000)]),
                      ('IIII', trace), ('III', checks), ('II', [])):
        data.extend(struct.pack('<I', len(rows)))
        for item in rows:
            data.extend(struct.pack('<' + fmt, *item))
    return bytes(data)


def synthetic_rows(count=RECOVERY_RECORDS):
    rows = [dict(record=index, domain=index // 5 if count == RECOVERY_RECORDS else index,
                 generation=9, allocation=0x1000 + index * 4096,
                 allocationBytes=4096, imageOffset=0, imageBytes=1024)
            for index in range(count)]
    for row in rows:
        row['pass'] = 8
    return rows


class JointGeometryLiveOracle(unittest.TestCase):
    row = {'record': 0, 'domain': 0, 'pass': 11, 'generation': 41}

    @classmethod
    def setUpClass(cls):
        (ROOT / '.artifacts').mkdir(exist_ok=True)

    def test_compressed_format_sets_cover_all_ids_and_distinguish_color_semantics(self):
        observed = {compressed_catalog_texel(stage, mip, case)[0]
                    for stage in (0, 5, 3, 1) for case in range(COMPRESSED_FORMAT_SET_COUNT) for mip in (0, 1)}
        self.assertEqual(observed, set(range(54, 64)) | set(range(65, 93)))
        format_id, footprint, _, rgba = compressed_catalog_texel(3, 0, 2)
        self.assertEqual((format_id, footprint), (65, (4, 4)))
        self.assertEqual(rgba, (1092 / 8192, 1991 / 4096, 1493 / 2048, 1799 / 2048))
        self.assertNotEqual(compressed_signature(3, 0, 2), compressed_signature(1, 0, 2))
        self.assertEqual(compressed_catalog_texel(1, 1, 1)[3], (-515 / 1023, 0, 0, 1))
        self.assertEqual(compressed_catalog_texel(3, 0, 0)[3], (68 / 255, 101 / 255, 134 / 255, 1))
        self.assertEqual(compressed_catalog_texel(3, 1, 0)[3], (0, 0, 0, 0))

    def test_checked_texture_graph_reads_each_selected_exact_view(self):
        identity = (1, 11, 41)
        colors = (0x000000ff, 0x0000ff00, 0xff000003, 0xffff0000, 0xff0000ff, 0xff00ff00)
        units = (*range(15), 95)
        mapping = tuple(sum(unit << (7 * offset) for offset, unit in enumerate(units[start:start + 4]))
                        for start in range(0, 32, 4))
        for buffer in (True, False):
            with self.subTest(buffer=buffer):
                metadata, payloads = {}, {}
                geometry = [0] * 256
                for stage, color in enumerate(colors):
                    root = 0x10000 + stage * 0x4000
                    first = 181 + stage * 10 if stage < 3 else 226 + (stage - 3) * 10
                    geometry[first:first + 10] = (root, 0xffff, *mapping)
                    bindings, images, samplers, levels = (root + offset for offset in (0x200, 0x1000, 0x2000, 0x3000))
                    metadata[root] = (0x47585202, 128, 1, *identity, stage, 16, bindings, 0, 0, images, 0, 0,
                                      samplers, 0, 0, 0, 0xffff, *mapping, 0, 0, 0, 0, 0)
                    for slot, unit in enumerate(units):
                        address = 0x300040 if unit < 95 else 0x300080 + stage * 64
                        target, size, pitch, tail = 0, 1, 4, (0, 0, 0)
                        if unit < 95:
                            payload = b'\x00\x00\x00\xff' + b'\xa5' * 60
                        elif buffer:
                            target, pitch, tail = 5, 0, (2, 8, 0)
                            payload = struct.pack('<2I', 0xff000000, color)
                            metadata[samplers + slot * 64] = (0,) * 16
                        else:
                            size, pitch = 4, 16
                            payload = bytes(component for texel in range(16) for component in (
                                255 * (texel == 1) if stage == 4 else 16 + 3 * texel + stage,
                                70 + 3 * texel + stage, 130 + 3 * texel + stage, 255))
                        payloads[address] = payload
                        extent = (address, address + len(payload), 0)
                        metadata[bindings + 64 * slot] = (
                            0x47584202, 64, 1, *identity, stage, unit, slot, slot, 0, target, 0, 0, 0, 0)
                        metadata[images + 128 * slot] = (
                            0x47584901, 128, 1, *identity, slot, target, 3, 0, 0, size, size, 1, 1, *extent,
                            1, levels, 0, 0, slot, 0, 0, 0, 0, 0, *tail, 0)
                        metadata[levels + 128 * slot] = (
                            0x47584c01, 128, 1, *identity, slot, target, 0, *extent, address,
                            size, size, 1, 1, pitch, 0, 0, 0, 0, 0, 0, 4, *tail, 0, 0, 0, 0)

                def words(address, count):
                    result = metadata[address]
                    self.assertEqual(len(result), count)
                    return result

                def read(address, count):
                    result = payloads[address]
                    self.assertEqual(len(result), count)
                    return result

                memory = Mock()
                memory.read.side_effect = read
                row = dict(domain=2, bufferTextures=buffer, gatherTextures=not buffer)
                with patch('native_joint_geometry_mesa_oracle.physical', side_effect=lambda *args: args[2]) as walk:
                    checked_texture_graph(memory, 0, identity, geometry, words, row)
                    self.assertEqual(walk.call_count, 96)
                    walk.assert_any_call(memory, 0, 0x300080, 8 if buffer else 64, 3)
                    strict = metadata.copy()
                    for address, record in strict.items():
                        if record[0] == 0x47585202:
                            metadata[address] = (0x47585282, 128, 0x81, *record[3:])
                    checked_texture_graph(memory, 0, identity, geometry, words, row, bounded_draw=True)
                    with self.assertRaisesRegex(ValueError, 'changed its root'):
                        checked_texture_graph(memory, 0, identity, geometry, words, row)
                    metadata.update(strict)
                    with self.assertRaisesRegex(ValueError, 'changed its root'):
                        checked_texture_graph(memory, 0, identity, geometry, words, row, bounded_draw=True)
                    payload = payloads[0x300080]
                    payloads[0x300080] = payload[:-1] + bytes((payload[-1] ^ 1,))
                    with self.assertRaisesRegex(ValueError, 'changed the original texels'):
                        checked_texture_graph(memory, 0, identity, geometry, words, row)

    def test_exact_profile_and_ognp0004_wire(self):
        value = profile_words(profile())
        self.assertEqual(len(value.words), 100)
        self.assertEqual(len(value.registers), 5)
        self.assertEqual(value.packet()[:8], b'OGNP0004')
        self.assertEqual(struct.unpack_from('<I', value.packet(), 8)[0], 100)
        self.assertEqual(tuple(dict(value.words)[0x600 + 4 * index] for index in range(4)), PROFILE)
        compact = profile()
        l2 = next(word for word in compact['words'] if word['address'] == 0x398)
        l2['value'] = 1024
        self.assertEqual(dict(profile_words(compact).words)[0x398], 1024)
        l2['value'] = 2048
        with self.assertRaisesRegex(ValueError, 'exact protected geometry profile'):
            profile_words(compact)
        wrong = profile()
        wrong['words'][2]['value'] ^= 1 << 22
        with self.assertRaisesRegex(ValueError, 'exact protected geometry profile'):
            profile_words(wrong)

    def test_pixel_mask_profile_requires_both_magic_and_independent_permission(self):
        old = profile()
        with self.assertRaises(ValueError):
            profile_words(old, pixel_mask=True)
        mask = profile()
        words = {word['address']: word for word in mask['words']}
        words[0x600]['value'], words[0x604]['value'], *_ = PIXEL_MASK_PROFILE
        self.assertEqual(tuple(dict(profile_words(mask, pixel_mask=True).words)[0x600 + 4 * i]
                               for i in range(4)), PIXEL_MASK_PROFILE)
        with self.assertRaises(ValueError):
            profile_words(mask)
        words[0x604]['value'] = PROFILE[1]
        with self.assertRaises(ValueError):
            profile_words(mask, pixel_mask=True)

    def test_feedback_profile_requires_exact_transport_and_safe_reset(self):
        source = profile()
        words = {word['address']: word for word in source['words']}
        regs = {word['address']: word for word in source['registers']}
        words[0x600]['value'], words[0x604]['value'], *_ = FEEDBACK_PROFILE
        regs[0x60]['value'] |= 1 << 18
        self.assertEqual(dict(profile_words(source, feedback=True).words)[0x600], FEEDBACK_PROFILE[0])
        words[0x398]['value'] = 1024
        with self.assertRaisesRegex(ValueError, '128 KiB L2'):
            profile_words(source, feedback=True, full_capacity=True)
        words[0x398]['value'] = 128 * 1024
        self.assertEqual(dict(profile_words(source, feedback=True, full_capacity=True).words)[0x398], 128 * 1024)
        with self.assertRaises(ValueError):
            profile_words(source, pixel_mask=True)
        regs[0x60]['value'] ^= 1 << 18
        with self.assertRaisesRegex(ValueError, 'GTF1 transport or safe reset'):
            profile_words(source, feedback=True)
        regs[0x60]['value'] |= 1 << 18
        words[0x274]['value'] -= 4
        with self.assertRaisesRegex(ValueError, 'GTF1 transport or safe reset'):
            profile_words(source, feedback=True)

    def test_checked_texture_profile_binds_the_compute_namespace_bit(self):
        source = profile()
        words = {word['address']: word for word in source['words']}
        source['registers'][1]['value'] |= 1 << 18
        words[0x600]['value'], words[0x604]['value'], *_ = CHECKED_TEXTURE_PROFILE
        with self.assertRaisesRegex(ValueError, 'exact protected geometry profile'):
            profile_words(source, pixel_mask=True, checked_textures=True)
        words[0x368]['value'] |= 1 << 24
        verified = profile_words(source, pixel_mask=True, checked_textures=True)
        self.assertEqual(dict(verified.words)[0x368], 0x18b67ff)
        words[0x600]['value'], words[0x604]['value'], *_ = FEEDBACK_PROFILE
        with self.assertRaisesRegex(ValueError, 'exact protected geometry profile'):
            profile_words(source, feedback=True)

    def test_advanced_blend_discovery_requires_verified_gab1_and_geometry_flag(self):
        from native_joint_geometry_live_oracle import ADVANCED_BLEND_DISCOVERY

        source = profile()
        words = {word['address']: word for word in source['words']}
        source['registers'][1]['value'] |= 1 << 18
        words[0x600]['value'], words[0x604]['value'], *_ = CHECKED_TEXTURE_PROFILE
        words[0x368]['value'] |= (1 << 24) | (1 << 15)
        words[0x604]['value'] |= 1 << 8
        gab = [dict(address=0x4c0 + 4 * i, value=value) for i, value in enumerate(ADVANCED_BLEND_DISCOVERY)]
        source['words'][72:72] = gab
        verified = profile_words(source, checked_textures=True, advanced_blend=True)
        self.assertEqual(len(verified.discovery), 113)
        self.assertEqual(dict(verified.words)[0x604], 0x80fdff)
        gab[4]['value'] ^= 1
        with self.assertRaisesRegex(ValueError, 'exact GAB1'):
            profile_words(source, checked_textures=True, advanced_blend=True)
        gab[4]['value'] ^= 1
        words[0x604]['value'] ^= 1 << 8
        with self.assertRaisesRegex(ValueError, 'exact protected geometry profile'):
            profile_words(source, checked_textures=True, advanced_blend=True)

    def test_combined_discovery_requires_complete_ordered_sample_and_geometry_banks(self):
        from native_joint_geometry_live_oracle import SAMPLE_INPUT_PROFILE
        from owner_resource_contract import SAMPLE_JOINT_GEOMETRY_WORDS

        source = profile()
        source['registers'][1]['value'] |= 1 << 18
        source['words'] = [dict(word) for word in SAMPLE_JOINT_GEOMETRY_WORDS] + [
            dict(address=0x600 + 4 * i, value=value | (1 << 8 if i == 1 else 0))
            for i, value in enumerate(CHECKED_TEXTURE_PROFILE)]
        flags = dict(checked_textures=True, advanced_blend=True, sample_transport=True)
        verified = profile_words(source, **flags)
        self.assertEqual(len(verified.discovery), 121)
        self.assertEqual(verified.geometry_version, 5)
        with self.assertRaises(ValueError):
            profile_words(source, checked_textures=True, advanced_blend=True)
        for address in (0x368, 0x398, 0x52c, 0x604):
            with self.subTest(address=address):
                word = next(row for row in source['words'] if row['address'] == address)
                word['value'] ^= 1
                with self.assertRaisesRegex(ValueError, 'exact joint sample profile'):
                    profile_words(source, **flags)
                word['value'] ^= 1
        with self.assertRaisesRegex(ValueError, 'differs from the selected RTL'):
            profile_words(source, **flags, joint_sample_inputs=True)
        two_routes = source['words'][:-4]
        source['words'] = two_routes + [dict(address=0x600 + 4 * i, value=value)
                                       for i, value in enumerate(SAMPLE_INPUT_PROFILE)]
        sampled = profile_words(source, **flags, joint_sample_inputs=True)
        self.assertEqual(sampled.words[:-4], verified.words[:-4])
        self.assertEqual(sampled.geometry_version, 6)
        with self.assertRaisesRegex(ValueError, 'differs from the selected RTL'):
            profile_words(source, **flags, joint_sample_inputs=False)
        source['words'][-3]['value'] ^= 1 << 9
        with self.assertRaisesRegex(ValueError, 'exact joint sample profile'):
            profile_words(source, **flags, joint_sample_inputs=True)

    def test_feedback_trace_binds_command_and_control_extent(self):
        def packet(opcode, record):
            trace = ((1, 0xc4, 9, 0), (1, 0xc8, opcode, 0), (1, 0x11c, 1, 0))
            wire = b'OGGFT001' + struct.pack('<IIIQI', 0, opcode, 9, record, len(trace))
            wire += b''.join(struct.pack('<4I', *action) for action in trace)
            return wire + (bytes(512) if record else b'')

        control = packet(12, 0x2000)
        regs, record, body = feedback_step(control, 0, 12)
        self.assertEqual((regs[0xc4], regs[0xc8], record, len(body)), (9, 12, 0x2000, 128))
        self.assertEqual(feedback_step(packet(15, 0), 0, 15)[1:], (0, None))
        with self.assertRaises(ValueError):
            feedback_step(control, 1, 12)
        with self.assertRaises(ValueError):
            feedback_step(control[:-1], 0, 12)
        changed = bytearray(control)
        struct.pack_into('<I', changed, 40, 10)
        with self.assertRaises(ValueError):
            feedback_step(changed, 0, 12)

    def test_gnz3_address_map_and_padding(self):
        self.assertEqual([address(index) for index in range(16)],
                         list(range(0x180, 0x1b0, 4)) + list(range(TAIL_BASE, 0x550, 4)))
        self.assertEqual(address(16), GEOMETRY_BASE)
        self.assertEqual(address(45), 0x5d4)
        detail = held(self.row)['gnz3']
        self.assertEqual(len(decode(detail)), 46)
        for index, bit in ((20, 0x40000000), (26, 2), (32, 2), (36, 2), (41, 2), (45, 2)):
            wrong = detail.copy()
            wrong[index] |= bit
            with self.assertRaisesRegex(ValueError, 'padding'):
                decode(wrong)
        wrong = detail.copy()
        wrong[21] = 1
        with self.assertRaisesRegex(ValueError, 'admitted plus dropped'):
            decode(wrong)

    def test_held_and_retired_receipts_compare_all_46_words(self):
        value = held(self.row)
        payload = receipt_words(value, 'held', 5, 7, self.row)
        self.assertEqual(len(payload), 220)
        retired = dict(value, phase='retired', ownerReplay=True, retiredStatus=1, retiredIrq=1,
                       retiredIrqAsserted=False, externalDrained=True, resets=1,
                       resetsBetweenRecords=False, independentImagesRequired=True,
                       clockQualified=False, fpsQualified=False, serviceCycles=5000, writeBusBytes=256)
        self.assertEqual(retired_receipt(retired, payload, 5, 7, self.row),
                         b'OGJR0001' + payload + struct.pack('<4I', 1, 1, 0, 1))
        pending = dict(retired, retiredStatus=0x21, externalDrained=False)
        self.assertEqual(retired_receipt(pending, payload, 5, 7, self.row, companion_pending=True),
                         b'OGJR0001' + payload + struct.pack('<4I', 0x21, 1, 0, 0))
        with self.assertRaises(ValueError):
            retired_receipt(pending, payload, 5, 7, self.row)
        with self.assertRaises(ValueError):
            retired_receipt(retired, payload, 5, 7, self.row, companion_pending=True)
        wrong = dict(value, gnz3=value['gnz3'][:45] + [2])
        with self.assertRaisesRegex(ValueError, 'padding'):
            receipt_words(wrong, 'held', 5, 7, self.row)
        changed_detail = retired['gnz3'].copy()
        changed_detail[8] = 1
        changed = dict(retired, gnz3=changed_detail)
        with self.assertRaisesRegex(ValueError, 'changed held GNZ3'):
            retired_receipt(changed, payload, 5, 7, self.row)

    def test_original_instance_divisor_requires_all_five_patch_and_gs_retirements(self):
        row = dict(self.row, instanceDivisor=True)
        value = held(row)
        for word in (8, 16, 21, 33):
            value['gnz3'][word] = 5
        self.assertEqual(len(receipt_words(value, 'held', 5, 7, row)), 220)
        for words in ((8,), (16,), (21, 33)):
            wrong = value['gnz3'].copy()
            for index in words:
                wrong[index] = 4
            with self.assertRaisesRegex(ValueError, 'retire five patches'):
                receipt_words(dict(value, gnz3=wrong), 'held', 5, 7, row)

    def test_tessellation_mode_checks_published_received_and_admitted_primitives(self):
        row = dict(self.row, tessellationPrimitives=20)
        value = held(row)
        value['gnz3'][8] = 1
        for word in (16, 21, 33):
            value['gnz3'][word] = 20
        self.assertEqual(len(receipt_words(value, 'held', 5, 7, row)), 220)
        for words in ((16,), (21, 33), (27, 33)):
            wrong = value['gnz3'].copy()
            for index in words:
                wrong[index] += 1 if index == 27 else -1
            with self.assertRaisesRegex(ValueError, 'expected 20 GS primitives'):
                receipt_words(dict(value, gnz3=wrong), 'held', 5, 7, row)

    def test_tessellation_amplification_checks_gs_publication_before_clipping(self):
        for level, counts in ((8, (64, 96, 128)), (64, (4096, 6144, 8192))):
            for domain, count in enumerate(counts):
                with self.subTest(level=level, domain=domain):
                    self.assertEqual(amplified_primitives(domain, level), count)
                    row = dict(self.row, domain=domain, tessellationPrimitives=1, tessellationClipped=count - 1)
                    value = held(row)
                    for word in (8, 21, 33):
                        value['gnz3'][word] = 1
                    value['gnz3'][16] = count
                    self.assertEqual(len(receipt_words(value, 'held', 5, 7, row)), 220)
                    value['gnz3'][16] -= 1
                    with self.assertRaisesRegex(ValueError, f'expected {count} GS primitives'):
                        receipt_words(value, 'held', 5, 7, row)

    def test_recovery_schedule_and_exact_mode_receipts(self):
        rows = synthetic_rows()
        self.assertEqual([record_mode(index, True) for index in range(15)], list(MODES) * 3)
        self.assertEqual([row['domain'] for row in rows], [domain for domain in range(3) for _ in range(5)])
        for index, row in enumerate(rows):
            mode = record_mode(index, True)
            if mode == 'cancel':
                continue
            line = 0x9000 if mode == 'read-fault' else 0
            value = held(row, mode, line)
            payload = receipt_words(value, 'held', 5, 7, row, mode=mode, read_fault_line=line)
            retired = dict(value, phase='retired', ownerReplay=True, retiredStatus=1, retiredIrq=1,
                           retiredIrqAsserted=False, externalDrained=True, resets=1,
                           resetsBetweenRecords=False, independentImagesRequired=True,
                           clockQualified=False, fpsQualified=False, serviceCycles=5000,
                           writeBusBytes=0 if mode in ('write-fault', 'read-fault') else 256)
            response = retired_receipt(retired, payload, 5, 7, row, mode=mode,
                                       read_fault_line=line)
            self.assertTrue(response.startswith(b'OGJR0001'))
            if mode in ('write-fault', 'read-fault'):
                for key in ('physicalWriteFaults', 'physicalReadFaults', 'physicalReadFaultLine'):
                    wrong = dict(value)
                    wrong[key] ^= 1
                    with self.subTest(record=index, key=key), self.assertRaises(ValueError):
                        receipt_words(wrong, 'held', 5, 7, row, mode=mode, read_fault_line=line)
                wrong_detail = value['gnz3'].copy()
                wrong_detail[2] = 1
                with self.subTest(record=index, word=2), self.assertRaises(ValueError):
                    receipt_words(dict(value, gnz3=wrong_detail), 'held', 5, 7, row,
                                  mode=mode, read_fault_line=line)
            if mode == 'read-fault':
                wrong_detail = value['gnz3'].copy()
                wrong_detail[7] = 1
                with self.assertRaises(ValueError):
                    receipt_words(dict(value, gnz3=wrong_detail), 'held', 5, 7, row,
                                  mode=mode, read_fault_line=line)
            if mode in ('normal', 'normal-healthy'):
                with self.assertRaises(ValueError):
                    retired_receipt(dict(retired, writeBusBytes=0), payload, 5, 7, row, mode=mode)

    def test_cancel_reset_receipts_are_complete_packets(self):
        held_value = dict(phase='held', record=3, commandId=5, legacyStatus=0, status=0x21,
                          irq=1, irqAsserted=False, externalDrained=False, physicalReadLine=0x9000,
                          satp=0x80400011, heldReadCycles=7, resetHeldReadCycles=0, serviceCycles=100)
        ack_value = dict(held_value, phase='ack', status=1, irq=3, irqAsserted=True,
                         externalDrained=True, heldReadCycles=39, resetHeldReadCycles=32,
                         serviceCycles=200)
        retired_value = dict(ack_value, phase='retired', irq=1, irqAsserted=False,
                             serviceCycles=300)
        held_packet = reset_receipt(held_value, 'held', 5, 3, 0x9000, 0x80400011)
        ack_packet = reset_receipt(ack_value, 'ack', 5, 3, 0x9000, 0x80400011, held_value)
        retired_packet = reset_receipt(retired_value, 'retired', 5, 3, 0x9000, 0x80400011, ack_value)
        self.assertEqual([len(packet) for packet in (held_packet, ack_packet, retired_packet)], [36] * 3)
        self.assertEqual([packet[:8] for packet in (held_packet, ack_packet, retired_packet)],
                         [b'OGJCH001', b'OGJCA001', b'OGJCV001'])
        with self.assertRaises(ValueError):
            reset_receipt(dict(ack_value, resetHeldReadCycles=31), 'ack', 5, 3, 0x9000,
                          0x80400011, held_value)
        with self.assertRaises(ValueError):
            reset_receipt(dict(retired_value, status=0x21), 'retired', 5, 3, 0x9000,
                          0x80400011, ack_value)
        pair = GeometryPair(3, 6, 0x80400011, 0x1000, 0x1400, 32, 0xa000, geometry_first=True)
        held_pair = dict(held_value, companionCommandId=6, companionReadLine=0xa000,
                         companionHeldReadCycles=8, companionOnlyResetCycles=0)
        ack_pair = dict(ack_value, companionCommandId=6, companionReadLine=0xa000,
                        companionHeldReadCycles=75, companionOnlyResetCycles=32)
        retired_pair = dict(ack_pair, phase='retired', irq=1, irqAsserted=False, serviceCycles=300)
        self.assertEqual(reset_receipt(held_pair, 'held', 5, 3, 0x9000, pair.satp, pair=pair), held_packet)
        self.assertEqual(reset_receipt(ack_pair, 'ack', 5, 3, 0x9000, pair.satp, held_pair, pair=pair), ack_packet)
        self.assertEqual(reset_receipt(retired_pair, 'retired', 5, 3, 0x9000, pair.satp, ack_pair, pair=pair),
                         retired_packet)
        for change in (dict(companionOnlyResetCycles=31), dict(companionHeldReadCycles=71),
                       dict(companionReadLine=0x9000), dict(companionCommandId=5)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                reset_receipt(dict(ack_pair, **change), 'ack', 5, 3, 0x9000, pair.satp, held_pair, pair=pair)

    def test_geometry_read_line_uses_exact_gga_gng_rx_layout(self):
        row = dict(self.row, domain=1)
        pages = {base: bytearray(b'\xa5' * 4096) for base in
                 (0x10000, 0x11000, 0x12000, 0x13000, 0x14000, 0x15000, 0x16000,
                  0x17000, 0x18000, 0x19000)}

        def put(base, word, value):
            struct.pack_into('<I', pages[base], 4 * word, value)

        for vpn, ppn, table in ((1, 0x10, 0x17000), (2, 0x13, 0x18000), (3, 0x14, 0x19000)):
            put(0x11000, vpn, (table >> 12) << 10 | 1)
            put(table, 0, ppn << 10 | 3)
        put(0x11000, 4, 0x16 << 10 | 1)
        put(0x16000, 0, 0x15 << 10 | 11)
        put(0x10000, 0, 0x474e5108)
        put(0x10000, 36, 1)
        put(0x10000, 37, 0x800000)
        put(0x10000, 40, 1)
        put(0x10000, 41, 1024)
        put(0x10000, 42, 1088)
        for index, value in enumerate((0x47474101, 1088, 1, 1024, 1, 7, row['pass'], row['generation'])):
            put(0x13000, index, value)
        for index, value in enumerate((0, 0, 1, 0, 7, row['pass'], row['generation'], 3)):
            put(0x13000, 16 + index, value)
        put(0x13000, 16 + 12, 0xc00000)
        for index, value in enumerate((0x474e4701, 1024, 1, 7, row['pass'], row['generation'])):
            put(0x14000, index, value)
        put(0x14000, 16, 0x1000040)
        regs = {0x14c: 0x80400011, 0x150: 0x80400011, 0xf4: 0x400000, 0x108: 7}
        with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as directory:
            path = Path(directory) / 'memory'
            sparse(path, pages)
            with SparseMemory(path) as memory:
                self.assertEqual(memory.read(0x11004, 4), struct.pack('<I', 0x5c01))
                self.assertEqual(memory.read(0x11008, 4), struct.pack('<I', 0x6001))
                self.assertEqual(memory.read(0x18000, 4), struct.pack('<I', 0x4c03))
                self.assertEqual(physical(memory, regs[0x14c], 0x800000, 64, 3), 0x13000)
                self.assertEqual(geometry_read_line(memory, regs, row), 0x15040)
                self.assertEqual(physical(memory, regs[0x14c], 0x1000040, 64, 11), 0x15040)
                put(0x16000, 0, 0x15 << 10 | 3)
                sparse(path, pages)
            with SparseMemory(path) as memory:
                with self.assertRaisesRegex(ValueError, 'permissions'):
                    geometry_read_line(memory, regs, row)
                put(0x16000, 0, 0x15 << 10 | 11)
                put(0x13000, 16 + 12, 0x800000)
                sparse(path, pages)
            with SparseMemory(path) as memory:
                with self.assertRaisesRegex(ValueError, 'GNG1|outside'):
                    geometry_read_line(memory, regs, row)

    def test_recovery_capture_magics_and_strict_schedule(self):
        value = profile_words(profile())
        for row in synthetic_rows():
            mode = record_mode(row['record'], True)
            command, regs, writable, fault = capture(packet(value, row, recovery=True),
                                                     value.discovery, 7, row, recovery=True)
            self.assertEqual((command, regs[0x100], writable[0]),
                             (5, 0x474a0200 | (row['domain'] << 1), (0x1000, 0x2000)))
            self.assertEqual(fault, (row['allocation'] + WRITE_FAULT_OFFSET, 0x8000)
                             if mode == 'write-fault' else None)
        with self.assertRaisesRegex(ValueError, 'format'):
            capture(packet(value, synthetic_rows()[1], recovery=True), value.discovery, 7,
                    synthetic_rows()[1])

    def test_synthetic_rows_bind_three_actual_image_allocations(self):
        rows = [{'record': index, 'domain': index, 'pass': 8, 'generation': 9,
                 'allocation': 0x1000 + index * 4096, 'allocationBytes': 4096,
                 'imageOffset': 0, 'imageBytes': 1024} for index in range(3)]
        value = dict(context=7, cpuPreflight=False, records=rows)
        with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as directory:
            path = Path(directory) / 'union.memory'
            sparse(path, {row['allocation']: b'\xa5' * 4096 for row in rows})
            with SparseMemory(path) as memory:
                self.assertEqual(original_records(value, memory), (7, rows))
                wrong = dict(value, records=[dict(row) for row in rows])
                wrong['records'][1]['domain'] = 0
                with self.assertRaisesRegex(ValueError, 'domain'):
                    original_records(wrong, memory)
                wrong = dict(value, records=[dict(row) for row in rows])
                wrong['records'][1]['allocation'] = rows[0]['allocation']
                with self.assertRaisesRegex(ValueError, 'aliased'):
                    original_records(wrong, memory)
                wrong = dict(value, records=[dict(row) for row in rows])
                wrong['records'][2]['allocationBytes'] = 8192
                with self.assertRaisesRegex(ValueError, 'allocation'):
                    original_records(wrong, memory)

    def test_recovery_rows_require_fifteen_domain_grouped_allocations(self):
        rows = synthetic_rows()
        value = dict(context=7, cpuPreflight=False, records=rows)
        with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as directory:
            path = Path(directory) / 'union.memory'
            sparse(path, {row['allocation']: b'\xa5' * 4096 for row in rows})
            with SparseMemory(path) as memory:
                self.assertEqual(original_records(value, memory, recovery=True), (7, rows))
                with self.assertRaises(ValueError):
                    original_records(value, memory)
                wrong = dict(value, records=[dict(row) for row in rows])
                wrong['records'][5]['domain'] = 0
                with self.assertRaisesRegex(ValueError, 'domain'):
                    original_records(wrong, memory, recovery=True)
                wrong = dict(value, records=[dict(row) for row in rows[:-1]])
                with self.assertRaisesRegex(ValueError, 'record set'):
                    original_records(wrong, memory, recovery=True)

    def test_writable_image_and_physical_guard_oracle(self):
        row = {'record': 0, 'domain': 0, 'pass': 8, 'generation': 9, 'allocation': 0x1000,
               'allocationBytes': 4096, 'imageOffset': 64, 'imageBytes': 1024}
        rows = [row]
        with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as directory:
            before, after = (Path(directory) / name for name in ('before.memory', 'after.memory'))
            initial = bytes([0xa5]) * 4096
            changed = bytearray(initial)
            changed[64], changed[1087] = 1, 2
            sparse(before, {0x1000: initial, 0x2000: initial})
            sparse(after, {0x1000: bytes(changed), 0x2000: initial})
            with SparseMemory(before) as old, SparseMemory(after) as new:
                verify_guards(old, new, rows, row, [(0x1000, 0x2000)])
                for offset in (0, 63, 1088, 4095, 4096):
                    image_page, readonly_page = bytearray(changed), bytearray(initial)
                    (image_page if offset < 4096 else readonly_page)[offset & 4095] ^= 1
                    sparse(after, {0x1000: bytes(image_page), 0x2000: bytes(readonly_page)})
                    with SparseMemory(after) as mutated:
                        with self.assertRaisesRegex(ValueError, 'guard|read-only'):
                            verify_guards(old, mutated, rows, row, [(0x1000, 0x2000)])
            foreign = dict(row, record=1, domain=1, allocation=0x2000)
            with self.assertRaisesRegex(ValueError, 'foreign'):
                owned_writable([row, foreign], row, [(0x1000, 0x3000)])

    def test_recovery_image_preservation_is_mode_aware(self):
        row = dict(self.row, allocation=0x1000, allocationBytes=4096, imageOffset=64, imageBytes=1024)
        initial = bytearray(b'\xa5' * 4096)
        changed = initial.copy()
        changed[64] ^= 1
        with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as directory:
            before, after = (Path(directory) / name for name in ('before.memory', 'after.memory'))
            sparse(before, {0x1000: bytes(initial)})
            sparse(after, {0x1000: bytes(changed)})
            with SparseMemory(before) as old, SparseMemory(after) as new:
                for mode in ('normal', 'normal-healthy'):
                    verify_guards(old, new, [row], row, [(0x1000, 0x2000)], mode=mode)
                for mode in ('write-fault', 'read-fault', 'cancel'):
                    fault = (0x1080, 0x8000) if mode == 'write-fault' else None
                    with self.subTest(mode=mode), self.assertRaisesRegex(ValueError, 'image'):
                        verify_guards(old, new, [row], row, [(0x1000, 0x2000)], mode=mode, fault=fault)
                with self.assertRaisesRegex(ValueError, 'first actual frame image line'):
                    verify_guards(old, new, [row], row, [(0x1000, 0x2000)], mode='write-fault',
                                   fault=(0x10c0, 0x8000))

    def test_paired_replay_requires_an_independent_kernel_and_live_geometry(self):
        row = synthetic_rows(RECORDS)[0]
        discovery = profile_words(profile())
        geometry = packet(discovery, row)
        actions = [(2, 0x120, 0x21, 0x3f), (1, 0xc4, 6, 0), (1, 0xc8, 0, 0),
                   (1, 0xcc, 0x800000, 0), (1, 0xd0, 0x801000, 0)]
        actions.extend((1, address, 1, 0) for address in range(0xd4, 0xec, 4))
        actions.extend((1, address, 0, 0) for address in (0xec, 0x114, 0x118, *range(0xf4, 0x114, 4)))
        actions.extend(((1, 0x148, 0, 0), (1, 0x11c, 1, 0)))
        wire = b'OGCAP013' + struct.pack('<2I', 6, len(actions))
        wire += b''.join(struct.pack('<4I', *action) for action in actions) + geometry[8:]
        pages = {address: bytearray(4096) for address in (0x11000, 0x12000, 0x13000, 0x14000)}
        struct.pack_into('<I', pages[0x11000], 8, 0x12 << 10 | 1)
        struct.pack_into('<2I', pages[0x12000], 0, 0x13 << 10 | 11, 0x14 << 10 | 3)
        struct.pack_into('<2I', pages[0x13000], 0, 0x0000a103, 0x30500073)
        struct.pack_into('<I', pages[0x14000], 0, 0x47504301)
        with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as directory:
            path = Path(directory) / 'pair.memory'
            sparse(path, pages)
            with SparseMemory(path) as memory:
                result, pair = paired_capture(wire, discovery.discovery, 7, row, memory)
                self.assertEqual(result[0], 5)
                self.assertEqual(pair.command, 6)
                for mode, magic in (('read-fault', b'OGCAP014'), (VERTEX_READ_FAULT, b'OGCAP015'),
                                    ('cancel', b'OGCAP016'), ('normal-healthy', b'OGCAP013')):
                    body = packet(discovery, row, mode=mode)
                    recovery_wire = magic + wire[8:16 + len(actions) * 16] + body[8:]
                    with self.subTest(mode=mode):
                        self.assertEqual(paired_capture(recovery_wire, discovery.discovery, 7, row, memory,
                                                        mode=mode), (result, pair))
                        if mode != 'normal-healthy':
                            with self.assertRaisesRegex(ValueError, 'paired capture wire'):
                                paired_capture(recovery_wire, discovery.discovery, 7, row, memory)
                struct.pack_into('<I', pages[0x12000], 4, 0x14 << 10 | 7)
            sparse(path, pages)
            with SparseMemory(path) as memory, self.assertRaisesRegex(ValueError, 'permissions'):
                paired_capture(wire, discovery.discovery, 7, row, memory)
        held = dict(record=0, commandId=6, completion=0x8006, legacyStatus=0, irq=3, irqAsserted=True,
                    bytes=0, geometryWriteFirst=0x1000, geometryWriteEnd=0x1400, satp=0x80400011,
                    status=0x23, heldWriteCycles=17, readBusBytes=64)
        self.assertEqual(pair.plan(), struct.pack('<8s2Q', b'OGJPP001', 0x1000, 0x1400))
        self.assertTrue(pair.held_response(held).startswith(b'OGJPH001'))
        for changes in (dict(status=3), dict(heldWriteCycles=16), dict(readBusBytes=0), dict(commandId=5)):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                pair.held_response(dict(held, **changes))
        read_pair = pair.with_read_hold(0x13040, result[2])
        self.assertEqual(read_pair.plan(), struct.pack('<8s3Q', b'OGJPR002', 0x13040, 0x13080, 0x14000))
        with self.assertRaises(ValueError):
            read_pair.held_response(held)
        read_held = {key: value for key, value in held.items() if 'Write' not in key}
        read_held.update(geometryReadFirst=0x13040, geometryReadEnd=0x13080, heldReadCycles=17,
                         companionReadLine=0x14000, companionHeldReadCycles=7)
        self.assertEqual(read_pair.held_response(read_held), pair.held_response(held))
        for changes in (dict(companionReadLine=0x13040), dict(companionHeldReadCycles=0)):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                read_pair.held_response(dict(read_held, **changes))
        fault_pair = pair.with_read_hold(0x13040, result[2], companion_fault=True)
        self.assertEqual(fault_pair.plan(), struct.pack('<8s3Q', b'OGJPF001', 0x13040, 0x13080, 0x14000))
        fault_held = dict(read_held, completion=0x806, companionReadFaults=1)
        self.assertEqual(fault_pair.held_response(fault_held),
                         struct.pack('<8s6IQ', b'OGJPH002', 0, 0x806, 0, 0x23, 3, 1, 0))
        for changes in (dict(completion=0x8006), dict(completion=0x807), dict(companionReadFaults=0),
                        dict(companionReadFaults=2), dict(companionReadFaults=True),
                        dict(companionHeldReadCycles=0), dict(companionReadLine=0x13040)):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                fault_pair.held_response(dict(fault_held, **changes))
        with self.assertRaises(ValueError):
            fault_pair.held_response(dict(read_held, completion=0x806))
        with self.assertRaises(ValueError):
            read_pair.held_response(dict(read_held, companionReadFaults=1))
        for fault in (False, True):
            reverse = pair.with_companion_hold(result[2], companion_fault=fault)
            magic = b'OGJPG002' if fault else b'OGJPG001'
            self.assertEqual(reverse.plan(), struct.pack('<8sQ', magic, 0x14000))
            companion = dict(held, completion=0x806 if fault else 0x8006, status=0x23, geometryRetired=True,
                             companionReadLine=0x14000, companionHeldReadCycles=108, companionReadFaults=int(fault))
            response = reverse.held_response(companion, geometry_hold_cycles=107)
            self.assertTrue(response.startswith(b'OGJPH002' if fault else b'OGJPH001'))
            for changes in (dict(geometryRetired=False), dict(status=3), dict(companionReadLine=0x13040),
                            dict(companionHeldReadCycles=106), dict(companionReadFaults=int(not fault))):
                with self.subTest(fault=fault, changes=changes), self.assertRaises(ValueError):
                    reverse.held_response(dict(companion, **changes), geometry_hold_cycles=107)
            with self.assertRaises(ValueError):
                reverse.held_response(companion)
            reverse.check_retired(dict(record=0, commandId=6, satp=0x80400011, status=1, irq=1,
                                       geometryPending=False))
        for source, selector in (('input-write', 1), ('evaluation-read', 2)):
            with self.subTest(patch_reply=source):
                pair_with_patch = pair.with_companion_hold(result[2], patch_reply=source)
                self.assertTrue(pair_with_patch.geometry_first)
                self.assertEqual(pair_with_patch.plan(), struct.pack('<8sIQ', b'OGJPG003', selector, 0x14000))
                compute_first = pair.with_companion_hold(result[2], patch_reply=source, patch_compute_first=True)
                self.assertFalse(compute_first.geometry_first)
                self.assertEqual(compute_first.plan(), struct.pack('<8sIQ', b'OGJPG003', selector | 16, 0x14000))
                pending_patch = dict(held, status=0x23, geometryPatchSource=source, geometryPatchStatus=0,
                                     companionReadLine=0x14000, companionHeldReadCycles=108,
                                     companionReadFaults=0, heldPatchCycles=109, patchInputSealed=False)
                self.assertTrue(compute_first.held_response(pending_patch).startswith(b'OGJPH001'))
                for changes in (dict(geometryPatchStatus=1), dict(heldPatchCycles=0),
                                dict(geometryPatchSource='control-write'), dict(companionHeldReadCycles=0)):
                    with self.subTest(changes=changes), self.assertRaises(ValueError):
                        compute_first.held_response(dict(pending_patch, **changes))
                if source == 'input-write':
                    with self.assertRaises(ValueError):
                        compute_first.held_response(dict(pending_patch, patchInputSealed=True))
                with self.assertRaises(ValueError):
                    pair.with_companion_hold(result[2], companion_fault=True, patch_reply=source)
        with self.assertRaises(ValueError):
            pair.with_companion_hold(result[2], patch_reply='control-write')
        late = pair.with_companion_hold(result[2], patch_reply='evaluation-read', patch_recovery='reject-during-cancel')
        self.assertEqual(late.plan(), struct.pack('<8sIQ', b'OGJPG003', 14, 0x14000))
        self.assertEqual(patch_failure_mode('evaluation-read', 'reject-during-cancel'), 'patch-cancel')
        self.assertEqual(patch_failure_mode('evaluation-read', 'reject'), 'patch-evaluator-fault')
        with self.assertRaises(ValueError):
            pair.with_companion_hold(result[2], patch_reply='input-write', patch_recovery='reject-during-cancel')
        for line in (0, 0x103f, 0x1080, 0x14000, 1 << 32):
            with self.subTest(line=line), self.assertRaisesRegex(ValueError, 'read-only line'):
                pair.with_read_hold(line, result[2])
        retired = dict(record=0, commandId=6, satp=0x80400011, status=0x21, irq=1, geometryPending=True)
        pair.check_retired(retired)
        with self.assertRaises(ValueError):
            pair.check_retired(dict(retired, geometryPending=False))

    def test_cleanup_requires_one_reset_and_actual_revocations(self):
        value = dict(phase='cleanup', ownerCleanupObserved=True, contextCleanupObserved=True,
                     records=3, batches=4, pteClears=20, shootdowns=5, resetCount=1,
                     ramReplaced=False, imagesPreserved=True, externalDrained=True,
                     sourceQualificationRequired=True, clockQualified=False, fpsQualified=False)
        cleanup_checked(value)
        cleanup_checked(dict(value, records=15), 15)
        with self.assertRaises(ValueError):
            cleanup_checked(dict(value, records=15))
        for key, wrong in (('records', 2), ('resetCount', 2), ('ramReplaced', True),
                           ('pteClears', 0), ('shootdowns', 0)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                cleanup_checked(dict(value, **{key: wrong}))

    def test_gab1_verilator_executor_can_serve_a_nonblend_geometry_draw(self):
        import qualify_native_joint_geometry_live as controller
        from native_joint_geometry_live_oracle import ADVANCED_BLEND_DISCOVERY

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            model = root / 'model'
            model.mkdir()
            executable = model / 'native_product_driver'
            executable.write_bytes(b'executor')
            rtl = root / 'rtl'
            rtl.mkdir()
            driver = root / 'driver.cpp'
            driver.write_text('int main() {}')
            generated = {}
            for name in (f'{controller.PREFIX}.h', f'{controller.PREFIX}.mk', 'model.cpp'):
                (model / name).write_text(name)
                generated[name] = controller.digest(model / name)
            observed = profile()
            observed['words'][2]['value'] = 0x18b67ff | (1 << 15)
            observed['words'][-4:] = [dict(address=0x600 + 4 * i, value=value)
                                      for i, value in enumerate(CHECKED_TEXTURE_PROFILE)]
            observed['words'][-3]['value'] |= 1 << 8
            observed['words'][72:72] = [dict(address=0x4c0 + 4 * i, value=value)
                                        for i, value in enumerate(ADVANCED_BLEND_DISCOVERY)]
            observed['registers'][1]['value'] |= 1 << 18
            profile_path = root / 'profile.json'
            profile_path.write_text(json.dumps(observed))
            generation_path = root / 'generation.json'
            revision = 'a' * 40
            generation = dict(schema=controller.VERILATOR_GENERATION, head=revision, top=controller.TOP,
                rtl=str(rtl), advanced_blend=True, rtl_sha256=controller.tree_hashes(rtl),
                model_sha256=generated, driver_sha256={str(driver): controller.digest(driver)})
            generation_path.write_text(json.dumps(generation))
            (root / 'executor.json').write_text(json.dumps(dict(
                schema=controller.VERILATOR_EXECUTOR, backend='verilator', head=revision,
                executable=str(executable), executable_sha256=controller.digest(executable),
                generation_sha256=controller.digest(generation_path), profile_sha256=controller.digest(profile_path))))
            with (patch.object(controller, 'ROOT', root), patch.object(controller, 'VERILATOR_DRIVER', ('driver.cpp',)),
                  patch.object(controller, 'VERILATOR_INCLUDES', ()), patch.object(controller, 'check_source') as check):
                for required in (False, True):
                    selected, _, has_gab1, has_sample = controller.verilator_qualification(
                        root, rtl, require_advanced_blend=required)
                    self.assertEqual(selected, executable)
                    self.assertTrue(has_gab1)
                    self.assertFalse(has_sample)
                check.assert_called_with(revision)
                with self.assertRaisesRegex(ValueError, 'fragment buffer model'):
                    controller.verilator_qualification(root, rtl, fragment_buffers=True)
                for flag in (True, 1, 'false'):
                    generation_path.write_text(json.dumps(dict(generation, fragment_buffers=flag)))
                    with self.assertRaisesRegex(ValueError, 'fragment buffer model'):
                        controller.verilator_qualification(root, rtl)
                    with self.assertRaisesRegex(ValueError, 'fragment buffer model'):
                        controller.verilator_qualification(root, rtl, fragment_buffers=True)
                generation_path.write_text(json.dumps(generation))
                with self.assertRaisesRegex(ValueError, 'ordered dither model'):
                    controller.verilator_qualification(root, rtl, ordered_dither=True)
                for flag in (True, 1, 'false'):
                    generation_path.write_text(json.dumps(dict(generation, ordered_dither=flag)))
                    with self.assertRaisesRegex(ValueError, 'ordered dither model'):
                        controller.verilator_qualification(root, rtl)
                    with self.assertRaisesRegex(ValueError, 'ordered dither model'):
                        controller.verilator_qualification(root, rtl, ordered_dither=True)
                generation_path.write_text(json.dumps(dict(generation, advanced_blend=False)))
                with self.assertRaisesRegex(ValueError, 'requires a GAB1 GJP5 model'):
                    controller.verilator_qualification(root, rtl, require_advanced_blend=True)

    def test_synthetic_producer_cpu_preflight_leaves_the_fence_pending(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='geometry-producer-', dir=parent) as directory:
            root = Path(directory)
            build = root / 'build'
            subprocess.run([sys.executable, '-B', ROOT / 'scripts/build_native_joint_geometry_live_producer.py',
                            '--build', build], check=True, timeout=180)
            receipt = json.loads((build / 'producer-build.json').read_text())
            self.assertIn('driver/opengpu_private_snapshot.c', receipt['sources'])
            import qualify_native_joint_geometry_live as controller
            identities = {}
            controller.check_producer_build(root, identities, sanitize=False)
            controller.check_inputs(identities)
            self.assertIn(ROOT / 'driver/opengpu_private_snapshot.c', identities)
            session = root / 'session'
            session.mkdir()
            result = subprocess.run([build / 'native-joint-geometry', '--cpu-preflight', session],
                                    check=True, capture_output=True, text=True, timeout=30)
            self.assertIn('DUT=false', result.stdout)
            self.assertIn('fence=pending', result.stdout)
            value = json.loads((session / 'original-inputs.json').read_text())
            with SparseMemory(session / 'union.memory') as memory:
                context, rows = original_records(value, memory, preflight=True)
                expected = profile_words(profile())
                command, regs, _, _ = capture((session / 'record-0.capture').read_bytes(),
                                              expected.discovery, context, rows[0])
                self.assertTrue(0 < command < 256)
                read_line = geometry_read_line(memory, regs, rows[0])
                self.assertTrue(read_line and not read_line & 63)
            for name in ('record-1.capture', 'record-2.capture', 'record-0.held.json',
                         'record-0.retire', 'record-0.retired.json', 'cleanup.begin', 'cleanup.json'):
                self.assertFalse((session / name).exists(), name)
            optional = root / 'optional-session'
            optional.mkdir()
            unused_profile = root / 'unused-profile.bin'
            unused_profile.write_bytes(b'not a DUT profile')
            result = subprocess.run([build / 'native-joint-geometry', unused_profile, optional,
                                     '--cpu-preflight'], check=True, capture_output=True, text=True,
                                    timeout=30)
            self.assertIn('DUT=false; fence=pending', result.stdout)
            recovery_session = root / 'recovery-session'
            recovery_session.mkdir()
            result = subprocess.run([build / 'native-joint-geometry', unused_profile, recovery_session,
                                     '--cpu-preflight', '--recovery'], check=True, capture_output=True,
                                    text=True, timeout=30)
            value = json.loads((recovery_session / 'original-inputs.json').read_text())
            with SparseMemory(recovery_session / 'union.memory') as memory:
                context, rows = original_records(value, memory, preflight=True, recovery=True)
                self.assertEqual(len(rows), 15)
                self.assertEqual([row['domain'] for row in rows], [0] * 5 + [1] * 5 + [2] * 5)
                command, _, _, _ = capture((recovery_session / 'record-0.capture').read_bytes(),
                                           expected.discovery, context, rows[0], recovery=True)
                self.assertTrue(0 < command < 256)
            for name in ('record-1.capture', 'record-3.capture', 'record-0.held.json',
                         'record-0.reset.plan', 'cleanup.begin', 'cleanup.json'):
                self.assertFalse((recovery_session / name).exists(), name)

    def test_compressed_format_set_selects_matrix_sources_for_the_original_draw(self):
        import qualify_native_joint_geometry_live as controller

        for format_set in (None, 0, COMPRESSED_FORMAT_SET_COUNT - 1):
            with self.subTest(format_set=format_set):
                command = controller.docker_command(
                    Path('/joint-out'), 'geometry-compressed-formats', 30,
                    mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=1,
                    compressed_textures=True, compressed_format_set=format_set,
                )
                self.assertIn('--geometry-compressed-textures', command[-1])
                self.assertTrue(command[-1].endswith('--ordinary-compressed-textures-1'))
                format_variables = [arg for arg in command if arg.startswith('OPENGPU_TEST_COMPRESSED_FORMAT_SET=')]
                if format_set is None:
                    self.assertNotIn('--geometry-compressed-format-matrix', command[-1])
                    self.assertEqual(format_variables, [])
                else:
                    self.assertIn('--geometry-compressed-format-matrix', command[-1])
                    self.assertEqual(format_variables, [f'OPENGPU_TEST_COMPRESSED_FORMAT_SET={format_set}'])

    def test_stage_precision_recovery_preserves_the_original_draw_recipe(self):
        import qualify_native_joint_geometry_live as controller
        for recovery in (False, True):
            command = controller.docker_command(
                Path('/joint-out'), 'geometry-precision', 30, mesa_root=Path('/gpu'), pixel_mask=True,
                ordinary_domain=0, buffer_textures=True, stage_precision=True, precision_recovery=recovery)
            self.assertIn('--geometry-buffer-textures --geometry-stage-precision', command[-1])
            self.assertTrue(command[-1].endswith('--ordinary-buffer-textures-0'))
            self.assertEqual('OPENGPU_TEST_PRECISION_READ_FAULT_RECOVERY=1' in command, recovery)
            self.assertNotIn('OPENGPU_TEST_COMPRESSED_READ_FAULT_RECOVERY=1', command)

    def test_cancel_held_read_requires_a_live_fragment_recovery_command(self):
        import qualify_native_joint_geometry_live as controller
        args = ['geometry-live', '--executor-build', str(ROOT), '--dut-dir', str(ROOT), '--cancel-held-read']
        for recipe, flag in ((['--ordinary-stage-precision-recovery', 'isoline'], 'precision_recovery'),
                             (['--ordinary-volume-offset-recovery', 'isoline'], 'volume_recovery'),
                             (['--ordinary-compressed-textures', 'isoline', '--compressed-read-fault-recovery'],
                              'compressed_recovery')):
            with (self.subTest(recipe=recipe), patch.object(sys, 'argv', args + ['--verilator'] + recipe),
                  patch('builtins.print'), patch.object(controller, 'run') as run):
                controller.main()
                self.assertTrue(run.call_args.kwargs['cancel_held_read'])
                self.assertTrue(run.call_args.kwargs[flag])
                command = controller.docker_command(Path('/joint-out'), 'cancel', 30, mesa_root=Path('/gpu'),
                    ordinary_domain=0, pixel_mask=True, cancel_held_read=True, **{flag: True})
                self.assertIn('OPENGPU_TEST_CANCEL_HELD_READ=1', command)
        for recipe in (['--verilator', '--ordinary-stage-precision', 'isoline'],
                       ['--ordinary-stage-precision-recovery', 'isoline']):
            with (self.subTest(invalid=recipe), patch.object(sys, 'argv', args + recipe),
                  patch('sys.stderr'), self.assertRaises(SystemExit)):
                controller.main()

    def test_volume_recovery_selects_the_same_projected_offset_program(self):
        import qualify_native_joint_geometry_live as controller
        for recovery in (False, True):
            command = controller.docker_command(
                Path('/joint-out'), 'geometry-volume-offset', 30, mesa_root=Path('/gpu'), pixel_mask=True,
                ordinary_domain=0, volume_textures='offset', volume_recovery=recovery)
            self.assertIn('--geometry-volume-offsets', command[-1])
            self.assertTrue(command[-1].endswith('--ordinary-volume-textures-0'))
            self.assertEqual('OPENGPU_TEST_VOLUME_READ_FAULT_RECOVERY=1' in command, recovery)
            self.assertNotIn('OPENGPU_TEST_COMPRESSED_READ_FAULT_RECOVERY=1', command)
            self.assertNotIn('OPENGPU_TEST_PRECISION_READ_FAULT_RECOVERY=1', command)

    def test_controller_recipe_is_synthetic_and_has_no_mesa_mounts(self):
        import qualify_native_joint_geometry_live as controller
        command = controller.docker_command(Path('/joint-out'), 'geometry-test', 30)
        self.assertEqual(command[0], 'docker')
        self.assertEqual(command.count('--name'), 1)
        self.assertEqual(command.count('-v'), 2)
        self.assertIn('--memory=768m', command)
        self.assertFalse(any(key.startswith('OPENGPU_MESA_') for key in command))
        self.assertIn('build_native_joint_geometry_live_producer.py --sanitize', command[-1])
        self.assertIn('exec /joint-out/build/native-joint-geometry /joint-out/profile.bin /joint-out/session',
                      command[-1])
        self.assertFalse(command[-1].endswith('--recovery'))
        recovery = controller.docker_command(Path('/joint-out'), 'geometry-recovery-test', 30, True)
        self.assertTrue(recovery[-1].endswith('--recovery'))
        self.assertEqual(recovery[-1].count('--recovery'), 1)

        original = controller.docker_command(Path('/joint-out'), 'geometry-mesa-test', 30, mesa_root=Path('/gpu'))
        self.assertEqual(original.count('-v'), 5)
        self.assertIn('--memory=6144m', original)
        self.assertIn('--memory-swap=6144m', original)
        self.assertIn('OPENGPU_MESA_DIR=/gpu/depends/mesa', original)
        self.assertIn('test_native_five.py --joint-geometry-producer --sanitize', original[-1])
        self.assertFalse(original[-1].endswith('--recovery'))
        blended = controller.docker_command(Path('/joint-out'), 'geometry-indexed-blend', 30,
                                             mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=1,
                                             indexed_blend=True, producer_memory_mib=4096)
        self.assertIn('--memory=4096m', blended)
        self.assertIn('--memory-swap=4096m', blended)
        self.assertIn('--geometry-indexed-blend', blended[-1])
        self.assertTrue(blended[-1].endswith('--ordinary-indexed-blend-1'))
        self.assertNotIn('OPENGPU_TEST_JOINT_SIGNED_MRT=1', blended)
        signed = controller.docker_command(Path('/joint-out'), 'geometry-signed-blend', 30,
                                           mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=0,
                                           indexed_blend='signed')
        self.assertIn('OPENGPU_TEST_JOINT_SIGNED_MRT=1', signed)
        self.assertIn('--geometry-indexed-blend signed', signed[-1])
        self.assertTrue(signed[-1].endswith('--ordinary-indexed-blend-0'))
        advanced = controller.docker_command(Path('/joint-out'), 'geometry-advanced-blend', 30,
                                             mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=2,
                                             advanced_blend='hsl_luminosity', advanced_srgb=True)
        self.assertIn('OPENGPU_TEST_ADVANCED_BLEND_EQUATION=14', advanced)
        self.assertIn('OPENGPU_TEST_ADVANCED_BLEND_SRGB=1', advanced)
        self.assertIn('--geometry-advanced-blend hsl_luminosity', advanced[-1])
        self.assertTrue(advanced[-1].endswith('--ordinary-advanced-blend-2'))
        buffers = controller.docker_command(Path('/joint-out'), 'geometry-buffer-textures', 30,
                                            mesa_root=Path('/gpu'), pixel_mask=True, buffer_textures=True)
        self.assertIn('--geometry-buffer-textures', buffers[-1])
        self.assertTrue(buffers[-1].endswith('--buffer-textures'))
        gather = controller.docker_command(Path('/joint-out'), 'geometry-gather-textures', 30,
                                           mesa_root=Path('/gpu'), pixel_mask=True, gather_textures=True)
        self.assertIn('--geometry-gather-textures', gather[-1])
        self.assertTrue(gather[-1].endswith('--gather-textures'))
        projective = controller.docker_command(Path('/joint-out'), 'geometry-projective-textures', 30,
                                              mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=1,
                                              gather_textures=True, projective_textures=True)
        self.assertIn('--geometry-projective-textures', projective[-1])
        self.assertNotIn('--geometry-gather-textures', projective[-1])
        self.assertTrue(projective[-1].endswith('--ordinary-gather-textures-1'))
        offset = controller.docker_command(Path('/joint-out'), 'geometry-volume-offsets', 30,
                                          mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=0,
                                          volume_textures='offset')
        self.assertIn('--geometry-volume-offsets', offset[-1])
        self.assertTrue(offset[-1].endswith('--ordinary-volume-textures-0'))
        gradient = controller.docker_command(Path('/joint-out'), 'geometry-volume-gradients', 30,
                                            mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=0,
                                            volume_textures='gradient')
        self.assertIn('--geometry-volume-gradients', gradient[-1])
        self.assertTrue(gradient[-1].endswith('--ordinary-volume-textures-0'))
        layered = controller.docker_command(Path('/joint-out'), 'geometry-layered-textures', 30,
                                             mesa_root=Path('/gpu'), pixel_mask=True, layered_textures=True)
        self.assertIn('--geometry-layered-textures', layered[-1])
        self.assertTrue(layered[-1].endswith('--layered-textures'))
        multisample = controller.docker_command(Path('/joint-out'), 'geometry-multisample-textures', 30,
                                                mesa_root=Path('/gpu'), pixel_mask=True, multisample_textures=True)
        self.assertIn('--geometry-multisample-textures', multisample[-1])
        self.assertTrue(multisample[-1].endswith('--multisample-textures'))
        border = controller.docker_command(Path('/joint-out'), 'geometry-border-textures', 30,
                                           mesa_root=Path('/gpu'), pixel_mask=True, border_textures=True)
        self.assertIn('--geometry-border-textures', border[-1])
        self.assertTrue(border[-1].endswith('--border-textures'))
        samplers = controller.docker_command(Path('/joint-out'), 'geometry-sampler-arrays', 30,
                                             mesa_root=Path('/gpu'), pixel_mask=True, sampler_arrays=True)
        self.assertIn('--geometry-sampler-arrays', samplers[-1])
        self.assertTrue(samplers[-1].endswith('--sampler-arrays'))
        for option, settings in (
            ('sampler-arrays', {'sampler_arrays': True}), ('buffer-textures', {'buffer_textures': True}),
            ('multisample-textures', {'multisample_textures': True}),
            ('layered-textures', {'layered_textures': True}),
            ('gather-textures', {'gather_textures': True}), ('border-textures', {'border_textures': True}),
            ('volume-textures', {'volume_textures': True}),
            ('projective-shadow-textures', {'projective_shadow_textures': True}),
        ):
            ordinary = controller.docker_command(Path('/joint-out'), f'geometry-ordinary-{option}', 30,
                                                 mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=1, **settings)
            self.assertIn(f'--geometry-{option}', ordinary[-1])
            self.assertTrue(ordinary[-1].endswith(f'--ordinary-{option}-1'))
        combined = controller.docker_command(Path('/joint-out'), 'geometry-array-attributes', 30,
                                             mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=1,
                                             sampler_arrays=True, attribute_capacity=True)
        self.assertIn('--geometry-sampler-arrays', combined[-1])
        self.assertIn('--geometry-attribute-capacity', combined[-1])
        self.assertTrue(combined[-1].endswith('--ordinary-sampler-array-attributes-1'))
        linked = controller.docker_command(Path('/joint-out'), 'geometry-linked-capacity', 30,
                                            mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=1,
                                            sampler_arrays=True, attribute_capacity=True, varying_capacity=True)
        self.assertIn('--geometry-varying-capacity', linked[-1])
        self.assertNotIn('--geometry-sampler-arrays', linked[-1])
        self.assertTrue(linked[-1].endswith('--ordinary-varying-capacity'))
        cancelling = controller.docker_command(Path('/joint-out'), 'geometry-mesa-reset', 30,
                                               mesa_root=Path('/gpu'), uniform_recovery=True)
        self.assertTrue(cancelling[-1].endswith('--uniform-recovery'))
        for stage, option in (('vs', '--vertex-uniform-recovery'), ('fs', '--fragment-uniform-recovery')):
            command = controller.docker_command(Path('/joint-out'), 'geometry-mesa-recovery', 30,
                                                mesa_root=Path('/gpu'), uniform_recovery=True, uniform_stage=stage)
            self.assertTrue(command[-1].endswith(option))
        mutation = controller.docker_command(Path('/joint-out'), 'geometry-mesa-mutation', 30,
                                             mesa_root=Path('/gpu'), vertex_mutation=True)
        self.assertIn('--geometry-vertex-mutation', mutation[-1])
        self.assertTrue(mutation[-1].endswith('--vertex-mutation'))
        wide = controller.docker_command(Path('/joint-out'), 'geometry-attributes', 30,
                                         mesa_root=Path('/gpu'), gjp4_profile=True, attribute_capacity=True)
        self.assertIn('--geometry-attribute-capacity', wide[-1])
        self.assertTrue(wide[-1].endswith('--attribute-capacity --gjp4-profile'))
        for recipe in ('full', 'mixed'):
            patch = controller.docker_command(Path('/joint-out'), f'geometry-mesa-{recipe}-patch', 30,
                                              mesa_root=Path('/gpu'), patch_recipe=recipe)
            self.assertIn(f'--geometry-{recipe}-patch', patch[-1])
            self.assertTrue(patch[-1].endswith(f'--{recipe}-patch'))
            gjp3 = controller.docker_command(Path('/joint-out'), 'geometry-mesa-gjp3', 30,
                                             mesa_root=Path('/gpu'), patch_recipe=recipe, gjp3_profile=True)
            self.assertIn(f'--geometry-{recipe}-patch', gjp3[-1])
            self.assertTrue(gjp3[-1].endswith(f'--{recipe}-patch --gjp3-profile'))
            gjp4 = controller.docker_command(Path('/joint-out'), 'geometry-mesa-gjp4', 30, mesa_root=Path('/gpu'),
                                             patch_recipe=recipe, paired=True, gjp4_profile=True)
            self.assertIn(f'--geometry-{recipe}-patch', gjp4[-1])
            self.assertNotIn('--geometry-pixel-mask', gjp4[-1])
            self.assertTrue(gjp4[-1].endswith(f'--paired-{recipe}-patch --gjp4-profile'))
        for domain in range(RECORDS):
            draw = controller.docker_command(Path('/joint-out'), 'geometry-draw', 30,
                mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=domain)
            self.assertIn('--geometry-pixel-mask', draw[-1])
            self.assertTrue(draw[-1].endswith(f'--ordinary-draw-{domain}'))
            for recipe in ('full', 'mixed'):
                patch_draw = controller.docker_command(Path('/joint-out'), 'geometry-draw-patch', 30,
                    mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=domain, gjp4_profile=True,
                    patch_recipe=recipe, patch_endpoints=True)
                self.assertIn(f'--geometry-{recipe}-patch --geometry-patch-endpoints --geometry-pixel-mask',
                              patch_draw[-1])
                self.assertTrue(patch_draw[-1].endswith(f'--ordinary-{recipe}-patch-{domain} --gjp4-profile'))
                self.assertNotIn(f' --{recipe}-patch-endpoints ', patch_draw[-1])
                wide_patch = controller.docker_command(Path('/joint-out'), 'geometry-draw-wide-patch', 30,
                    mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=domain, gjp4_profile=True,
                    patch_recipe=recipe, patch_endpoints=True, attribute_capacity=True)
                self.assertIn('--geometry-pixel-mask --geometry-attribute-capacity', wide_patch[-1])
                self.assertTrue(wide_patch[-1].endswith(
                    f'--ordinary-{recipe}-patch-attributes-{domain} --gjp4-profile'))
                odd_patch = controller.docker_command(Path('/joint-out'), 'geometry-draw-odd-patch', 30,
                    mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=domain, gjp4_profile=True,
                    patch_recipe=recipe, patch_endpoints=True, attribute_capacity=True,
                    tessellation_mode='fractional-odd')
                self.assertIn('--geometry-tessellation-mode fractional-odd', odd_patch[-1])
                self.assertTrue(odd_patch[-1].endswith(
                    f'--ordinary-{recipe}-patch-attributes-{domain} --gjp4-profile'))
            wide_draw = controller.docker_command(Path('/joint-out'), 'geometry-draw-attributes', 30,
                mesa_root=Path('/gpu'), pixel_mask=True, ordinary_domain=domain, gjp4_profile=True,
                attribute_capacity=True)
            self.assertIn('--geometry-pixel-mask --geometry-attribute-capacity', wide_draw[-1])
            self.assertTrue(wide_draw[-1].endswith(f'--ordinary-attribute-capacity-{domain} --gjp4-profile'))
            feedback = controller.docker_command(Path('/joint-out'), 'geometry-feedback', 30, mesa_root=Path('/gpu'),
                pixel_mask=True, gjp4_profile=True, ordinary_domain=domain, feedback_capture=True)
            self.assertIn('--geometry-feedback', feedback[-1])
            self.assertTrue(feedback[-1].endswith(f'--feedback-live-{domain} --gjp4-profile'))
            append = controller.docker_command(Path('/joint-out'), 'geometry-append', 30, mesa_root=Path('/gpu'),
                pixel_mask=True, gjp4_profile=True, ordinary_domain=domain, feedback_capture=True, feedback_append=True)
            self.assertIn('--geometry-feedback', append[-1])
            self.assertIn('--geometry-pixel-mask', append[-1])
            self.assertTrue(append[-1].endswith(f'--feedback-append-{domain} --gjp4-profile'))
        recipe = [mesa_case(n, True) for n in range(UNIFORM_RECOVERY_RECORDS)]
        for offset in range(0, UNIFORM_RECOVERY_RECORDS, 9):
            self.assertEqual(recipe[offset:offset + 9:2],
                             [('normal', None)] + [('normal-healthy', None)] * 4)
            self.assertEqual(recipe[offset + 1:offset + 9:2],
                             [('read-fault', 'default'), ('cancel', 'default'), ('read-fault', 'ubo'), ('cancel', 'ubo')])

    def test_controller_selects_each_original_shader_read_hold(self):
        import qualify_native_joint_geometry_live as controller

        for stage in ('vs', 'tcs', 'tes', 'gs', 'fs'):
            args = ['geometry-live', '--executor-build', str(ROOT), '--dut-dir', str(ROOT), '--gjp4-profile',
                    '--original-full-patch', '--with-companion', '--companion-read-stage', stage]
            with (self.subTest(stage=stage), patch.object(sys, 'argv', args),
                  patch('builtins.print'), patch.object(controller, 'run') as run):
                controller.main()
                run.assert_called_once()
                self.assertTrue(run.call_args.kwargs['paired'])
                self.assertEqual(run.call_args.kwargs['companion_read_stage'], stage)

    def test_controller_fault_requires_a_paired_read_hold(self):
        import qualify_native_joint_geometry_live as controller

        args = ['geometry-live', '--executor-build', str(ROOT), '--dut-dir', str(ROOT), '--gjp4-profile',
                '--original-full-patch', '--with-companion', '--companion-read-fault']
        with patch.object(sys, 'argv', args), patch('sys.stderr'), self.assertRaises(SystemExit) as stopped:
            controller.main()
        self.assertEqual(stopped.exception.code, 2)
        with (patch.object(sys, 'argv', args + ['--companion-read-stage', 'vs']),
              patch('builtins.print'), patch.object(controller, 'run') as run):
            controller.main()
            run.assert_called_once()
            self.assertIs(run.call_args.kwargs['companion_read_fault'], True)
        with (patch.object(sys, 'argv', args + ['--hold-companion-read']),
              patch('builtins.print'), patch.object(controller, 'run') as run):
            controller.main()
            self.assertTrue(run.call_args.kwargs['hold_companion_read'])
            self.assertTrue(run.call_args.kwargs['companion_read_fault'])
        with (patch.object(sys, 'argv', args + ['--hold-companion-read', '--companion-read-stage', 'vs']),
              patch('sys.stderr'), self.assertRaises(SystemExit)):
            controller.main()
        command = controller.docker_command(Path('/joint-out'), 'hold-companion', 30, mesa_root=Path('/gpu'),
            patch_recipe='full', paired=True, gjp4_profile=True, hold_companion_read=True)
        self.assertTrue(command[-1].endswith('--paired-full-patch --gjp4-profile --hold-companion-read'))

    def test_controller_pairs_full_layout_recovery_with_healthy_compute_only(self):
        import qualify_native_joint_geometry_live as controller

        args = ['geometry-live', '--executor-build', str(ROOT), '--dut-dir', str(ROOT), '--gjp4-profile',
                '--original-full-patch', '--with-companion', '--paired-recovery']
        required = ['--patch-endpoints', '--hold-companion-read']
        with (patch.object(sys, 'argv', args + required), patch('builtins.print'),
              patch.object(controller, 'run') as run):
            controller.main()
            self.assertTrue(run.call_args.kwargs['paired_recovery'])
        for options in ([], required[:1], required + ['--companion-read-fault']):
            with self.subTest(options=options), patch.object(sys, 'argv', args + options), patch('sys.stderr'):
                with self.assertRaises(SystemExit):
                    controller.main()
        command = controller.docker_command(Path('/joint-out'), 'paired-recovery', 30, mesa_root=Path('/gpu'),
            patch_recipe='full', patch_endpoints=True, paired=True, gjp4_profile=True, hold_companion_read=True,
            paired_recovery=True)
        self.assertTrue(command[-1].endswith(
            '--paired-full-patch-endpoints --gjp4-profile --hold-companion-read --paired-recovery'))

    def test_controller_holds_only_a_patch_reply_from_an_original_paired_endpoint_draw(self):
        import qualify_native_joint_geometry_live as controller

        args = ['geometry-live', '--executor-build', str(ROOT), '--dut-dir', str(ROOT), '--gjp4-profile',
                '--original-full-patch', '--with-companion', '--hold-patch-reply', 'input-write']
        required = ['--patch-endpoints', '--hold-companion-read']
        with (patch.object(sys, 'argv', args + required), patch('builtins.print'),
              patch.object(controller, 'run') as run):
            controller.main()
            self.assertEqual(run.call_args.kwargs['hold_patch_reply'], 'input-write')
        with (patch.object(sys, 'argv', args + required + ['--patch-reply-recovery', 'cancel']),
              patch('builtins.print'), patch.object(controller, 'run') as run):
            controller.main()
            self.assertEqual(run.call_args.kwargs['patch_reply_recovery'], 'cancel')
        for options in (required[:1], required[1:], required + ['--companion-read-fault'],
                        required + ['--paired-recovery'], required + ['--patch-reply-recovery', 'reject-during-cancel']):
            with self.subTest(options=options), patch.object(sys, 'argv', args + options), patch('sys.stderr'):
                with self.assertRaises(SystemExit):
                    controller.main()

    def test_uniform_rebind_selects_the_original_gjp4_namespace(self):
        import qualify_native_joint_geometry_live as controller
        from test_native_five import write_geometry_sources

        args = ['geometry-live', '--executor-build', str(ROOT), '--dut-dir', str(ROOT),
                '--original-uniform-rebind']
        with patch.object(sys, 'argv', args), patch('sys.stderr'), self.assertRaises(SystemExit):
            controller.main()
        with (patch.object(sys, 'argv', args + ['--gjp4-profile', '--full-capacity']),
              patch('builtins.print'), patch.object(controller, 'run') as run):
            controller.main()
            run.assert_called_once()
            self.assertTrue(run.call_args.kwargs['mesa'])
            self.assertTrue(run.call_args.kwargs['uniform_rebind'])
            self.assertTrue(run.call_args.kwargs['full_capacity'])
        command = controller.docker_command(Path('/joint-out'), 'rebind', 30,
            mesa_root=Path('/gpu'), gjp4_profile=True, uniform_rebind=True)
        self.assertIn('--geometry-uniform-rebind', command[-1])
        self.assertTrue(command[-1].endswith('--uniform-rebind --gjp4-profile'))
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=parent) as directory:
            sources = Path(directory)
            write_geometry_sources(sources, uniform_rebind=True)
            for domain in range(3):
                bindings = set(map(int, re.findall(r'binding=(\d+)', (sources / f'domain-{domain}.geom').read_text())))
                self.assertEqual(bindings, set(range(48, 60) if domain == 2 else range(36, 48)))

    def test_patch_endpoints_select_the_original_gjp4_recipe(self):
        import qualify_native_joint_geometry_live as controller

        args = ['geometry-live', '--executor-build', str(ROOT), '--dut-dir', str(ROOT), '--patch-endpoints',
                '--original-mixed-patch']
        with patch.object(sys, 'argv', args), patch('sys.stderr'), self.assertRaises(SystemExit):
            controller.main()
        with (patch.object(sys, 'argv', args + ['--gjp4-profile', '--full-capacity']),
              patch('builtins.print'), patch.object(controller, 'run') as run):
            controller.main()
            run.assert_called_once()
            self.assertEqual(run.call_args.kwargs['patch_recipe'], 'mixed')
            self.assertTrue(run.call_args.kwargs['patch_endpoints'])
            self.assertTrue(run.call_args.kwargs['full_capacity'])
        command = controller.docker_command(Path('/joint-out'), 'endpoints', 30,
            mesa_root=Path('/gpu'), patch_recipe='mixed', gjp4_profile=True, patch_endpoints=True)
        self.assertIn('--geometry-mixed-patch --geometry-patch-endpoints', command[-1])
        self.assertTrue(command[-1].endswith('--mixed-patch-endpoints --gjp4-profile'))
        with (patch.object(sys, 'argv', args + ['--gjp4-profile', '--full-capacity', '--with-companion',
                                               '--companion-read-stage', 'tes']),
              patch('builtins.print'), patch.object(controller, 'run') as run):
            controller.main()
            self.assertTrue(run.call_args.kwargs['patch_endpoints'])
            self.assertTrue(run.call_args.kwargs['paired'])
            self.assertEqual(run.call_args.kwargs['companion_read_stage'], 'tes')
        command = controller.docker_command(Path('/joint-out'), 'paired-endpoints', 30,
            mesa_root=Path('/gpu'), patch_recipe='mixed', gjp4_profile=True, patch_endpoints=True, paired=True)
        self.assertTrue(command[-1].endswith('--paired-mixed-patch-endpoints --gjp4-profile'))

    def test_cross_context_recipe_binds_alternating_original_draws(self):
        import qualify_native_joint_geometry_live as controller

        for layout in ('full', 'mixed'):
            args = ['geometry-live', '--executor-build', str(ROOT), '--dut-dir', str(ROOT), '--gjp4-profile',
                    '--full-capacity', f'--original-{layout}-patch', '--patch-endpoints', '--cross-context']
            with (patch.object(sys, 'argv', args), patch('builtins.print'), patch.object(controller, 'run') as run):
                controller.main()
                self.assertEqual(run.call_args.kwargs['patch_recipe'], layout)
                self.assertTrue(run.call_args.kwargs['cross_context'])
                self.assertFalse(run.call_args.kwargs['paired'])
            with (patch.object(sys, 'argv', args + ['--with-companion']), patch('sys.stderr'),
                  self.assertRaises(SystemExit)):
                controller.main()
            command = controller.docker_command(Path('/joint-out'), 'context-switch', 30, mesa_root=Path('/gpu'),
                patch_recipe=layout, gjp4_profile=True, patch_endpoints=True, cross_context=True)
            self.assertIn(f'--geometry-{layout}-patch --geometry-patch-endpoints', command[-1])
            self.assertTrue(command[-1].endswith(f'--cross-context-{layout}-patch-endpoints --gjp4-profile'))

        rows, pages = [], {}
        for index in range(CONTEXT_SWITCH_RECORDS):
            images = [dict(allocation=(4 * index + i + 1) * 4096, allocationBytes=4096,
                           imageOffset=64, imageBytes=768) for i in range(4)]
            pages.update({image['allocation']: b'\xa5' * 4096 for image in images})
            rows.append(dict(record=index, domain=index // 6, context=7 + index % 2,
                             images=images, **{'pass': 11 + index, 'generation': 41 + index}))
        scenario = dict(context=7, alternateContext=8, cpuPreflight=False, galliumInputs=True, records=rows)
        with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as directory:
            path = Path(directory) / 'before'
            sparse(path, pages)
            with SparseMemory(path) as original:
                options = dict(patch_recipe='mixed', patch_endpoints=True, cross_context=True)
                _, records = mesa_records(scenario, original, **options)
                expected = ['normal', 'normal', 'cancel', 'read-fault', 'normal-healthy', 'normal-healthy']
                self.assertEqual([mesa_case(i, False, cross_context=True)[0] for i in range(len(records))],
                                 expected * RECORDS)
                self.assertEqual([row['patchEndpoint'] for row in records],
                                 ['high', 'low', 'mutation', 'low', 'mutation', 'low'] * RECORDS)
                rows[3]['context'] = 7
                with self.assertRaisesRegex(ValueError, 'invalid context'):
                    mesa_records(scenario, original, **options)
                with self.assertRaisesRegex(ValueError, 'context IDs must be distinct'):
                    mesa_records(dict(scenario, alternateContext=7), original, **options)

    def test_cross_context_read_alias_requires_distinct_stable_roots(self):
        roots = {}

        def satp(asid, page):
            return 0x80000000 | asid << 22 | page

        def observe(context, root, va, physical, instruction=None):
            observe_context_mapping(roots, context, {0x14c: root, 0x150: root if instruction is None else instruction},
                                    va, physical)

        first, second = satp(1, 0x100), satp(2, 0x101)
        observe(7, first, 0x4040, 0x1040)
        for alias in (satp(1, 0x101), satp(2, 0x100)):
            with self.assertRaisesRegex(ValueError, 'share a Sv32 root or ASID'):
                observe(8, alias, 0x4040, 0x2040)
        with self.assertRaisesRegex(ValueError, 'matching enabled Sv32 roots'):
            observe(8, second, 0x4040, 0x2040, instruction=first)
        for va, physical in ((0x4080, 0x2040), (0x4040, 0x1040)):
            with self.assertRaisesRegex(ValueError, 'same TES default read VA to distinct physical lines'):
                observe(8, second, va, physical)
        observe(8, second, 0x4040, 0x2040)
        observe(7, first, 0x8040, 0x3040)
        with self.assertRaisesRegex(ValueError, 'changed its Sv32 root or ASID on reuse'):
            observe(7, second, 0x8040, 0x3040)

    def test_uniform_graph_checks_private_endpoints_and_rebound_sharing(self):
        identity = (7, 11, 41)
        roots, values = [], {}
        block_base = 0x200000
        default_base = 0x400000
        slots = range(23, 11, -1)
        mapping = [sum(slot << (5 * index) for index, slot in enumerate(group))
                   for group in (slots[:6], slots[6:])]
        for index, (version, stage, bindings) in enumerate(zip((1, 3, 3, 2, 1), STAGES, BINDINGS)):
            root = 0x10000 + index * 0x1000
            table, default = root + 64, root + 25 * 64
            roots.append(root)
            values[root] = (0x47555200 + version, 64, version, *identity, stage, 0xfff,
                            *mapping, table, default, 0, default, 1, 0)

            def put(address, slot, base, words):
                end = base + len(words) * 4
                values[address] = (0x47554200 + version, 64, version, *identity, slot, 1 << stage,
                                   base, end, 0, base, end, 0, 1, 0)
                values[base] = words

            put(default, 31, default_base + stage * 4096,
                tuple(0x76543210 - word - index * 4096 for word in range(1024)))
            for slot, binding in zip(slots, bindings):
                put(table + slot * 64, slot, block_base + binding * 16384,
                    tuple(0x13579bdf + (1 + binding * 4112 + word) * 33 for word in range(4096)))

        def read(address, count):
            return struct.pack(f'<{count // 4}I', *values[address])

        self.assertEqual(uniform_graph(read, roots, identity), {
            stage: {'default': default_base + (stage + 1) * 4096 - 64,
                    'ubo': block_base + (binding + 1) * 16384 - 64}
            for stage, binding in ((0, 11), (4, 23), (5, 35), (3, 47), (1, 71))
        })

        strict = {root: values[root] for root in roots}
        for root, record in strict.items():
            values[root] = (record[0] | 128, 64, record[2] | 128, *record[3:])
        uniform_graph(read, roots, identity, bounded_draw=True)
        with self.assertRaisesRegex(ValueError, 'changed its GUR'):
            uniform_graph(read, roots, identity)
        for root, record in strict.items():
            values[root] = record
            with self.assertRaisesRegex(ValueError, 'changed its GUR'):
                uniform_graph(read, roots, identity, bounded_draw=True)
            values[root] = (record[0] | 128, 64, record[2] | 128, *record[3:])
        # Only the logical limit changes. The last cache line remains
        # allocated and each stage still owns all twelve block records.
        saved = values.copy()
        short_records = []
        for root, bindings in zip(roots, BINDINGS):
            record = values[root][10] + 64 * slots[bindings.index(max(bindings))]
            descriptor = values[record]
            values[record] = (*descriptor[:9], descriptor[9] - 4, *descriptor[10:])
            values[descriptor[8]] = values[descriptor[8]][:-1]
            short_records.append(record)
        uniform_graph(read, roots, identity, bounded_draw=True, short_uniforms=True)
        for record in short_records:
            short = values[record]
            values[record] = saved[record]
            with self.assertRaisesRegex(ValueError, 'changed its GUB'):
                uniform_graph(read, roots, identity, bounded_draw=True, short_uniforms=True)
            values[record] = short
        values.update(saved)
        values.update(strict)
        control_table, eval_table = (values[root][10] for root in roots[1:3])
        shared_slot = slots[BINDINGS[1].index(23)]
        shared_address = control_table + shared_slot * 64
        stage_mask = list(values[shared_address])
        stage_mask[7] = 0x30
        values[shared_address] = tuple(stage_mask)
        eval_slots = []
        private_slots = iter(range(11))
        for old_slot, binding in zip(slots, BINDINGS[2]):
            if binding == 35:
                eval_slots.append(shared_slot)
            else:
                slot = next(private_slots)
                view = list(values[eval_table + old_slot * 64])
                view[6] = slot
                values[control_table + slot * 64] = tuple(view)
                eval_slots.append(slot)

        def remap_evaluation(slot_list):
            root = list(values[roots[2]])
            root[8:10] = [sum(slot << (5 * index) for index, slot in enumerate(group))
                          for group in (slot_list[:6], slot_list[6:])]
            root[10:12] = values[roots[1]][10:12]
            values[roots[2]] = tuple(root)

        remap_evaluation(eval_slots)
        fragment_table = values[roots[4]][10]
        fragment_address = fragment_table + slots[BINDINGS[4].index(71)] * 64
        fragment_view = values[fragment_address]
        old_base = fragment_view[8]
        new_base = block_base + 72 * 16384
        new_end = new_base + 16384
        new_words = tuple(0x13579bdf + (1 + 72 * 4112 + word) * 33 for word in range(4096))
        values[fragment_address] = (*fragment_view[:8], new_base, new_end, 0, new_base, new_end, 0, 1, 0)
        values[new_base] = new_words
        values[default_base + STAGES[4] * 4096] = (0,) * 1024
        rebound = uniform_graph(read, roots, identity, rebound=True)
        self.assertEqual(rebound[4]['ubo'], rebound[5]['ubo'])
        self.assertEqual(rebound[1]['ubo'], new_end - 64)

        shared_view = list(values[shared_address])
        values[shared_address] = (*shared_view[:7], 0x10, *shared_view[8:])
        with self.assertRaisesRegex(ValueError, 'GUB bounds or owner'):
            uniform_graph(read, roots, identity, rebound=True)
        values[shared_address] = tuple(shared_view)
        values[new_base] = values[old_base]
        with self.assertRaisesRegex(ValueError, 'original API uniform window changed'):
            uniform_graph(read, roots, identity, rebound=True)
        values[new_base] = new_words
        shared_view[6] = 11
        values[control_table + 11 * 64] = tuple(shared_view)
        eval_slots[BINDINGS[2].index(35)] = 11
        remap_evaluation(eval_slots)
        with self.assertRaisesRegex(ValueError, 'one GUB3 entry'):
            uniform_graph(read, roots, identity, rebound=True)

    def test_original_and_rebound_mrt_pixels_differ_in_both_binding_ranges(self):
        offset = IMAGE_OFFSET + POINT_Y * FRAME_PITCH + POINT_X * 16
        for upper, before, after in ((False, 0x87590241, 0xe2397ea0), (True, 0x209b63c1, 0x45fb1f20)):
            for attachment in range(4):
                original = expected_image(attachment, upper_geometry_bindings=upper)
                rebound = expected_image(attachment, upper_geometry_bindings=upper, uniform_rebound=True)
                self.assertEqual(struct.unpack_from('<4I', original, offset), (before,) * 4)
                self.assertEqual(struct.unpack_from('<4I', rebound, offset), (after,) * 4)
                self.assertEqual(original[:offset] + original[offset + 16:], rebound[:offset] + rebound[offset + 16:])

    def test_vertex_and_range_faults_retire_without_patch_or_frame_output(self):
        line = 0x7000
        for mode, status, wrong_mode in (('read-fault', 1, VERTEX_READ_FAULT),
                                         (VERTEX_READ_FAULT, 2, 'read-fault')):
            value = held(self.row, 'read-fault', line)
            value['completion'] = 0x10705 | status << 11
            value['gnz3'][1] = 0xa8 | status
            receipt_words(value, 'held', 5, 7, self.row, mode=mode, read_fault_line=line)
            with self.assertRaises(ValueError):
                receipt_words(value, 'held', 5, 7, self.row, mode=wrong_mode, read_fault_line=line)
            for word in range(7, 16):
                wrong = list(value['gnz3'])
                wrong[word] = 1
                with self.subTest(mode=mode, word=word), self.assertRaises(ValueError):
                    receipt_words(dict(value, gnz3=wrong), 'held', 5, 7, self.row,
                                  mode=mode, read_fault_line=line)

    def test_fragment_fetch_and_data_faults_are_not_interchangeable(self):
        for mode, status, wrong in ((FRAGMENT_FETCH_FAULT, 5, FRAGMENT_READ_FAULT),
                                    (FRAGMENT_READ_FAULT, 3, FRAGMENT_FETCH_FAULT)):
            value = held(self.row)
            value.update(completion=0x10705 | status << 11, physicalReadFaults=1, physicalReadFaultLine=0x7000)
            value['gnz3'][1] = 0xb0 | status
            value['gnz3'][8] = 1
            receipt_words(value, 'held', 5, 7, self.row, mode=mode, read_fault_line=0x7000)
            with self.assertRaises(ValueError):
                receipt_words(value, 'held', 5, 7, self.row, mode=wrong, read_fault_line=0x7000)

    def test_original_fragment_fault_retires_the_range_and_preserves_the_frame(self):
        row = self.row
        line = 0x7000
        value = held(row)
        value.update(completion=0x11f05, physicalReadFaults=1, physicalReadFaultLine=line)
        value['gnz3'][1] = 0xb3
        value['gnz3'][8] = 1
        expected = receipt_words(value, 'held', 5, 7, row, mode=FRAGMENT_READ_FAULT, read_fault_line=line)
        self.assertTrue(expected)
        for replacement in ({'physicalWriteFaults': 1}, {'physicalReadFaultLine': line + 64}):
            with self.assertRaises(ValueError):
                receipt_words(dict(value, **replacement), 'held', 5, 7, row,
                              mode=FRAGMENT_READ_FAULT, read_fault_line=line)
        for word, bad in ((7, 0), (8, 0), (12, 64), (14, 64)):
            wrong = list(value['gnz3'])
            wrong[word] = bad
            with self.assertRaises(ValueError):
                receipt_words(dict(value, gnz3=wrong), 'held', 5, 7, row,
                              mode=FRAGMENT_READ_FAULT, read_fault_line=line)

    def test_original_vertex_mutation_changes_the_point_on_each_attachment(self):
        offset = 64 + 192 + 16
        for attachment in range(4):
            original = expected_image(attachment)
            mutated = expected_image(attachment, vertex_xor=0x5aa55aa5)
            pixel = struct.unpack_from('<4I', original, offset)
            self.assertEqual(struct.unpack_from('<4I', mutated, offset), tuple(word ^ 0x5aa55aa5 for word in pixel))
            self.assertEqual(original[:offset], mutated[:offset])
            self.assertEqual(original[offset + 16:], mutated[offset + 16:])

    def test_buffer_size_changes_only_the_shaded_samples(self):
        offset = IMAGE_OFFSET + POINT_Y * PIXEL_MASK_PITCH + POINT_X * 4 * 16
        for attachment in range(4):
            expected = bytearray(expected_image(attachment, pixel_mask=True, checked_textures=True))
            buffers = expected_image(attachment, pixel_mask=True, checked_textures=True, buffer_textures=True)
            for sample in (0, 2):
                # Replacing the 2D size (1) with the buffer size (2) toggles these bits.
                expected[offset + sample * 16 + 8] ^= 1 ^ 2
            self.assertEqual(expected, buffers)

    def test_short_last_blocks_have_distinct_effects_on_all_four_attachments(self):
        # The last word of each final block is XORed after the last multiply.
        changes = {0}
        mask = 0
        for binding in (11, 23, 35, 47, 71):
            last = 0x13579bdf + (1 + binding * 4112 + 4095) * 33
            mask ^= last
            changes |= {value ^ last for value in changes}
        self.assertEqual(len(changes), 32)
        offset = POINT_Y * ORDINARY_MASK_PITCH + POINT_X * 4 * 16
        options = dict(pixel_mask=True, ordinary=True, checked_textures=True, buffer_textures=True)
        for attachment in range(4):
            full = expected_image(attachment, **options)
            short = expected_image(attachment, short_uniforms=True, **options)
            expected = bytearray(full)
            for sample in (0, 2):
                address = offset + sample * 16
                pixel = struct.unpack_from('<4I', full, address)
                struct.pack_into('<4I', expected, address, *(word ^ mask for word in pixel))
            self.assertEqual(short, expected)

    def test_five_stage_precision_changes_only_selected_samples(self):
        offset = POINT_Y * ORDINARY_MASK_PITCH + POINT_X * 4 * 16
        for attachment in range(4):
            options = dict(pixel_mask=True, ordinary=True, checked_textures=True, buffer_textures=True)
            expected = bytearray(expected_image(attachment, **options))
            # -(1, 3, 5, 7, 9)^2 * 2^-46 with alternating signs.
            masks = [bits(k * 2.0**-46) for k in (-1, 9, -25, 49)]
            if attachment == 2:
                masks[0] ^= bits(-81 * 2.0**-46)
            for sample in (0, 2):
                address = offset + sample * 16
                values = struct.unpack_from('<4I', expected, address)
                struct.pack_into('<4I', expected, address, *(word ^ mask for word, mask in zip(values, masks)))
            self.assertEqual(expected, expected_image(attachment, stage_precision=True, **options))

    def test_five_stage_precision_requires_both_roundings_in_every_stage(self):
        vector = (0x923d9b57, 0x024d9b57, 0xb23d9b57)
        scalar = (0x11bd0b53, 0x01bd0b53, 0xe1bd0b43)
        programs = [struct.pack('<3I', *(scalar if stage == 3 else vector)) for stage in range(5)]
        verify_stage_precision_programs(programs)
        for stage in range(5):
            original = scalar if stage == 3 else vector
            for changed in (original[:2], original[1:], original[:1] + original[2:],
                            (original[1], original[0], original[2]), original + (original[2],),
                            (*original[:2], original[2] ^ (1 << 25))):
                with self.subTest(stage=stage, changed=changed), self.assertRaises(ValueError):
                    bad = programs.copy()
                    bad[stage] = struct.pack(f'<{len(changed)}I', *changed)
                    verify_stage_precision_programs(bad)

    def test_gather_offsets_select_distinct_original_texels(self):
        offset = IMAGE_OFFSET + POINT_Y * PIXEL_MASK_PITCH + POINT_X * 4 * 16
        # Stage texels for each domain, calculated on the 4-by-4 fixture with repeat wrapping.
        for domain, (tes, gs, vs, fs) in enumerate(((105, 151, 31, 86), (90, 136, 16, 71), (108, 169, 28, 83))):
            for attachment in range(4):
                baseline = expected_image(attachment, pixel_mask=True, tessellation_domain=domain)
                expected = bytearray(baseline)
                masks = (bits(tes / 255) ^ (bits(fs / 255) if attachment == 3 else 0),
                         bits(gs / 255), 4, bits(vs / 255))
                for sample in (0, 2):
                    address = offset + sample * 16
                    original = struct.unpack_from('<4I', baseline, address)
                    struct.pack_into('<4I', expected, address, *(a ^ b for a, b in zip(original, masks)))
                self.assertEqual(expected, expected_image(attachment, pixel_mask=True, tessellation_domain=domain,
                                                          checked_textures=True, gather_textures=True))

    def test_projective_samples_use_the_control_texel_centers(self):
        address = POINT_Y * ORDINARY_MASK_PITCH + POINT_X * 4 * 16
        projected = ((102, 160, 43, 98), (87, 145, 28, 83), (78, 136, 19, 74))
        for domain, (tes, gs, vs, fs) in enumerate(projected):
            baseline = expected_image(3, pixel_mask=True, ordinary=True, tessellation_domain=domain)
            expected = bytearray(baseline)
            masks = (bits(tes / 255) ^ bits(fs / 255), bits(gs / 255), 4, bits(vs / 255))
            for sample in (0, 2):
                offset = address + sample * 16
                original = struct.unpack_from('<4I', baseline, offset)
                struct.pack_into('<4I', expected, offset, *(a ^ b for a, b in zip(original, masks)))
            self.assertEqual(expected, expected_image(3, pixel_mask=True, ordinary=True, tessellation_domain=domain,
                                                      checked_textures=True, gather_textures=True, projective_textures=True))

    def test_projective_volume_samples_use_mip_depth_and_mirrored_slice(self):
        address = POINT_Y * ORDINARY_MASK_PITCH + POINT_X * 4 * 16
        masks = (bits(87 / 255) ^ bits(83 / 255), bits(115 / 255), 2, bits(53 / 255))
        for domain in range(3):
            baseline = expected_image(3, pixel_mask=True, ordinary=True, tessellation_domain=domain)
            expected = bytearray(baseline)
            for sample in (0, 2):
                offset = address + sample * 16
                original = struct.unpack_from('<4I', baseline, offset)
                struct.pack_into('<4I', expected, offset, *(a ^ b for a, b in zip(original, masks)))
            self.assertEqual(expected, expected_image(3, pixel_mask=True, ordinary=True, tessellation_domain=domain,
                                                      checked_textures=True, volume_textures=True))

    def test_projective_volume_offsets_require_all_five_packed_sources(self):
        from native_joint_geometry_mesa_oracle import verify_projective_programs

        def stage_code(stage, bad_offset=0, bad_reg=0, gradient=False, drdy_register=26):
            scalar = stage == 3
            opcode, shift = (0x0b, 25) if scalar else (0x0200002b, 26)
            words = [0x18000053 if scalar else 0x82001057]
            for pair in range(8):
                if gradient and pair == 6:
                    words.extend((0x21f00513 ^ bad_offset, 0x5e054dd7))
                elif not gradient and pair == 4:
                    words.append((0x21f00d13 if scalar else 0x21f00513) ^ bad_offset)
                    if not scalar:
                        words.append(0x5e054d57)
                source = ((27 if gradient else 26) ^ bad_reg) if pair == 6 else 0
                drdy = drdy_register if gradient and pair == 6 else 0
                words.append(opcode | 3 << shift | source << 20 | drdy << 15 | pair << 12)
            words.append(0x00100d93 if scalar else 0x5e013dd7 if gradient else 0x5e00bdd7)
            words.extend(opcode | 4 << shift | c << 12 for c in range(4))
            if scalar:
                words.append(opcode | 6 << shift | 2 << 12)
            return struct.pack(f'<{len(words)}I', *words)

        programs = [stage_code(i) for i in range(5)]
        verify_projective_programs(programs, volume='offset')
        for i in range(5):
            for bit, register in ((20, 0), (24, 0), (28, 0), (0, 1)):
                changed = programs.copy()
                changed[i] = stage_code(i, 1 << bit if bit else 0, register)
                with self.subTest(stage=i, bit=bit), self.assertRaisesRegex(ValueError, 'signed 3D offsets'):
                    verify_projective_programs(changed, volume='offset')
        gradients = [stage_code(i, gradient=i in (0, 4)) for i in range(5)]
        verify_projective_programs(gradients, volume='gradient')
        for stage in (0, 4):
            for replacement in (programs[stage], stage_code(stage, 1 << 24, gradient=True),
                                stage_code(stage, bad_reg=1, gradient=True),
                                stage_code(stage, gradient=True, drdy_register=24)):
                changed = gradients.copy()
                changed[stage] = replacement
                with self.subTest(stage=stage), self.assertRaisesRegex(ValueError, 'signed 3D offsets'):
                    verify_projective_programs(changed, volume='gradient')

    def test_projective_shadow_compares_projected_reference_at_distinct_texels(self):
        address = POINT_Y * ORDINARY_MASK_PITCH + POINT_X * 4 * 16
        one = bits(1.0)
        expected_stages = ((0, one, one, 0), (one, 0, one, one), (one, 0, 0, one))
        for domain, (tes, gs, vs, fs) in enumerate(expected_stages):
            for attachment in (0, 3):
                baseline = expected_image(attachment, pixel_mask=True, ordinary=True, tessellation_domain=domain)
                expected = bytearray(baseline)
                masks = (tes ^ (fs if attachment == 3 else 0), gs, 4, vs)
                for sample in (0, 2):
                    offset = address + sample * 16
                    original = struct.unpack_from('<4I', baseline, offset)
                    struct.pack_into('<4I', expected, offset, *(a ^ b for a, b in zip(original, masks)))
                self.assertEqual(expected, expected_image(attachment, pixel_mask=True, ordinary=True,
                                                          tessellation_domain=domain, checked_textures=True,
                                                          projective_shadow_textures=True))

    def test_layered_textures_use_the_selected_cube_face_or_unsigned_stencil_layer(self):
        offset = IMAGE_OFFSET + POINT_Y * PIXEL_MASK_PITCH + POINT_X * 4 * 16
        colors = ((94, 152, 32, 90), (76, 60, 36, 44), (106, 164, 44, 102))
        for domain, stages in enumerate(colors):
            tes, gs, vs, fs = stages if domain == 1 else (bits(channel / 255) for channel in stages)
            for attachment in range(4):
                baseline = expected_image(attachment, pixel_mask=True, tessellation_domain=domain)
                expected = bytearray(baseline)
                masks = (tes ^ (fs if attachment == 3 else 0), gs, 2, vs)
                for sample in (0, 2):
                    address = offset + sample * 16
                    original = struct.unpack_from('<4I', baseline, address)
                    struct.pack_into('<4I', expected, address, *(a ^ b for a, b in zip(original, masks)))
                self.assertEqual(expected, expected_image(attachment, pixel_mask=True, tessellation_domain=domain,
                                                          checked_textures=True, layered_textures=True))

    def test_multisample_textures_use_the_original_sample_and_layer(self):
        offset = IMAGE_OFFSET + POINT_Y * PIXEL_MASK_PITCH + POINT_X * 4 * 16
        for domain, (tes, gs, size, vs, fs) in enumerate(((80, 144, 3, 21, 82), (92, 156, 2, 33, 94),
                                                           (116, 168, 2, 45, 118))):
            for attachment in range(4):
                baseline = expected_image(attachment, pixel_mask=True, tessellation_domain=domain)
                expected = bytearray(baseline)
                masks = (bits(tes / 255) ^ (bits(fs / 255) if attachment == 3 else 0),
                         bits(gs / 255), size, bits(vs / 255))
                for sample in (0, 2):
                    address = offset + sample * 16
                    original = struct.unpack_from('<4I', baseline, address)
                    struct.pack_into('<4I', expected, address, *(a ^ b for a, b in zip(original, masks)))
                self.assertEqual(expected, expected_image(attachment, pixel_mask=True, tessellation_domain=domain,
                                                          checked_textures=True, multisample_textures=True))

    def test_border_textures_cover_integer_gather_and_half_weight_edge_filtering(self):
        offset = IMAGE_OFFSET + POINT_Y * PIXEL_MASK_PITCH + POINT_X * 4 * 16
        stage_values = ((0x3f008081, 0x3f3fbfc0, 0x3e808081, 0x3f008081),
                        (255, 133, 16, 255),
                        (0x3f404040, 0x3f5fdfe0, 0x3f202020, 0x3f404040))
        for domain, (tes, gs, vs, fs) in enumerate(stage_values):
            for attachment in range(4):
                baseline = expected_image(attachment, pixel_mask=True, tessellation_domain=domain)
                expected = bytearray(baseline)
                masks = (tes ^ (fs if attachment == 3 else 0), gs, 1, vs)
                for sample in (0, 2):
                    address = offset + sample * 16
                    original = struct.unpack_from('<4I', baseline, address)
                    struct.pack_into('<4I', expected, address, *(a ^ b for a, b in zip(original, masks)))
                self.assertEqual(expected, expected_image(attachment, pixel_mask=True, tessellation_domain=domain,
                                                          checked_textures=True, border_textures=True))

    def test_sampler_arrays_use_both_original_bindings_and_the_selected_width(self):
        offset = IMAGE_OFFSET + POINT_Y * PIXEL_MASK_PITCH + POINT_X * 4 * 16
        stage_values = ((96, 255, 1, 128, 255), (255, 85, 2, 255, 128), (96, 255, 1, 128, 255))
        for domain, (tes, gs, width, vs, fs) in enumerate(stage_values):
            for attachment in range(4):
                baseline = expected_image(attachment, pixel_mask=True, tessellation_domain=domain)
                expected = bytearray(baseline)
                masks = (bits(tes / 255) ^ (bits(fs / 255) if attachment == 3 else 0), bits(gs / 255), width, bits(vs / 255))
                for sample in (0, 2):
                    address = offset + sample * 16
                    original = struct.unpack_from('<4I', baseline, address)
                    struct.pack_into('<4I', expected, address, *(a ^ b for a, b in zip(original, masks)))
                self.assertEqual(expected, expected_image(attachment, pixel_mask=True, tessellation_domain=domain,
                                                          checked_textures=True, sampler_arrays=True))

    def test_original_instance_divisor_requires_all_three_points_on_each_attachment(self):
        for attachment in range(4):
            original = expected_image(attachment)
            instanced = expected_image(attachment, instance_divisor=True)
            row = IMAGE_OFFSET + POINT_Y * FRAME_PITCH
            self.assertEqual(instanced[:row + 32], original[:row + 32])
            self.assertEqual(instanced[row + 32:row + 64], original[row + 16:row + 32] * 2)
            self.assertEqual(instanced[row + 64:], original[row + 64:])

    def test_original_attribute_capacity_changes_only_the_point_on_each_attachment(self):
        offset = IMAGE_OFFSET + POINT_Y * FRAME_PITCH + 16
        for attachment in range(4):
            original = expected_image(attachment)
            wide = expected_image(attachment, attribute_capacity=True)
            self.assertNotEqual(wide[offset:offset + 16], original[offset:offset + 16])
            self.assertEqual(wide[:offset], original[:offset])
            self.assertEqual(wide[offset + 16:], original[offset + 16:])

    def test_ordinary_attribute_capacity_preserves_masked_samples_and_guards(self):
        point = POINT_Y * ORDINARY_MASK_PITCH + POINT_X * 4 * 16
        for attachment in range(4):
            original = expected_image(attachment, pixel_mask=True, ordinary=True)
            wide = expected_image(attachment, pixel_mask=True, ordinary=True, attribute_capacity=True)
            for sample in range(4):
                offset = point + sample * 16
                equal = wide[offset:offset + 16] == original[offset:offset + 16]
                self.assertEqual(equal, sample in (1, 3))
            self.assertEqual(wide[:point], original[:point])
            self.assertEqual(wide[point + 64:], original[point + 64:])

    def test_original_patch_capacities_use_the_expected_endpoint_values(self):
        offset = 64 + 192 + 16
        expected = {
            'full': (0x73c98961, 0x73c9895e, 0x73c9895f, 0x73c9895c),
            'mixed': (0x73c98905, 0x73c9895e, 0x73c9895f, 0x73c98adb),
        }
        for attachment in range(4):
            original = expected_image(attachment)
            for recipe, pixels in expected.items():
                patch = expected_image(attachment, patch_recipe=recipe)
                self.assertEqual(struct.unpack_from('<4I', patch, offset), pixels)
                self.assertEqual(patch[:offset], original[:offset])
                self.assertEqual(patch[offset + 16:], original[offset + 16:])

    def test_patch_endpoint_pixels_and_tes_executable_change_independently(self):
        offset = IMAGE_OFFSET + POINT_Y * FRAME_PITCH + POINT_X * 16
        expected = {
            'full': ((0x4c498888, 0x73c98889, 0x4c498886, 0x73c98887),
                     (0x4c4989d7, 0x73c989d8, 0x4c4989d9, 0x73c989da)),
            'mixed': ((0x4c4988ec, 0x4c498889, 0x4c498886, 0x4c498b00),
                      (0x4c4989b3, 0x4c4989d8, 0x4c4989d9, 0x4c498939)),
        }
        for recipe, (high, low) in expected.items():
            mutated = (*high[:2], high[2] ^ 0x5a5a5a5a, high[3])
            for attachment in range(4):
                for variant, pixels in zip(('high', 'low', 'mutation'), (high, low, mutated)):
                    image = expected_image(attachment, patch_recipe=recipe, patch_endpoint=variant)
                    original = expected_image(attachment)
                    self.assertEqual(struct.unpack_from('<4I', image, offset), pixels)
                    self.assertEqual(image[:offset] + image[offset + 16:], original[:offset] + original[offset + 16:])
        code = [b'vs', b'tcs', b'tes', b'gs', b'fs']
        variant = [*code[:2], b'tes-mutated', *code[3:]]
        verify_patch_variant_code(code, code.copy(), 'low')
        verify_patch_variant_code(code, variant, 'mutation')
        with self.assertRaisesRegex(ValueError, 'selector changed protected shader code'):
            verify_patch_variant_code(code, variant, 'low')
        variant[3] = b'gs-mutated'
        with self.assertRaisesRegex(ValueError, 'change only the TES executable'):
            verify_patch_variant_code(code, variant, 'mutation')

    def test_original_pixel_mask_image_has_interleaved_sample_stores_and_guards(self):
        patch_colors = {
            (False, 'full'): (0x4d898888, 0x72098889, 0x4d898886, 0x72098887),
            (False, 'mixed'): (0x4d8988ec, 0x4d898889, 0x4d898886, 0x4d898b00),
            (True, 'full'): (0x4d8989bc, 0x720989bd, 0x4d8989ba, 0x720989bb),
            (True, 'mixed'): (0x4d8989d8, 0x4d8989bd, 0x4d8989ba, 0x4d898a3c),
        }
        for attachment in range(4):
            image = expected_image(attachment, pixel_mask=True)
            clear = struct.pack('<4I', *FRAME_CLEAR[attachment])
            shaded = struct.pack('<I', 0x86990241) * 4
            self.assertEqual(image[:64], b'\xa5' * 64)
            self.assertEqual(image[64:64 + 256], clear * 16)
            point = 64 + 320 + 64
            self.assertEqual(image[point:point + 64], (shaded + clear) * 2)
            self.assertEqual(image[64 + 2 * 320 - 64:64 + 2 * 320], b'\xa5' * 64)
            self.assertEqual(image[64 + 4 * 320:], b'\xa5' * (4096 - 64 - 4 * 320))
            ordinary = expected_image(attachment, pixel_mask=True, ordinary=True)
            initial = expected_image(attachment, pixel_mask=True, ordinary=True, rendered=False)
            self.assertEqual(initial[:1024], clear * 64)
            self.assertEqual(ordinary[320:384], (shaded + clear) * 2)
            self.assertEqual(ordinary[1024:], b'\xa5' * (4096 - 1024))
            for (wide, recipe), words in patch_colors.items():
                patch = expected_image(attachment, pixel_mask=True, ordinary=True,
                                       patch_recipe=recipe, patch_endpoint='high', attribute_capacity=wide)
                self.assertEqual(patch[320:384], (struct.pack('<4I', *words) + clear) * 2)
                self.assertEqual(patch[:320] + patch[384:], initial[:320] + initial[384:])
                configured = expected_image(attachment, pixel_mask=True, ordinary=True, patch_recipe=recipe,
                                            patch_endpoint='high', attribute_capacity=wide, primitive_id=8)
                self.assertEqual(configured[320:384], (struct.pack('<4I', *(word ^ 8 for word in words)) + clear) * 2)
                self.assertEqual(configured[:320] + configured[384:], initial[:320] + initial[384:])

    def test_indexed_blend_samples_match_mixed_storage_and_channel_masks(self):
        from native_joint_geometry_mesa_oracle import indexed_blend_image

        shaded = (
            struct.pack('<4f', 0, -0.25, -0.625, 0.75),
            bytes((0, 152, 233, 128)),
            struct.pack('<4I', 0x86990241, 0x86990241, *FRAME_CLEAR[2][2:]),
            struct.pack('<4I', *FRAME_CLEAR[3][:2], 0x86990241, 0x86990241),
        )
        for attachment, pixel in enumerate(shaded):
            width = len(pixel)
            clear = indexed_blend_image(attachment, rendered=False)
            actual = indexed_blend_image(attachment)
            point = (4 + 1) * 4 * width
            self.assertEqual(actual[point:point + 4 * width], (pixel + clear[:width]) * 2)
            self.assertEqual(actual[:point] + actual[point + 4 * width:],
                             clear[:point] + clear[point + 4 * width:])
            self.assertEqual(actual[64 * width:], b'\xa5' * (4096 - 64 * width))

    def test_signed_mrt_keeps_masked_channels_and_writes_negative_values(self):
        from native_joint_geometry_mesa_oracle import indexed_blend_image

        for i in range(3):
            self.assertEqual(indexed_blend_image(i, signed=True), indexed_blend_image(i))
        expected = bytearray(indexed_blend_image(3, rendered=False))
        for sample in (0, 2):
            struct.pack_into('<2i', expected, (5 * 4 + sample) * 16 + 8, -1781622370, -1781622370)
        self.assertEqual(indexed_blend_image(3, signed=True), expected)

    def test_advanced_blend_oracle_distinguishes_every_equation_and_preserves_guards(self):
        from native_joint_geometry_mesa_oracle import (
            ADVANCED_BLEND_EQUATIONS, advanced_blend_clear, advanced_blend_sample, verify_advanced_blend_image,
        )

        self.assertEqual(advanced_blend_sample('multiply', True), bytes.fromhex('6ea285cf'))
        self.assertEqual(advanced_blend_sample('hsl_luminosity', True), bytes.fromhex('8bb4b5cf'))
        for srgb in (False, True):
            self.assertEqual(len({advanced_blend_sample(mode, srgb) for mode in ADVANCED_BLEND_EQUATIONS}), 15)
            clear = advanced_blend_clear(srgb)
            size = len(clear)
            image = bytearray((clear * 64).ljust(4096, b'\xa5'))
            expected = advanced_blend_sample('multiply', srgb)
            for sample in (20, 22):
                image[sample * size:(sample + 1) * size] = expected
            verify_advanced_blend_image(image, 'multiply', srgb)
            with self.assertRaisesRegex(ValueError, 'advanced screen'):
                verify_advanced_blend_image(image, 'screen', srgb)
            for offset in (21 * size, 63 * size, 64 * size):
                image[offset] ^= 1
                with self.assertRaisesRegex(ValueError, 'unshaded sample or allocation guard'):
                    verify_advanced_blend_image(image, 'multiply', srgb)
                image[offset] ^= 1

    def test_linear_joint_dither_checks_each_sample_and_guard(self):
        from native_joint_geometry_mesa_oracle import verify_advanced_blend_image

        # Multiply over (27, 59, 95, 159) at ranks 4, 14 and 11.
        for dither, pixels in (
            (False, '25453ecf 254a74cf 255b4acf 256080cf 25453ecf 254a74cf'),
            (True,  '24453ecf 244a74cf 255c4bcf 256180cf 25463fcf 254b74cf'),
        ):
            image = bytearray((bytes((27, 59, 95, 159)) * 64).ljust(4096, b'\xa5'))
            for index, word in zip((20, 22, 24, 26, 36, 38), pixels.split(), strict=True):
                image[4 * index:4 * index + 4] = bytes.fromhex(word)
            verify_advanced_blend_image(image, 'multiply', False, joint_sample_inputs=True, dither=dither)
            with self.assertRaises(ValueError):
                verify_advanced_blend_image(image, 'multiply', False, joint_sample_inputs=True, dither=not dither)
            for offset in (0, 80, 84, 88, 96, 104, 144, 152, 255, 4095):
                image[offset] ^= 1
                with self.assertRaises(ValueError):
                    verify_advanced_blend_image(image, 'multiply', False, joint_sample_inputs=True, dither=dither)
                image[offset] ^= 1

    def test_joint_alpha_masks_out_sample_two_before_dither(self):
        from native_joint_geometry_mesa_oracle import verify_advanced_blend_image
        import qualify_native_joint_geometry_live as controller

        command = controller.docker_command(Path('/joint-out'), 'alpha', 30, mesa_root=Path('/gpu'),
            pixel_mask=True, ordinary_domain=0, advanced_blend='multiply',
            joint_sample_inputs='qualifiers', joint_alpha_to_coverage=True)
        self.assertIn('OPENGPU_TEST_JOINT_ALPHA_TO_COVERAGE=1', command)
        args = ['geometry-live', '--verilator', '--executor-build', str(ROOT), '--dut-dir', str(ROOT),
                '--ordinary-advanced-blend', 'isoline', '--joint-alpha-to-coverage']
        with patch.object(sys, 'argv', args), patch('sys.stderr'), self.assertRaises(SystemExit):
            controller.main()
        with (patch.object(sys, 'argv', args + ['--joint-sample-inputs', 'qualifiers']),
              patch('builtins.print'), patch.object(controller, 'run') as run):
            controller.main()
            self.assertTrue(run.call_args.kwargs['joint_alpha_to_coverage'])
        for dither, pixels in ((False, '25453ecf 255b4acf 25453ecf'), (True, '24453ecf 255c4bcf 25463fcf')):
            image = bytearray((bytes((27, 59, 95, 159)) * 64).ljust(4096, b'\xa5'))
            for index, word in zip((20, 24, 36), pixels.split(), strict=True):
                image[4 * index:4 * index + 4] = bytes.fromhex(word)
            flags = dict(joint_sample_inputs='qualifiers', dither=dither)
            verify_advanced_blend_image(image, 'multiply', False, alpha_to_coverage=True, **flags)
            with self.assertRaises(ValueError):
                verify_advanced_blend_image(image, 'multiply', False, **flags)
            for index in (20, 21, 22, 23, 24, 26, 36, 38, 63):
                image[4 * index] ^= 1
                with self.assertRaises(ValueError):
                    verify_advanced_blend_image(image, 'multiply', False, alpha_to_coverage=True, **flags)
                image[4 * index] ^= 1

    def test_advanced_blend_checks_distinct_joint_samples(self):
        from native_joint_geometry_mesa_oracle import (
            advanced_blend_clear, advanced_blend_sample, verify_advanced_blend_image,
        )

        image = bytearray((advanced_blend_clear(False) * 64).ljust(4096, b'\xa5'))
        for (x, y) in ((1, 1), (2, 1), (1, 2)):
            for sample in (0, 2):
                offset = ((y * 4 + x) * 4 + sample) * 16
                image[offset:offset + 16] = advanced_blend_sample('multiply', False, sample_location=(x, y, sample))
        self.assertEqual(struct.unpack('<4f', image[20 * 16:21 * 16])[1:], (0.318359375, 0.255859375, 0.75))
        self.assertEqual(struct.unpack('<4f', image[22 * 16:23 * 16])[1:], (0.341796875, 0.501953125, 0.75))
        verify_advanced_blend_image(image, 'multiply', False, joint_sample_inputs=True)
        image[22 * 16:23 * 16] = image[20 * 16:21 * 16]
        with self.assertRaisesRegex(ValueError, r'sample \(1, 1, 2\) differs'):
            verify_advanced_blend_image(image, 'multiply', False, joint_sample_inputs=True)

    def test_minimum_sample_shading_distinguishes_sample_and_center_inputs(self):
        from native_joint_geometry_mesa_oracle import (
            advanced_blend_clear, advanced_blend_sample, verify_advanced_blend_image,
        )

        image = bytearray((advanced_blend_clear(False) * 64).ljust(4096, b'\xa5'))
        for x, y in ((1, 1), (1, 2), (2, 1)):
            for sample in (0, 2):
                offset = ((y * 4 + x) * 4 + sample) * 16
                image[offset:offset + 16] = advanced_blend_sample('multiply', False,
                    sample_location=(x, y, sample), minimum_samples=True)
        self.assertEqual(struct.unpack('<4f', image[320:336])[1:], (0.248046875, 0.25927734375, 0.75))
        self.assertEqual(struct.unpack('<4f', image[352:368])[1:], (0.271484375, 0.27294921875, 0.75))
        verify_advanced_blend_image(image, 'multiply', False, joint_sample_inputs='minimum')
        image[352:368] = image[320:336]
        with self.assertRaisesRegex(ValueError, r'sample \(1, 1, 2\) differs'):
            verify_advanced_blend_image(image, 'multiply', False, joint_sample_inputs='minimum')

    def test_advanced_blend_barrier_requires_measured_pixels_and_disjoint_uploads(self):
        from native_joint_geometry_mesa_oracle import (
            advanced_blend_clear, advanced_blend_sample, verify_advanced_blend_image, verify_blend_continuation,
        )

        for srgb in (False, True):
            clear = advanced_blend_clear(srgb)
            size = len(clear)
            first = bytearray((clear * 64).ljust(4096, b'\xa5'))
            first_sample = advanced_blend_sample('multiply', srgb)
            second_sample = advanced_blend_sample('multiply', srgb, first_sample)
            self.assertNotEqual(first_sample, second_sample)
            second = first.copy()
            for sample in (20, 22):
                first[sample * size:(sample + 1) * size] = first_sample
                second[sample * size:(sample + 1) * size] = second_sample
            verify_advanced_blend_image(second, 'multiply', srgb, first)
            with self.assertRaisesRegex(ValueError, 'sample 0 differs'):
                verify_advanced_blend_image(first, 'multiply', srgb, first)
            with tempfile.TemporaryDirectory() as tmp:
                previous, upload, baseline = (Path(tmp) / name for name in ('previous', 'upload', 'before'))
                sparse(previous, {0x1000: first, 0x2000: bytes(4096)})
                added = {0x3000: bytes([13]) * 4096}
                sparse(upload, added)
                leaf = 0x2004
                pte = 0xc03
                tables = bytearray(4096)
                struct.pack_into('<I', tables, 4, pte)
                mappings = b'OGGFPTE1' + struct.pack('<II', leaf, pte)
                source = {0x1000: first, 0x2000: tables, **added}
                sparse(baseline, source)
                with SparseMemory(previous) as old, SparseMemory(upload) as new, SparseMemory(baseline) as before:
                    verify_blend_continuation(old, new, before, mappings, {'allocation': 0x1000})
                source[0x1000] = (clear * 64).ljust(4096, b'\xa5')
                sparse(baseline, source)
                with SparseMemory(previous) as old, SparseMemory(upload) as new, SparseMemory(baseline) as before:
                    with self.assertRaisesRegex(ValueError, 'changed retired RAM'):
                        verify_blend_continuation(old, new, before, mappings, {'allocation': 0x1000})

    def test_isoline_coordinates_match_both_endpoints_in_primitive_order(self):
        edge_bits = {
            'equal': (0, 0x3f000000, 0x3f800000),
            'fractional-even': (0, 0x3d638e40, 0x3f000000, 0x3f71c71c, 0x3f800000),
            'fractional-odd': (0, 0x3dccccd0, 0x3f666666, 0x3f800000),
            'point': (0, 0x3f000000, 0x3f800000),
        }
        options = dict(pixel_mask=True, ordinary=True, patch_recipe='mixed',
                       patch_endpoint='high', attribute_capacity=True)
        base = expected_image(0, **options)
        color = struct.unpack_from('<4I', base, 320)
        clear = struct.pack('<4I', *FRAME_CLEAR[0])
        pixels = ((1, 1), (2, 1), (1, 2), (2, 2))
        for mode, levels in edge_bits.items():
            initialized = bytearray(expected_image(0, pixel_mask=True, ordinary=True, rendered=False))
            for index, left in enumerate(levels if mode == 'point' else levels[:-1]):
                right = left if mode == 'point' else levels[index + 1]
                pixel_x, pixel_y = pixels[index]
                pixel = pixel_y * 256 + pixel_x * 64
                sample = struct.pack('<4I', color[0] ^ index, color[1] ^ index,
                                     color[2] ^ index ^ left, color[3] ^ index ^ right)
                initialized[pixel:pixel + 64] = (sample + clear) * 2
            with self.subTest(mode=mode):
                self.assertEqual(expected_image(0, tessellation_domain=0, tessellation_mode=mode, **options),
                                 bytes(initialized))

    def test_runtime_tessellation_levels_preserve_unclamped_words(self):
        outer = (0x3e800000, 0x3f000000, 0x3f400000, 0x3f600000)
        inner = (0x3ec00000, 0x3f200000)
        for recipe in ('full', 'mixed'):
            for domain, count in enumerate((2, 3, 4)):
                options = dict(pixel_mask=True, ordinary=True, patch_recipe=recipe,
                               patch_endpoint='high', tessellation_domain=domain,
                               primitive_id=int(domain == 2))
                base = struct.unpack_from('<4I', expected_image(0, **options), 320)
                static = 0x3f800000 if recipe == 'full' else 0
                for index in range(count):
                    with self.subTest(recipe=recipe, domain=domain, index=index):
                        image = expected_image(0, tessellation_mode=f'dynamic-level-{index}', **options)
                        inner_word = inner[index % 2] if domain == 2 else inner[0] if domain == 1 else 0
                        sample = (base[0], base[1] ^ static ^ outer[index],
                                  base[2], base[3] ^ static ^ inner_word)
                        clear = struct.pack('<4I', *FRAME_CLEAR[0])
                        self.assertEqual(image[320:384], (struct.pack('<4I', *sample) + clear) * 2)

    def test_unit_triangle_and_quad_coordinates_distinguish_vertex_order_and_winding(self):
        corners = {
            (1, 'level-one-ccw'): (0x421,),
            (1, 'level-one-cw'): (0x241,),
            (2, 'level-one-ccw'): (0x310, 0x230),
            (2, 'level-one-cw'): (0x130, 0x320),
        }
        options = dict(pixel_mask=True, ordinary=True, patch_recipe='mixed',
                       patch_endpoint='high', attribute_capacity=True)
        color = struct.unpack_from('<4I', expected_image(0, **options), 320)
        clear = struct.pack('<4I', *FRAME_CLEAR[0])
        for (domain, mode), primitives in corners.items():
            expected = bytearray(expected_image(0, pixel_mask=True, ordinary=True, rendered=False))
            for axis, bit in zip('xyz', (1, 2, 4)):
                for index, corner in enumerate(primitives):
                    pixel = 320 + 64 * index
                    words = [0x3f800000 if corner & (bit << (4 * vertex)) else 0
                             for vertex in range(3)]
                    sample = struct.pack('<4I', *(value ^ index ^ word
                                                   for value, word in zip(color, (*words, 0))))
                    expected[pixel:pixel + 64] = (sample + clear) * 2
                with self.subTest(domain=domain, mode=mode, axis=axis):
                    self.assertEqual(expected_image(0, tessellation_domain=domain,
                                                    tessellation_mode=f'{mode}-{axis}', **options),
                                     bytes(expected))

    def test_triangle_fan_reports_midpoint_center_and_all_boundary_slots(self):
        one, half, third = 0x3f800000, 0x3f000000, 0x3eaaaaaa
        boundary = {'x': (one, 0, 0, half, one), 'y': (0, one, 0, 0, 0),
                    'z': (0, 0, one, half, 0)}
        for axis, values in boundary.items():
            for winding in ('ccw', 'cw'):
                with self.subTest(axis=axis, winding=winding):
                    expected = tuple(
                        (a, b, third, 0) if winding == 'ccw' else (a, third, b, 0)
                        for a, b in zip(values, values[1:])
                    )
                    self.assertEqual(tessellation_coordinate_words(1, f'triangle-fan-{winding}-{axis}'), expected)

    def test_quad_fan_preserves_all_five_primitives_in_distinct_pixels(self):
        one, half = 0x3f800000, 0x3f000000
        boundary = {'x': (0, half, one, one, 0, 0), 'y': (0, 0, 0, one, one, 0), 'z': (0,) * 6}
        options = dict(pixel_mask=True, ordinary=True, patch_recipe='mixed',
                       patch_endpoint='high', attribute_capacity=True)
        color = struct.unpack_from('<4I', expected_image(0, **options), 320)
        clear = struct.pack('<4I', *FRAME_CLEAR[0])
        for axis, values in boundary.items():
            center = 0 if axis == 'z' else half
            for winding in ('ccw', 'cw'):
                expected = bytearray(expected_image(0, pixel_mask=True, ordinary=True, rendered=False))
                for index, (a, b) in enumerate(zip(values, values[1:])):
                    pixel = (320, 384, 576, 640, 64)[index]
                    words = (a, b, center, 0) if winding == 'ccw' else (a, center, b, 0)
                    sample = struct.pack('<4I', *(value ^ index ^ word for value, word in zip(color, words)))
                    expected[pixel:pixel + 64] = (sample + clear) * 2
                with self.subTest(axis=axis, winding=winding):
                    self.assertEqual(expected_image(0, tessellation_domain=2,
                                                    tessellation_mode=f'quad-fan-{winding}-{axis}', **options),
                                     bytes(expected))

    def test_ordered_points_cover_boundary_then_center_independent_of_winding(self):
        one, half, third = 0x3f800000, 0x3f000000, 0x3eaaaaaa
        points = {
            1: {'x': (one, 0, 0, half, third), 'y': (0, one, 0, 0, third), 'z': (0, 0, one, half, third)},
            2: {'x': (0, half, one, one, 0, half), 'y': (0, 0, 0, one, one, half), 'z': (0,) * 6},
        }
        options = dict(pixel_mask=True, ordinary=True, patch_recipe='mixed',
                       patch_endpoint='high', attribute_capacity=True)
        color = struct.unpack_from('<4I', expected_image(0, **options), 320)
        clear = struct.pack('<4I', *FRAME_CLEAR[0])
        pixels = (320, 384, 576, 640, 64, 128)
        for domain, axes in points.items():
            for axis, words in axes.items():
                expected = bytearray(expected_image(0, pixel_mask=True, ordinary=True, rendered=False))
                for index, (pixel, word) in enumerate(zip(pixels, words)):
                    sample = struct.pack('<4I', color[0] ^ index ^ word, *(value ^ index for value in color[1:]))
                    expected[pixel:pixel + 64] = (sample + clear) * 2
                for winding in ('ccw', 'cw'):
                    with self.subTest(domain=domain, axis=axis, winding=winding):
                        self.assertEqual(expected_image(0, tessellation_domain=domain,
                                                        tessellation_mode=f'point-{winding}-{axis}', **options),
                                         bytes(expected))

    def test_fractional_even_orders_short_edge_gaps_before_the_center(self):
        near, half, far, one, third = 0x3d638e40, 0x3f000000, 0x3f71c71c, 0x3f800000, 0x3eaaaaaa
        for domain, center, boundary in (
            (1, third, (one, half, 0, 0, 0, near, half, far, one)),
            (2, half, (0, near, half, far, one, one, one, half, 0, 0, 0)),
        ):
            rows = tuple(zip(boundary, boundary[1:]))
            for winding in ('ccw', 'cw'):
                with self.subTest(domain=domain, winding=winding):
                    expected = tuple((a, b, center, 0) if winding == 'ccw' else (a, center, b, 0) for a, b in rows)
                    self.assertEqual(tessellation_coordinate_words(domain, f'fractional-even-{winding}-x'), expected)

    def test_fractional_odd_orders_inner_and_outer_primitives(self):
        near, far, one = 0x3dccccd0, 0x3f666666, 0x3f800000
        inset, apex = 0x3e638e38, 0x3f0e38e4
        low, high = 0x3eaaaaaa, 0x3f2aaaab
        triangle = (
            (one, 0, apex), (0, inset, apex), (0, 0, inset), (0, inset, inset),
            (0, near, inset), (near, far, inset), (far, one, inset), (one, apex, inset), (apex, inset, inset),
        )
        quad = (
            (low, high, low), (high, high, low), (0, near, low), (near, far, low), (far, one, low),
            (one, high, low), (one, one, high), (one, high, high), (one, 0, high),
            (0, low, high), (0, 0, low), (0, low, low),
        )
        for domain, primitives in ((1, triangle), (2, quad)):
            for winding in ('ccw', 'cw'):
                with self.subTest(domain=domain, winding=winding):
                    words = tuple((a, b, c, 0) if winding == 'ccw' else (a, c, b, 0) for a, b, c in primitives)
                    self.assertEqual(tessellation_coordinate_words(domain, f'fractional-odd-{winding}-x'), words)

    def test_original_mesa_gates_all_mrt_bytes_and_foreign_views(self):
        rows = []
        for record in range(RECORDS):
            images = [dict(allocation=(4 * record + i + 1) * 4096, allocationBytes=4096,
                           imageOffset=64, imageBytes=768) for i in range(4)]
            rows.append({'record': record, 'domain': record, 'pass': 11 + record,
                         'generation': 41 + record, 'images': images})
        scenario = dict(context=7, cpuPreflight=False, records=rows)
        pages = {image['allocation']: b'\xa5' * 4096 for row in rows for image in row['images']}
        with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as directory:
            before, after = (Path(directory) / phase for phase in ('before', 'after'))
            sparse(before, pages)
            with SparseMemory(before) as original:
                _, validated = mesa_records(scenario, original)
                first = validated[0]
                owned = [(image['allocation'], image['allocation'] + 4096) for image in first['images']]
                verify_mesa_images(original, original, validated, first, owned, mode='cancel')
                rendered = pages | {start: expected_image(i) for i, (start, _) in enumerate(owned)}
                sparse(after, rendered)
                with SparseMemory(after) as output:
                    verify_mesa_images(original, output, validated, first, owned)
                    with self.assertRaisesRegex(ValueError, 'cancelled geometry record changed'):
                        verify_mesa_images(original, output, validated, first, owned, mode='cancel')
                    with self.assertRaisesRegex(ValueError, 'failed or cancelled geometry record changed'):
                        verify_mesa_images(original, output, validated, first, owned, mode='read-fault')
                    foreign = validated[1]['images'][3]['allocation']
                    with self.assertRaisesRegex(ValueError, 'foreign MRT'):
                        verify_mesa_images(original, output, validated, first, [*owned, (foreign, foreign + 4096)])
                changed = bytearray(rendered[owned[3][0]])
                changed[64 + 3 * 192 + 64] ^= 1
                sparse(after, rendered | {owned[3][0]: bytes(changed)})
                with SparseMemory(after) as output:
                    with self.assertRaisesRegex(ValueError, 'MRT3 byte'):
                        verify_mesa_images(original, output, validated, first, owned)

    def test_attachmentless_patch_keeps_read_only_guards(self):
        record = {'record': 0, 'domain': 1, 'pass': 1, 'generation': 1, 'images': []}
        layout = {'context': 7, 'cpuPreflight': False, 'ordinaryDraw': True, 'galliumInputs': True,
                  'records': [record]}
        with tempfile.TemporaryDirectory() as tmp:
            before, after = (Path(tmp) / name for name in ('before.memory', 'after.memory'))
            sparse(before, {0x1000: bytes(4096), 0x2000: bytes(4096)})
            sparse(after, {0x1000: b'\x01' + bytes(4095), 0x2000: bytes(4096)})
            with SparseMemory(before) as initial, SparseMemory(after) as output:
                for mode in range(3):
                    _, rows = mesa_records(layout, initial, pixel_mask=True, ordinary_domain=1,
                                           attachmentless_sample_mode=mode)
                    self.assertEqual(rows[0]['attachmentlessSampleMode'], mode)
                    verify_mesa_images(initial, output, rows, rows[0], [(0x1000, 0x2000)])
                    with self.assertRaisesRegex(ValueError, 'read-only byte or guard'):
                        verify_mesa_images(initial, output, rows, rows[0], [(0x2000, 0x3000)])
                with self.assertRaisesRegex(ValueError, 'wrong number of images'):
                    mesa_records(layout, initial, pixel_mask=True, ordinary_domain=1)

    def test_read_recovery_requires_two_live_records_and_disjoint_output_attachments(self):
        images = [{'allocation': 4096 * (index + 1), 'allocationBytes': 4096,
                   'imageOffset': 0, 'imageBytes': ORDINARY_MASK_PITCH * 4} for index in range(8)]
        rows = [{'record': index, 'domain': 0, 'pass': index + 1, 'generation': index + 1,
                 'images': images[4 * index:4 * (index + 1)]}
                for index in range(2)]
        layout = {'context': 7, 'cpuPreflight': False, 'ordinaryDraw': True, 'galliumInputs': True, 'records': rows}
        options = dict(ordinary_domain=0, pixel_mask=True)
        with tempfile.TemporaryDirectory() as tmp:
            memory = Path(tmp) / 'original.memory'
            sparse(memory, {image['allocation']: expected_image(i % 4, pixel_mask=True, ordinary=True, rendered=False)
                            for i, image in enumerate(images)})
            with SparseMemory(memory) as before:
                for name in ('compressed', 'precision', 'volume'):
                    with self.subTest(recipe=name):
                        recipe = dict(layout, **{name + 'ReadFaultRecovery': True})
                        flags = dict(options, **{name + '_recovery': True})
                        _, checked = mesa_records(recipe, before, **flags)
                        cancelled = dict(layout, **{name + 'ReadCancelRecovery': True})
                        _, retried = mesa_records(cancelled, before, cancel_held_read=True, **flags)
                        self.assertEqual(retried, checked)
                        with self.assertRaises(ValueError):
                            mesa_records(recipe, before, cancel_held_read=True, **flags)
                        with self.assertRaises(ValueError):
                            mesa_records(cancelled, before, **flags)
                        self.assertEqual([row['pass'] for row in checked], [1, 2])
                        self.assertEqual(checked[1]['images'], images[4:])
                        with self.assertRaisesRegex(ValueError, 'record set'):
                            mesa_records(dict(recipe, records=rows[:1]), before, **flags)
                        with self.assertRaisesRegex(ValueError, 'live ordinary draw'):
                            mesa_records(dict(recipe, cpuPreflight=True), before, preflight=True, **flags)
                        with self.assertRaises(ValueError):
                            mesa_records(layout, before, **flags)
                        aliased = dict(rows[1], images=[images[0], *images[5:]])
                        with self.assertRaisesRegex(ValueError, 'aliased original Mesa image backing'):
                            mesa_records(dict(recipe, records=[rows[0], aliased]), before, **flags)
                with self.assertRaisesRegex(ValueError, 'one live ordinary draw'):
                    mesa_records(layout, before, precision_recovery=True, compressed_recovery=True, **options)
                with self.assertRaisesRegex(ValueError, 'one live ordinary draw'):
                    mesa_records(layout, before, volume_recovery=True, compressed_recovery=True, **options)

    def test_geometry_continuation_rejects_republished_old_ram(self):
        root, leaf, allocation, added = (0x1000, 0x2000, 0x3000, 0x4000)
        satp = 0x80400000 | (root >> 12)
        root_words = bytearray(4096)
        struct.pack_into('<I', root_words, 0, ((leaf >> 12) << 10) | 1)
        entries = bytearray(4096)
        entry = ((added >> 12) << 10) | 0x43
        struct.pack_into('<I', entries, 4, entry)
        delta = b'OGGFPTE1' + struct.pack('<II', leaf + 4, entry)
        old = {root: root_words, leaf: bytes(4096), allocation: bytes(4096)}
        upload = {added: b'\xab' * 4096}
        new = {**old, **upload, leaf: entries}
        with tempfile.TemporaryDirectory() as tmp:
            retired, appended, before = (Path(tmp) / name for name in ('retired', 'upload', 'before'))
            sparse(retired, old)
            sparse(appended, upload)
            sparse(before, new)
            with SparseMemory(retired) as first, SparseMemory(appended) as added_memory:
                with SparseMemory(before) as second:
                    verify_geometry_continuation(first, added_memory, second, delta, satp)
                    with self.assertRaisesRegex(ValueError, 'non-PTE word'):
                        verify_geometry_continuation(first, added_memory, second,
                                                     b'OGGFPTE1' + struct.pack('<II', allocation, entry), satp)
                sparse(before, {**new, allocation: b'\xcd' * 4096})
                with SparseMemory(before) as second:
                    with self.assertRaisesRegex(ValueError, 'changed retired RAM'):
                        verify_geometry_continuation(first, added_memory, second, delta, satp)

    def test_capture_requires_geometry_kind_and_complete_map(self):
        value = profile_words(profile())
        for domain in range(3):
            row = dict(self.row, domain=domain)
            data = packet(value, row)
            command, regs, writable, fault = capture(data, value.discovery, 7, row)
            self.assertEqual((command, regs[0x100], writable, fault),
                             (5, 0x474a0200 | (domain << 1), [(0x1000, 0x2000)], None))
        with self.assertRaisesRegex(ValueError, 'format'):
            capture(b'OGCAP003' + packet(value, self.row)[8:], value.discovery, 7, self.row)
        wrong = bytearray(data)
        wrong[-4:] = struct.pack('<I', 1)
        with self.assertRaisesRegex(ValueError, 'trailing|witnesses|truncated'):
            capture(bytes(wrong), value.discovery, 7, self.row)

    def test_report_kind_and_dedicated_drm_route(self):
        header = (ROOT / 'driver/tests/opengpu_native_submit_fixture.h').read_text()
        fixture = (ROOT / 'driver/tests/opengpu_native_submit_fixture.c').read_text()
        mmio = (ROOT / 'driver/tests/opengpu_native_mmio_fixture.inc').read_text()
        kernel = (ROOT / 'scripts/native_joint_geometry_live_kernel.c').read_text()
        drm = (ROOT / 'driver/opengpu_drm_device.c').read_text()
        uapi = (ROOT / 'driver/opengpu_drm.h').read_text()
        submit = (ROOT / 'driver/opengpu_native_submit.c').read_text()
        self.assertIn('uint32_t gnz3[46]', header)
        self.assertIn('OPENGPU_TESSELLATION_JOINT_REPORT_GNZ3', fixture)
        self.assertIn('joint_geometry_pending_completion', mmio)
        self.assertIn('receipt.gnz3[i]', kernel)
        self.assertIn('native_kernel_capture_joint_write_fault', kernel)
        self.assertIn('native_kernel_capture_joint_uniform_read_fault', kernel)
        self.assertIn('native_kernel_capture_joint_cancel', kernel)
        bridge = (ROOT / 'scripts/native_joint_geometry_live_bridge.h').read_text()
        caller = (ROOT / 'userspace/tests/native_joint_geometry_live_flow.c').read_text()
        self.assertIn('JOINT_GEOMETRY_LIVE_RECOVERY_RECORDS = 3 *', bridge)
        self.assertIn('index / JOINT_GEOMETRY_LIVE_RECOVERY_PER_DOMAIN', caller)
        self.assertIn('SYNTHETIC_PRIVATE_GEOMETRY_RECOVERY_DUT_CLEANUP records=15', caller)
        self.assertIn('DRM_IOCTL_DEF_DRV(OPENGPU_SUBMIT_TESSELLATION_JOINT_GEOMETRY,', drm)
        self.assertIn('DRM_IOCTL_OPENGPU_SUBMIT_TESSELLATION_JOINT_GEOMETRY', uapi)
        self.assertIn('opengpu_protected_tessellation_joint_geometry_ioctl', submit)
        self.assertIn('native_kernel_submit_record(s,request,opengpu_protected_tessellation_joint_geometry_ioctl', fixture)
        mesa = (ROOT / 'userspace/tests/native_joint_geometry_mesa_flow.c').read_text()
        self.assertIn('opengpu_native_joint_build_source_submit(owner,', mesa)
        source = (ROOT / 'driver/opengpu_hw.c').read_text()
        mask = re.search(r'source_flags\s*=\s*gpu->hw\.compute_resource_flags\s*&\s*~\((.*?)\);', source, re.S)
        self.assertIsNotNone(mask)
        self.assertIn('OPENGPU_COMPUTE_RESOURCE_JOINT_TESSELLATION_V1', mask.group(1))
        self.assertIn('OPENGPU_COMPUTE_RESOURCE_JOINT_TESSELLATION_GEOMETRY_V1', mask.group(1))
        self.assertIn('OPENGPU_PARAM_TESS_JOINT_GEOMETRY_PROFILE_BASE', uapi)

    def test_controller_sends_retired_receipt_without_duplicate_magic(self):
        source = (ROOT / 'scripts/qualify_native_joint_geometry_live.py').read_text()
        self.assertIn("atomic(session / (stem + '.retired.response'), response)", source)
        self.assertNotIn("b'OGJR0001' + response", source)
        value = held(self.row)
        retired = dict(value, phase='retired', ownerReplay=True, retiredStatus=1, retiredIrq=1,
                       retiredIrqAsserted=False, externalDrained=True, resets=1,
                       resetsBetweenRecords=False, independentImagesRequired=True,
                       clockQualified=False, fpsQualified=False, serviceCycles=5000, writeBusBytes=256)
        payload = receipt_words(value, 'held', 5, 7, self.row)
        self.assertTrue(retired_receipt(retired, payload, 5, 7, self.row).startswith(b'OGJR0001'))

    def test_production_geometry_bodies_are_extracted(self):
        import test_native_mmio_capture as generator
        (ROOT / '.artifacts').mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / '.artifacts') as directory:
            generator.write_bodies(Path(directory))
            for name in ('joint_geometry_profile', 'joint_geometry_submit'):
                body = (Path(directory) / f'native_mmio_{name}_under_test.inc').read_text()
                self.assertIn('opengpu_hw_protected_tessellation_joint_geometry_', body)


if __name__ == '__main__':
    unittest.main()
