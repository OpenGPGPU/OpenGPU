#!/usr/bin/env python3
"""CPU checks for the private ARTI resource host adapter."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

from build_arti_joint_host import (
    BASE, check_replies, checked_model, device_command, device_config, flashsim_objects, poll_interval, register_map,
)
from build_native_flashsim import digest
from prepare_arti_joint_flashsim import model_identity, rtl_hashes
from run_arti_joint_gles import CASES, boot, check_result, check_traffic, client_command


class JointHostTests(unittest.TestCase):
    def test_exact_rtl_list_with_top_first(self):
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp)
            top, ram = rtl / 'GpuHostSystemAxi.sv', rtl / 'SRAM.sv'
            top.touch()
            ram.touch()
            names = rtl / 'filelist.f'
            names.write_text(f'{ram.name}\n{top.name}\n')
            config = device_config(rtl)
            self.assertIn(f'source_files: ["{top}", "{ram}"]', config)
            self.assertIn('width: 640\n', config)
            self.assertIn('height: 480\n', config)
            for other in ('', ram.name + '\n' + ram.name, 'different.sv'):
                names.write_text(f'{top.name}\n{other}\n')
                with self.assertRaises(ValueError):
                    device_config(rtl)

    def test_resource_discovery_is_independent_of_simulator_outputs(self):
        profile = register_map()
        self.assertEqual(len(profile), 121)
        self.assertEqual(profile[0x158], 0x02040810)
        self.assertEqual(profile[0x368], 0x0fbfe7ff)
        self.assertEqual(profile[0x600], 0x474a5006)
        self.assertTrue(all(0 <= addr < 4096 and addr % 4 == 0 for addr in profile))

    def test_guest_rejects_backend_override_before_staging(self):
        with patch.dict(os.environ, GPU_SIM='verilator'), tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with self.assertRaisesRegex(ValueError, 'requires FlashSim'):
                boot(SimpleNamespace(model=root), root)
            self.assertEqual(list(root.iterdir()), [])

    def test_assertion_import_and_generated_sources_must_match(self):
        with tempfile.TemporaryDirectory() as tmp, patch('prepare_arti_joint_flashsim.SHARDS', 1):
            host = Path(tmp)
            rtl, dut = host / 'rtl', host / 'flashsim-dut'
            rtl.mkdir()
            dut.mkdir()
            top = rtl / 'GpuHostSystemAxi.sv'
            top.write_text('module GpuHostSystemAxi; endmodule')
            (rtl / 'filelist.f').write_text(top.name + '\n')
            (dut / 'hw.mlir.top').write_text(top.stem)
            (dut / 'hw.mlir.assertions').write_text('1')
            (dut / 'hw.mlir.assertion-sources.json').write_text(json.dumps(rtl_hashes(rtl)))
            (dut / 'dut.h').write_text('static constexpr int assertion_count = 1;')
            (dut / 'dut_0.cpp').write_text('model')
            (dut / 'generation.json').write_text(json.dumps(model_identity(host)))
            self.assertEqual(checked_model(host, None)[0], dut)
            for path, bad in [(top, 'stale'), (dut / 'hw.mlir.assertions', '0'),
                              (dut / 'hw.mlir.top', 'WrongTop'), (dut / 'dut_0.cpp', 'stale'),
                              (dut / 'dut.h', 'static constexpr int assertion_count = 0;')]:
                original = path.read_text()
                path.write_text(bad)
                with self.subTest(path=path.name), self.assertRaises((ValueError, RuntimeError)):
                    checked_model(host, None)
                path.write_text(original)

    def test_link_only_matching_model_objects(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            header, obj = root / 'dut.h', root / 'dut_0.o'
            header.write_text('header')
            obj.write_bytes(b'object')
            (root / 'native-driver.o').write_bytes(b'standalone')
            receipt = root / 'native-flashsim-build.json'
            files = {'dut.h': digest(header), 'dut_0.cpp': 'source'}
            record = dict(dut_header_sha256=files['dut.h'], dut_sources={'dut_0.cpp': 'source'},
                          objects={'dut_0.o': digest(obj)})
            receipt.write_text(json.dumps(record))
            self.assertEqual(flashsim_objects(root, root, files)[0], [obj])
            for override in [dict(dut_header_sha256='old'), dict(dut_sources={'dut_0.cpp': 'old'}),
                             dict(objects={}), dict(objects={'dut_0.o': 'old'}),
                             dict(objects={**record['objects'], 'native-driver.o': 'other'})]:
                receipt.write_text(json.dumps(dict(record, **override)))
                with self.assertRaises(ValueError):
                    flashsim_objects(root, root, files)

    def test_qmp_matches_physical_addresses_and_values(self):
        def check(*reads):
            replies = [{'QMP': {}}, {'id': 'cap', 'return': {}}, *reads,
                       {'event': 'SHUTDOWN'}, {'id': 'exit', 'return': {}}]
            check_replies(map(json.dumps, replies), {0: 7, 4: 12})

        first = {'id': 0, 'return': f'{BASE:016x}: 0x00000007\r\n'}
        second = {'id': 4, 'return': f'{BASE+4:x}: 0x0000000c'}
        check(second, first)
        for invalid in ([], [second, second], [dict(first, id=4)],
                        [dict(second, id=8)], [dict(second, error='read fault')],
                        [dict(second, **{'return': f'{BASE+4:x}: 0x00000007'})]):
            with self.assertRaises(ValueError):
                check(first, *invalid)

    def test_private_device_outputs(self):
        original = 'libsystem.a.p/hw_misc_arti-rtl.c.o'
        rule = f'cc -Ibuild -MD -MQ {original} -MF {original}.d -o {original} -c ../hw/misc/arti-rtl.c'
        args = device_command([rule], Path('gen'), Path('out'))
        self.assertNotIn(original, ' '.join(args))
        self.assertIn('-Igen/embedded', args)
        self.assertEqual(args[-1], 'out/arti-rtl.c')
        for flag, target in [('-o', 'arti-device.o'), ('-MQ', 'arti-device.o'), ('-MF', 'arti-device.d')]:
            self.assertEqual(args[args.index(flag)+1], 'out/' + target)
        for commands in ([], [rule, rule], [rule.replace('-o ', '@args -o ')]):
            with self.assertRaises(ValueError):
                device_command(commands, Path('gen'), Path('out'))

    def test_boot_timer_preserves_mmio_wakeup_and_irq_polling(self):
        source = """#define ARTI_IRQ_ACTIVE_NS 100000
