#!/usr/bin/env python3
"""Build a private FlashSim model and link the configured ARTI QEMU device."""
import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from arti_flashsim import check_environment, require_flashsim

ROOT = Path(__file__).resolve().parents[1]


def check_bridge(expected, actual):
    """Match the QEMU callbacks, allowing extra standalone benchmark functions."""
    def signatures(header):
        lines = re.sub(r'//[^\n]*|/\*.*?\*/', '', header.read_text(), flags=re.S)
        return {''.join(match.split()) for match in re.findall(
            r'\b(?:typedef\s+int|void|int)\s+[^;{}]*?\barti_(?:rtl_model_(?:init|read|write|'
            r'check_irq|set_memory_callbacks)|mem_(?:read|write)_cb)\b[^;{}]*;', lines)}

    wanted = signatures(expected)
    if len(wanted) != 7 or wanted != signatures(actual):
        raise ValueError('FlashSim callback declarations differ from the supplied ARTI device header')


@contextmanager
def build_environment(model):
    # The generated script copies its archive and header into QEMU_SRC even
    # when asked to skip Ninja. Keep both copies off the shared source tree.
    with tempfile.TemporaryDirectory(dir=model) as staging:
        (Path(staging) / 'hw/misc').mkdir(parents=True)
        env = dict(os.environ, QEMU_SRC=staging, SKIP_QEMU_REBUILD='1')
        env.setdefault('FLASHSIM_COMPILE_JOBS', '2')
        yield env


def build_embedded(model):
    with build_environment(model) as env:
        subprocess.run(['bash', model / 'build_embedded.sh'], cwd=model, env=env, check=True)


def main():
    check_environment()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run-dir', type=Path, required=True)
    parser.add_argument('--qemu-build', type=Path, required=True)
    parser.add_argument('--qemu-source', type=Path)
    parser.add_argument('--embedded', type=Path, required=True)
    parser.add_argument('--flashsim', type=Path, default=os.getenv('FLASHSIM_DIR', ROOT.parent / 'FlashSim'))
    args = parser.parse_args()
    out, flashsim = args.run_dir.resolve(strict=True), args.flashsim.resolve(strict=True)
    if not (flashsim / 'flashsim/arti_model.py').is_file():
        parser.error('set FLASHSIM_DIR to a FlashSim checkout with ARTI support')
    rtl, model = out / 'rtl/GpuHostSystemAxi.sv', out / 'model'
    model.mkdir()
    subprocess.run([sys.executable, '-B', '-m', 'flashsim', 'arti-model', rtl, '--frontend', 'circt',
                    '--assertions', '--top', 'GpuHostSystemAxi', '-o', model], cwd=flashsim, check=True)
    check_bridge(args.embedded / 'arti_rtl_model.h', model / 'arti_rtl_model.h')
    build_embedded(model)
    binary = out / 'qemu-system-aarch64'
    cmd = [sys.executable, '-B', ROOT / 'scripts/link_arti_model.py', model / 'libarti_rtl_model.a',
           binary, '--qemu-build', args.qemu_build]
    if args.qemu_source:
        cmd += ['--qemu-source', args.qemu_source]
    subprocess.run(cmd, check=True)
    require_flashsim(binary)


if __name__ == '__main__':
    main()
