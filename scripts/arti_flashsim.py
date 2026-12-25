#!/usr/bin/env python3
"""Check the RTL backend before running an OpenGPU ARTI guest."""
import argparse
import os
from pathlib import Path
import subprocess


def check_environment():
    for key in ('GPU_SIM', 'ARTI_RTL_BACKEND'):
        value = os.getenv(key)
        if value and value != 'flashsim':
            raise ValueError(f'ARTI requires FlashSim. Unset {key}={value} or set {key}=flashsim.')


def require_flashsim(binary, *, extra_symbols=()):
    check_environment()
    binary = Path(binary).resolve(strict=True)
    if not binary.is_file() or not os.access(binary, os.X_OK):
        raise ValueError(f'QEMU is not executable: {binary}')
    # A filename, display-mode.txt or an environment variable can outlive
    # relinking. Require defined code for both ARTI and the FlashSim DUT.
    needed = {b'arti_rtl_model_init', b'arti_rtl_model_read', b'arti_rtl_model_write'}
    needed.update(extra_symbols)
    flashsim = verilator = False
    with subprocess.Popen(['nm', binary], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL) as nm:
        for line in nm.stdout:
            fields = line.split()
            if len(fields) < 3 or fields[-2] not in (b't', b'T', b'w', b'W'):
                continue
            name = fields[-1]
            needed.discard(name.lstrip(b'_'))
            if b'GpuHostSystemAxiDut' in name:
                flashsim = True
            if b'VGpuHostSystemAxi' in name:
                verilator = True
    if nm.returncode or needed or not flashsim or verilator:
        raise ValueError(f'Expected a FlashSim-linked OpenGPU ARTI executable: {binary}')
    return binary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check-env', action='store_true')
    parser.add_argument('candidates', type=Path, nargs='*')
    args = parser.parse_args()
    if args.check_env == bool(args.candidates):
        parser.error('specify --check-env or one or more candidate QEMU binaries')
    try:
        check_environment()
    except ValueError as error:
        parser.error(str(error))
    if args.check_env:
        return
    errors = []
    for path in args.candidates:
        try:
            print(require_flashsim(path))
            return
        except (OSError, ValueError) as error:
            errors.append(str(error))
    parser.error('\n'.join(errors) + '\nRebuild QEMU with FlashSim before starting ARTI.')


if __name__ == '__main__':
    main()
