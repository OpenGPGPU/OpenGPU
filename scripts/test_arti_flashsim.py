#!/usr/bin/env python3
"""Backend selection checks. No guest, RTL build or external workspace required."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from bench_flashsim_arti import flashsim_binary
from arti_flashsim import require_flashsim
from build_arti_compute_flashsim import build_embedded, check_bridge

SCRIPTS = Path(__file__).resolve().parent


class ArtiBackendTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.env = dict(os.environ, ARTI_WORK=temp.name, ARTI_DIR=temp.name,
                        DISPLAY_WORK=temp.name, QEMU_BUILD=temp.name,
                        KERNEL=str(self.root / 'absent-kernel'))
        for name in ('QEMU', 'GPU_SIM', 'ARTI_RTL_BACKEND', 'INTEGRATION_CONFIG'):
            self.env.pop(name, None)
        (self.root / 'examples/linux_arti_driver').mkdir(parents=True)
        self.normal = self.root / 'qemu-system-aarch64'
        self.alternate = self.root / 'qemu-system-aarch64.flashsim'

    def binary(self, target, *symbols, bridge=True):
        names = list(symbols)
        if bridge:
            names += ['arti_rtl_model_init', 'arti_rtl_model_write', 'arti_rtl_model_read']
        source = ''.join(f'void {name}(void) {{}}\n' for name in names) + 'int main(void) { return 99; }\n'
        subprocess.run(['cc', '-x', 'c', '-', '-o', target], input=source, text=True, check=True)

    def reject(self, script, reason, **env):
        result = subprocess.run(['bash', SCRIPTS / (script + '.sh')], env={**self.env, **env},
                                text=True, capture_output=True, cwd=self.root, timeout=15)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn(reason, result.stderr, result.stdout + result.stderr)

    def test_environment_overrides_rejected_before_build_or_boot(self):
        for script in ('bootstrap_arti_debian', 'build_arti_debian_display', 'run_arti_debian',
                       'run_arti_gpu', 'bake_gtk_debian_image', 'run_gtk_coverage_guest',
                       'build_arti_compute_counter_model', 'build_arti_compute_images_model',
                       'build_arti_compute_resources_model', 'build_arti_compute_storage_model',
                       'build_arti_compute_texture_model'):
            for key in ('GPU_SIM', 'ARTI_RTL_BACKEND'):
                with self.subTest(script=script, key=key):
                    self.reject(script, 'ARTI requires FlashSim', **{key: 'verilator'})

    def test_reject_stale_display_record(self):
        (self.root / 'display-mode.txt').write_text('mode=640x480 backend=verilator frag=1\n')
        self.reject('run_arti_debian', 'Display model uses verilator')

    def test_check_linked_code_even_with_explicit_qemu(self):
        self.binary(self.normal, 'VGpuHostSystemAxi_eval')
        self.binary(self.alternate, 'GpuHostSystemAxiDut_tick')
        # Reaching the kernel check proves backend resolution succeeded.
        self.reject('run_arti_debian', 'kernel Image not found')
        self.reject('run_arti_debian', 'Expected a FlashSim-linked', QEMU=str(self.normal))
        self.reject('run_arti_debian', 'kernel Image not found', QEMU=str(self.alternate))

    def test_name_alone_incomplete_or_mixed_models_do_not_qualify(self):
        for names, bridge in [((), True), (('GpuHostSystemAxiDut_tick',), False),
                              (('GpuHostSystemAxiDut_tick', 'VGpuHostSystemAxi_eval'), True)]:
            with self.subTest(names=names):
                self.binary(self.alternate, *names, bridge=bridge)
                self.reject('run_arti_debian', 'Expected a FlashSim-linked', QEMU=str(self.alternate))

    def test_benchmark_needs_the_guest_bridge_and_skip_counters(self):
        symbols = ('GpuHostSystemAxiDut_tick', 'arti_rtl_model_skip_stats')
        self.binary(self.normal, *symbols)
        self.assertEqual(flashsim_binary(self.normal), self.normal.resolve())
        for names, bridge in [(symbols[:1], True), (symbols, False),
                              ((*symbols, 'VGpuHostSystemAxi_eval'), True)]:
            with self.subTest(names=names, bridge=bridge):
                self.binary(self.alternate, *names, bridge=bridge)
                with self.assertRaises(ValueError):
                    flashsim_binary(self.alternate)

    def test_resource_packet_rejects_wrong_model_before_claim(self):
        runner = SCRIPTS / 'qualification/resource_guest_once.py'
        firmware = self.root / 'firmware'
        firmware.mkdir()
        draft = self.root / 'draft.json'
        output, lock = self.root / 'output', self.root / 'lock'
        # The binary must be rejected before the guest profile and DTB are used.
        paths = dict.fromkeys(('kernel', 'initramfs', 'dtc', 'dtb', 'guest_profile'), str(runner))
        paths.update(qemu=str(self.alternate), firmware=str(firmware))
        self.binary(self.alternate, 'VGpuHostSystemAxi_eval')
        for app in ('h7', 'h8'):
            with self.subTest(app=app):
                packet = self.root / app
                draft.write_text(json.dumps(dict(app=app, paths=paths, output=str(output),
                    shared_model_lock=str(lock), outer_max_seconds=5, owned_RSS_cap_bytes=2**28)))
                args = [sys.executable, '-B', runner, '--packet', packet]
                ready = subprocess.run([*args, '--prepare', '--config', draft], check=True,
                                       capture_output=True, text=True, env=self.env)
                index = json.loads(ready.stdout)['index_sha256']
                refused = subprocess.run([*args, '--run', '--approved-sha', index],
                                         capture_output=True, text=True, env=self.env)
                self.assertNotEqual(refused.returncode, 0)
                self.assertIn('Expected a FlashSim-linked', refused.stderr)
                for path in (output, lock, packet / 'CLAIM.json'):
                    self.assertFalse(path.exists())

    def test_invalid_binary_is_not_accepted(self):
        self.normal.write_bytes(b'GpuHostSystemAxiDut')
        self.normal.chmod(0o755)
        with self.assertRaises(ValueError):
            require_flashsim(self.normal)

    def test_compute_bridge_requires_matching_callbacks(self):
        expected, actual = self.root / 'expected.h', self.root / 'actual.h'
        declarations = '''
void arti_rtl_model_init(void);
int arti_rtl_model_write(unsigned addr);
int arti_rtl_model_read(unsigned addr);
typedef int (*arti_mem_read_cb)(unsigned addr);
typedef int (*arti_mem_write_cb)(unsigned addr);
void arti_rtl_model_set_memory_callbacks(arti_mem_read_cb read, arti_mem_write_cb write);
int arti_rtl_model_check_irq(unsigned index);
'''
        expected.write_text(declarations)
        actual.write_text(declarations + 'void arti_rtl_model_tick_n(unsigned n);\n')
        check_bridge(expected, actual)
        for wrong in (declarations.replace('read_cb)(unsigned', 'read_cb)(int'),
                      declarations.replace('int arti_rtl_model_check_irq', '//int arti_rtl_model_check_irq'), ''):
            with self.subTest(wrong=wrong):
                actual.write_text(wrong)
                with self.assertRaises(ValueError):
                    check_bridge(expected, actual)

    def test_compute_build_only_writes_to_private_qemu_staging(self):
        script = self.root / 'build_embedded.sh'
        script.write_text('''set -eu
test "$SKIP_QEMU_REBUILD" = 1
test "$(dirname "$QEMU_SRC")" -ef "$PWD"
touch "$QEMU_SRC/hw/misc/libarti_rtl_model.a"
echo "$QEMU_SRC" > copy-target
''')
        build_embedded(self.root)
        self.assertFalse(Path((self.root / 'copy-target').read_text().strip()).exists())


if __name__ == '__main__':
    unittest.main()
