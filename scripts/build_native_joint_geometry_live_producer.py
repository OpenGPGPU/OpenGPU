#!/usr/bin/env python3
import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PRODUCER = 'userspace/tests/native_joint_geometry_live_flow.c'
FRAME = 'driver/opengpu_native_frame.c'
SOURCE_NAMES = (
    PRODUCER, FRAME,
    'scripts/build_native_joint_geometry_live_producer.py',
    'scripts/native_joint_geometry_live_kernel.c',
    'scripts/native_joint_geometry_live_bridge.h',
    'scripts/native_sample_live_transport.h',
    'scripts/test_native_mmio_capture.py',
    'scripts/test_native_submit.py',
    'driver/opengpu_native_frame.h',
    'driver/opengpu_native_frame_abi.h',
    'driver/opengpu_hw.c',
    'driver/opengpu_device.h',
    'driver/opengpu_scheduler.c',
    'driver/opengpu_admission.c',
    'driver/opengpu_native_submit.c',
    'driver/tests/opengpu_native_submit_fixture.c',
    'driver/tests/opengpu_native_submit_fixture.h',
    'driver/tests/opengpu_native_mmio_fixture.inc',
    'driver/tests/opengpu_joint_drm_inputs.inc',
)


def producer_sources():
    return tuple(ROOT / name for name in SOURCE_NAMES)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description='Build the synthetic private geometry live producer.')
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    output = args.build.resolve()
    output.mkdir(parents=True, exist_ok=True)
    binary = output / 'native-joint-geometry'
    with tempfile.TemporaryDirectory(prefix='joint-geometry-mmio-') as temporary:
        generated = Path(temporary)
        runpy.run_path(str(ROOT / 'scripts/test_native_mmio_capture.py'))['write_bodies'](generated)
        flags = ['-D_POSIX_C_SOURCE=200809L', '-std=c11', '-O1', '-UNDEBUG',
                 '-Wall', '-Wextra', '-Werror', '-Wno-unused-function']
        if args.sanitize:
            flags += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
        includes = [generated, ROOT / 'driver', ROOT / 'driver/tests',
                    ROOT / 'driver/tests/private_snapshot_stubs',
                    ROOT / 'driver/tests/mmu_stubs', ROOT / 'driver/tests/compute_submit_stubs']
        compiler = shlex.split(os.environ.get('CC', 'cc'))
        commands, objects, dependency_files = [], [], []
        for unit in (PRODUCER, FRAME):
            obj = output / (Path(unit).stem + '.o')
            dependencies = obj.with_suffix('.d')
            command = [*compiler, *flags, *['-I' + str(path) for path in includes],
                       '-MMD', '-MF', str(dependencies), '-c', str(ROOT / unit), '-o', str(obj)]
            subprocess.run(command, cwd=ROOT, check=True)
            commands.append(command)
            objects.append(obj)
            dependency_files.append(dependencies)
        link_flags = ['-fsanitize=address,undefined'] if args.sanitize else []
        link = [*compiler, *link_flags, *map(str, objects), '-o', str(binary)]
        subprocess.run(link, cwd=ROOT, check=True)
        commands.append(link)
        generated_hashes = {path.name: digest(path) for path in sorted(generated.iterdir())}
    sources = {name: digest(ROOT / name) for name in SOURCE_NAMES}
    for dependencies in dependency_files:
        makefile = dependencies.read_text().replace('\\\n', ' ')
        for name in shlex.split(makefile.split(':', 1)[1]):
            candidate = Path(name)
            if not candidate.is_absolute():
                candidate = ROOT / candidate
            if candidate.is_relative_to(ROOT) and not candidate.is_relative_to(generated):
                path = candidate.resolve(strict=True)
                sources[path.relative_to(ROOT).as_posix()] = digest(path)
    receipt = dict(schema='opengpu-synthetic-joint-geometry-producer-build-v1',
                   sources=sources, generated=generated_hashes, commands=commands, sanitize=args.sanitize,
                   executable=str(binary), executable_sha256=digest(binary))
    (output / 'producer-build.json').write_text(json.dumps(receipt, indent=2) + '\n')
    print('Synthetic private geometry producer compiled; Mesa=false GPU=false')


if __name__ == '__main__':
    main()