#define ARTI_IRQ_IDLE_NS 8000000
    if (s->irq_poll_ns != ARTI_IRQ_ACTIVE_NS) {
        s->irq_poll_ns = ARTI_IRQ_ACTIVE_NS;
    }
    arti_update_irqs(s);
    if (before != UINT64_MAX && before == after)
        s->irq_poll_ns = MIN(s->irq_poll_ns * 2, ARTI_IRQ_IDLE_NS);
    else
        s->irq_poll_ns = ARTI_IRQ_ACTIVE_NS;
    arti_irq_wake(s);
    arti_irq_wake(s);
    s->irq_poll_ns = ARTI_IRQ_ACTIVE_NS;
    s->irq_timer = timer_new_ns(QEMU_CLOCK_HOST, arti_irq_timer, s);
"""
        device = poll_interval(source)
        self.assertIn('#define ARTI_IRQ_BOOT_NS 128000000\n#define ARTI_IRQ_ACTIVE_NS 8000000\n', device)
        self.assertIn('s->irq_poll_ns = ARTI_IRQ_BOOT_NS;\n    s->irq_timer = timer_new_ns(', device)
        self.assertIn('else if (s->irq_poll_ns != ARTI_IRQ_BOOT_NS)', device)
        self.assertEqual(device.count('arti_irq_wake(s);'), 2)
        self.assertIn('arti_update_irqs(s);', device)
        self.assertEqual(device.count('s->irq_poll_ns = ARTI_IRQ_ACTIVE_NS;'), 2)
        for changed in ('', source * 2, source.replace('100000', '200000'),
                        source.replace('arti_irq_wake(s);', '', 1), source.replace('timer_new_ns', 'new_timer')):
            with self.assertRaises(ValueError):
                poll_interval(changed)

    def check_client(self, name, lines):
        case = CASES[name]
        output = '\r\n'.join(lines)
        check_result(output, case)
        for line in lines:
            with self.assertRaises(ValueError):
                check_result(output.replace(line, ''), case)
            with self.assertRaises(ValueError):
                check_result(output + '\n' + line, case)
        for other in CASES.values():
            if other != case:
                with self.assertRaises(ValueError):
                    check_result(output, other)
        with self.assertRaises(ValueError):
            check_result(output + '\nopengpu: complete draw=1 status=-1 elapsed_ms=7', case)
        for old, new in [('renderer opengpu', 'renderer llvmpipe'), ('Mesa 22.3.6', 'Mesa 22.3.60'),
                         ('version OpenGL ES 3.', 'version OpenGL ES 2.')]:
            with self.assertRaises(ValueError):
                check_result(output.replace(old, new), case)
        if case.client == 'gl_triangle':
            progress = '\ngl_triangle: context current\ngl_triangle: program linked'
            check_result(output + progress, case)
            for extra in (progress * 2, progress.replace('linked', 'failed'), '\ngl_triangle: program linked'):
                with self.assertRaises(ValueError):
                    check_result(output + extra, case)
        return output

    def test_guest_requires_hardware_completion_and_the_exact_readback_case(self):
        output = self.check_client('blit', [
            'gl_framebuffer_blit: requested OpenGL ES 3.0',
            'gl_framebuffer_blit: renderer opengpu, version OpenGL ES 3.0 Mesa 22.3.6',
            'opengpu: complete framebuffer blit grid=2x1',
            'gl_framebuffer_blit: scissored linear downscale PASS',
            'gl_framebuffer_blit: smoke readback PASS',
        ])
        check_result(output.replace('version OpenGL ES 3.0', 'version OpenGL ES 3.2'), CASES['blit'])
        with self.assertRaises(ValueError):
            check_result(output.replace('grid=2x1', 'grid=1x1'), CASES['blit'])
        with self.assertRaises(ValueError):
            check_result(output.replace('gl_framebuffer_blit: scissored', 'MAD TEMP[0].yygl_framebuffer_blit: scissored'),
                         CASES['blit'])

    def test_guest_serializes_diagnostics_and_preserves_client_status(self):
        case = CASES['blit']
        command = client_command(case).replace('/root/' + case.binary, './' + case.binary)
        with tempfile.TemporaryDirectory() as tmp:
            client = Path(tmp) / case.binary
            for rc in (0, 17):
                client.write_text(f"""#!/bin/sh
