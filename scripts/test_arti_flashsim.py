#!/usr/bin/env python3
"""Backend selection checks. No guest, RTL build or external workspace required."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from arti_flashsim import require_flashsim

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
                       'run_arti_gpu', 'bake_gtk_debian_image', 'run_gtk_coverage_guest'):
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

    def test_invalid_binary_is_not_accepted(self):
        self.normal.write_bytes(b'GpuHostSystemAxiDut')
        self.normal.chmod(0o755)
        with self.assertRaises(ValueError):
            require_flashsim(self.normal)


if __name__ == '__main__':
    unittest.main()
