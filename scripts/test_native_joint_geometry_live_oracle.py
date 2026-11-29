#!/usr/bin/env python3
from pathlib import Path
import json
import re
import struct
import subprocess
import sys
import tempfile
import unittest

from native_graphics_uniform_oracle import SparseMemory
from native_joint_geometry_live_oracle import (
    GEOMETRY_BASE, MAGIC, PROFILE, TAIL_BASE, WORDS, address, capture, cleanup_checked,
    decode, original_records, owned_writable, profile_words, receipt_words, retired_receipt,
    verify_guards,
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
        (0x240, (0x47515601, 8, 0x0b0a0908, 0x47514f01, 64, 8, 0x01001001, 31)),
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


def held(row):
    detail = [MAGIC, 0x80, 0, 7, row['pass'], row['generation'], 1, 1] + [0] * 38
    return dict(phase='held', record=row['record'], commandId=5, completion=0x18705,
                gnz3=detail, physicalWriteFaults=0, physicalReadFaults=0,
                heldIrq=3, heldIrqAsserted=True, heldLegacyStatus=0, heldStatus=0x22,
                metadataReadBytes=64, heldCompletionDrained=True,
                readOnlyGuards=True, sourceQualificationRequired=True)


def packet(profile_value, row):
    detail = held(row)['gnz3']
    trace = [(1, 0xc4, 5, 0), (1, 0xc8, 15, 0), (1, 0xfc, 512, 0),
             (1, 0x108, 7, 0), (1, 0x10c, row['pass'], 0), (1, 0x110, row['generation'], 0),
             (1, 0x100, 0x474a0200 | (row['domain'] << 1), 0), (1, 0x11c, 1, 0)]
    checks = [(0x124, 0xffffffff, 0x18705)]
    checks += [(address(index), 0xffffffff if index < 8 else 0,
                detail[index] if index < 8 else 0) for index in range(WORDS)]
    data = bytearray(b'OGCAP007' + struct.pack('<QII', 1000000, 16, 5))
    for fmt, rows in (('II', profile_value.discovery), ('QQ', [(0x1000, 0x2000)]),
                      ('IIII', trace), ('III', checks), ('II', [])):
        data.extend(struct.pack('<I', len(rows)))
        for item in rows:
            data.extend(struct.pack('<' + fmt, *item))
    return bytes(data)


class JointGeometryLiveOracle(unittest.TestCase):
    row = {'record': 0, 'domain': 0, 'pass': 11, 'generation': 41}

    @classmethod
    def setUpClass(cls):
        (ROOT / '.artifacts').mkdir(exist_ok=True)

    def test_exact_profile_and_ognp0004_wire(self):
        value = profile_words(profile())
        self.assertEqual(len(value.words), 100)
        self.assertEqual(len(value.registers), 5)
        self.assertEqual(value.packet()[:8], b'OGNP0004')
        self.assertEqual(struct.unpack_from('<I', value.packet(), 8)[0], 100)
        self.assertEqual(tuple(dict(value.words)[0x600 + 4 * index] for index in range(4)), PROFILE)
        wrong = profile()
        wrong['words'][2]['value'] ^= 1 << 22
        with self.assertRaisesRegex(ValueError, 'exact protected geometry profile'):
            profile_words(wrong)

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
        wrong = dict(value, gnz3=value['gnz3'][:45] + [2])
        with self.assertRaisesRegex(ValueError, 'padding'):
            receipt_words(wrong, 'held', 5, 7, self.row)
        changed_detail = retired['gnz3'].copy()
        changed_detail[8] = 1
        changed = dict(retired, gnz3=changed_detail)
        with self.assertRaisesRegex(ValueError, 'changed held GNZ3'):
            retired_receipt(changed, payload, 5, 7, self.row)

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

    def test_cleanup_requires_one_reset_and_actual_revocations(self):
        value = dict(phase='cleanup', ownerCleanupObserved=True, contextCleanupObserved=True,
                     records=3, batches=4, pteClears=20, shootdowns=5, resetCount=1,
                     ramReplaced=False, imagesPreserved=True, externalDrained=True,
                     sourceQualificationRequired=True, clockQualified=False, fpsQualified=False)
        cleanup_checked(value)
        for key, wrong in (('records', 2), ('resetCount', 2), ('ramReplaced', True),
                           ('pteClears', 0), ('shootdowns', 0)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                cleanup_checked(dict(value, **{key: wrong}))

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
            command, _, _ = capture((session / 'record-0.capture').read_bytes(),
                                    expected.discovery, context, rows[0])
            self.assertTrue(0 < command < 256)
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

    def test_controller_recipe_is_synthetic_and_has_no_mesa_mounts(self):
        import qualify_native_joint_geometry_live as controller
        command = controller.docker_command(Path('/joint-out'), 'geometry-test', 30)
        self.assertEqual(command[0], 'docker')
        self.assertEqual(command.count('--name'), 1)
        self.assertFalse(any('mesa' in argument.lower() for argument in command))
        self.assertIn('build_native_joint_geometry_live_producer.py --sanitize', command[-1])
        self.assertIn('exec /joint-out/build/native-joint-geometry /joint-out/profile.bin /joint-out/session',
                      command[-1])

    def test_capture_requires_geometry_kind_and_complete_map(self):
        value = profile_words(profile())
        for domain in range(3):
            row = dict(self.row, domain=domain)
            data = packet(value, row)
            command, regs, writable = capture(data, value.discovery, 7, row)
            self.assertEqual((command, regs[0x100], writable),
                             (5, 0x474a0200 | (domain << 1), [(0x1000, 0x2000)]))
        with self.assertRaisesRegex(ValueError, 'format'):
            capture(b'OGCAP003' + packet(value, self.row)[8:], value.discovery, 7, self.row)
        wrong = bytearray(data)
        wrong[-4:] = struct.pack('<I', 1)
        with self.assertRaisesRegex(ValueError, 'trailing|witnesses|truncated'):
            capture(bytes(wrong), value.discovery, 7, self.row)

    def test_report_kind_and_public_ioctl_exclusion(self):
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
        self.assertNotIn('OPENGPU_SUBMIT_TESSELLATION_JOINT_GEOMETRY', drm)
        self.assertNotIn('OPENGPU_SUBMIT_TESSELLATION_JOINT_GEOMETRY', uapi)
        self.assertNotIn('opengpu_protected_tessellation_joint_geometry_ioctl', submit)
        source = (ROOT / 'driver/opengpu_hw.c').read_text()
        mask = re.search(r'source_flags\s*=\s*gpu->hw\.compute_resource_flags\s*&\s*~\((.*?)\);', source, re.S)
        self.assertIsNotNone(mask)
        self.assertIn('OPENGPU_COMPUTE_RESOURCE_JOINT_TESSELLATION_V1', mask.group(1))
        self.assertIn('OPENGPU_COMPUTE_RESOURCE_JOINT_TESSELLATION_GEOMETRY_V1', mask.group(1))
        self.assertNotIn('OPENGPU_PARAM_TESS_JOINT_GEOMETRY', (ROOT / 'driver/opengpu_drm.h').read_text())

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