printf 'MAD TEMP[0].yy' >&2
echo 'gl_framebuffer_blit: scissored linear downscale PASS'
echo 'yy' >&2
echo 'opengpu: complete framebuffer blit grid=2x1' >&2
exit {rc}
""")
                client.chmod(0o700)
                result = subprocess.run(['/bin/sh', '-c', command], cwd=tmp, text=True,
                                        capture_output=True, env={'TMPDIR': tmp, 'PATH': '/usr/bin:/bin'})
                self.assertEqual(result.returncode, rc)
                self.assertEqual(result.stderr, '')
                self.assertEqual(result.stdout.splitlines(), [
                    'gl_framebuffer_blit: scissored linear downscale PASS', '',
                    'MAD TEMP[0].yyyy', 'opengpu: complete framebuffer blit grid=2x1',
                ])
                self.assertEqual(list(Path(tmp).iterdir()), [client])

    def test_triangle_requires_query_pixels_and_single_native_primitive(self):
        output = self.check_client('triangle', [
            'gl_triangle: requested OpenGL ES 3.2',
            'gl_triangle: renderer opengpu, version OpenGL ES 3.2 Mesa 22.3.6',
            'opengpu: complete native draw target=4x4 samples=1 primitives=1',
            'gl_triangle: GL_ANY_SAMPLES_PASSED true',
            'gl_triangle: glReadnPixels short and exact PASS',
            'gl_triangle: interpolated triangle and guards PASS',
        ])
        for old, new in [('true', 'false'), ('version OpenGL ES 3.2', 'version OpenGL ES 3.1'),
                         ('4x4', '8x8'), ('primitives=1', 'primitives=2'),
                         ('samples=1', 'samples=4')]:
            with self.assertRaises(ValueError):
                check_result(output.replace(old, new), CASES['triangle'])

    def test_texture_requires_its_own_readback_and_clipped_draw(self):
        texture = CASES['texture']
        self.assertIn('/root/opengpu_gl_triangle.bin --offscreen-texture ', client_command(texture))
        output = self.check_client('texture', [
            'gl_triangle: requested OpenGL ES 3.2',
            'gl_triangle: renderer opengpu, version OpenGL ES 3.2 Mesa 22.3.6',
            'opengpu: complete native draw target=4x4 samples=1 primitives=1',
            'gl_triangle: GL_ANY_SAMPLES_PASSED true',
            'gl_triangle: glReadnPixels short and exact PASS',
            'gl_triangle: clipped texture, 8 texels and 8 guards PASS',
        ])
        for old, new in [('4x4', '8x4'), ('8 texels', '4 texels'), ('samples=1', 'samples=4')]:
            with self.assertRaises(ValueError):
                check_result(output.replace(old, new), texture)
        for case in (texture, CASES['triangle']):
            with self.assertRaises(ValueError):
                check_result(output + '\ngl_triangle: interpolated triangle and guards PASS', case)

    def test_indirect_requires_native_completion_and_unchanged_arguments(self):
        output = self.check_client('indirect', [
            'gl_compute_indirect: requested OpenGL ES 3.1',
            'gl_compute_indirect: renderer opengpu, version OpenGL ES 3.2 Mesa 22.3.6',
            'opengpu: complete indirect compute offset=4092 block=2x1x1',
            'gl_compute_indirect: unaligned and truncated arguments rejected PASS',
            'gl_compute_indirect: 12 invocations and guards PASS',
            'gl_compute_indirect: cross-page arguments unchanged PASS',
        ])
        check_result(output.replace('version OpenGL ES 3.2', 'version OpenGL ES 3.1'), CASES['indirect'])
        for old, new in [('version OpenGL ES 3.2', 'version OpenGL ES 3.0'),
                         ('indirect compute', 'direct compute'), ('offset=4092', 'offset=0'),
                         ('block=2x1x1', 'block=1x1x1'), ('12 invocations', '4 invocations')]:
            with self.assertRaises(ValueError):
                check_result(output.replace(old, new), CASES['indirect'])

    def test_gpu_counts_need_five_ordered_native_pairs_and_all_readbacks(self):
        case = CASES['gpu-indirect']
        self.assertIn('/root/opengpu_gl_compute_indirect.bin --gpu-counts ', client_command(case))
        indirect = 'opengpu: complete indirect compute offset=4092 block=2x1x1'
        traces = []
        for phase in range(1, 6):
            traces.extend([f'opengpu: complete direct compute grid={phase}x1x1 block=1x1x1', indirect])
        output = self.check_client('gpu-indirect', [
            'gl_compute_indirect: requested OpenGL ES 3.1',
            'gl_compute_indirect: renderer opengpu, version OpenGL ES 3.2 Mesa 22.3.6',
            'gl_compute_indirect: GPU grid 2x1x3, 12 invocations and guards PASS',
            'gl_compute_indirect: GPU grid 0x1x3, 0 invocations and guards PASS',
            'gl_compute_indirect: GPU grid 2x0x3, 0 invocations and guards PASS',
            'gl_compute_indirect: GPU grid 2x1x0, 0 invocations and guards PASS',
            'gl_compute_indirect: GPU grid 1x2x2, 8 invocations and guards PASS',
            *traces,
        ])
        for old, new in [(indirect, ''), (indirect, traces[0]),
                         ('offset=4092', 'offset=0'), ('grid=3x1x1', 'grid=4x1x1'),
                         ('2x0x3, 0', '2x0x3, 12'), ('1x2x2, 8', '1x2x2, 0'),
                         ('\r\n'.join(traces[:2]), '\r\n'.join(reversed(traces[:2])))]:
            with self.subTest(old=old, new=new), self.assertRaises(ValueError):
                check_result(output.replace(old, new, 1), case)
        # stdout and the driver's stderr arrive separately. The five grid
        # results must be in order even when every fence trace is correct.
        lines = output.splitlines()
        lines[3], lines[4] = lines[4], lines[3]
        with self.assertRaises(ValueError):
            check_result('\n'.join(lines), case)
        with self.assertRaises(ValueError):
            check_result(output + '\ngl_compute_indirect: GPU grid 3x1x1, 6 invocations and guards PASS', case)

    def test_each_client_needs_its_own_bus_traffic(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / 'device.log'
            read, write = b'AXI-R m_axi\n', b'AXI-W m_axi\n'
            earlier = read + write
            log.write_bytes(earlier + write + read)
            check_traffic(log, len(earlier))
            for current in (b'', read, write, read + write + b'ARTI AXI write response timeout'):
                log.write_bytes(earlier + current)
                with self.assertRaises(ValueError):
                    check_traffic(log, len(earlier))


if __name__ == '__main__':
    unittest.main()
