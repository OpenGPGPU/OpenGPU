#!/usr/bin/env python3
"""Build an assertion-enabled checked joint geometry replay executor from source."""
import argparse
import fcntl
import json
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys

from build_native_flashsim import digest
from compute_owner_protocol import strict_json
from generate_owner_verilator import FLAGS
from native_graphics_uniform_oracle import require
from native_joint_geometry_live_oracle import profile_words
from native_sample_owner_controller import regular
from native_sample_owner_protocol import profile_bytes
from owner_resource_contract import (SAMPLE_JOINT_GEOMETRY_PROFILE, SAMPLE_JOINT_DITHER_PROFILE,
                                     SAMPLE_JOINT_BUFFER_PROFILE, SAMPLE_JOINT_BOUNDS_PROFILE)
from prepare_owner_executor import DEFAULT_DEPENDENCIES, driver_files
from qualify_native_product_compiled import TOP, hierarchy_control, hierarchy_plan, simulation_inputs, tree_hashes, write_json

ROOT = Path(__file__).resolve().parents[1]
SRAM = 'depends/asap7_sram_0p0'
DRIVER = (*driver_files('native'), 'scripts/native_verilator_initial_time.hpp')
INCLUDES = tuple(name for name in DEFAULT_DEPENDENCIES if not name.startswith('scripts/flashsim_native/'))
RTL_SOURCES = ('build.sbt', 'project', 'src/main', SRAM,
               'src/test/scala/opengpu/system/TessellationNativeHostElaborationSpec.scala',
               'src/test/scala/opengpu/system/PrepareOwnerResourceImageFloatHost.scala',
               'src/test/scala/opengpu/testutil/GraphicsTestResolution.scala')
GENERATION = 'opengpu-gjp5-verilator-generation-v1'
EXECUTOR = 'opengpu-gjp5-verilator-executor-v1'
LOCK = '.gjp5-verilator-executor.lock'
PREFIX = 'V' + TOP


def git(*args, cwd=ROOT):
    return subprocess.check_output(['git', *args], cwd=cwd)


def check_source(revision):
    require(isinstance(revision, str) and re.fullmatch(r'[0-9a-f]{40}', revision), 'invalid GJP5 source revision')
    sources = (*RTL_SOURCES, *DRIVER, *INCLUDES)
    status = subprocess.run(['git', 'diff', '--quiet', revision, '--', *sources], cwd=ROOT)
    require(status.returncode == 0 and not git('ls-files', '--others', '--exclude-standard', '--', *sources),
            'GJP5 RTL or native driver sources differ from the recorded revision')


def sram_models(repository, revision):
    pin = git('ls-tree', revision, SRAM).split()[2].decode()
    return b'\n\n'.join(git('show', f'{pin}:generated/verilog/srambank_64x4x{width}_6t122.v',
                           cwd=repository).rstrip() for width in (32, 64)) + b'\n\n'


def driver_makefile(target, sample_transport=False, ordered_dither=False, fragment_buffers=False, resource_bounds=False):
    path = target / 'driver-time.mk'
    name = Path(DRIVER[0]).stem
    header = shlex.quote(str(ROOT / DRIVER[-1]))
    # The fallback defines one external function. Verilator's global -CFLAGS
    # also reach all generated and runtime objects.
    flags = ' -DOPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE=1' if sample_transport else ''
    if ordered_dither:
        require(sample_transport, 'ordered dither requires the sample driver')
        flags += ' -DOPENGPU_OWNER_ORDERED_DITHER_STAGE=1'
    if fragment_buffers:
        require(ordered_dither, 'fragment buffers require the ordered dither driver')
        flags += ' -DOPENGPU_OWNER_FRAGMENT_BUFFERS_STAGE=1'
    if resource_bounds:
        require(fragment_buffers, 'resource bounds require the fragment buffer driver')
        flags += ' -DOPENGPU_OWNER_RESOURCE_BOUNDS_STAGE=1'
    path.write_text(f'{name}.o: private CPPFLAGS += -include {header}{flags}\n')
    return path


def bounded(command, memory_mib, timeout, log):
    print(f'{log.stem} … {log}', flush=True)
    with log.open('xb') as stream:
        result = subprocess.run([sys.executable, '-B', str(ROOT / 'scripts/run_owner_bounded.py'),
                                 '--memory-mib', str(memory_mib), '--timeout-seconds', str(timeout),
                                 '--', *command], cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT)
    require(result.returncode == 0, f'{log.stem} failed with status {result.returncode}. See {log}')


def prepare(out, firtool, sram, jobs, build_memory_mib, verilation_memory_mib, *,
            advanced_blend=False, sample_transport=False, joint_sample_inputs=False, ordered_dither=False,
            resource_bounds=False, fragment_buffers=False, build_timeout_seconds=None):
    require(out.is_relative_to(ROOT / '.artifacts'), 'GJP5 output must be inside this checkout’s .artifacts')
    require(jobs > 0 and min(build_memory_mib, verilation_memory_mib) > 0,
            'C++ jobs and verification memory limits must be positive')
    fragment_buffers = fragment_buffers or resource_bounds
    ordered_dither = ordered_dither or fragment_buffers
    joint_sample_inputs = joint_sample_inputs or ordered_dither
    sample_transport = sample_transport or joint_sample_inputs
    advanced_blend = advanced_blend or sample_transport
    if build_timeout_seconds is None:
        build_timeout_seconds = 14400 if advanced_blend else 6800
    require(build_timeout_seconds > 0, 'C++ build timeout must be positive')
    revision = git('rev-parse', 'HEAD').decode().strip()
    check_source(revision)
    sram_source = sram_models(sram, revision)
    driver = {str(ROOT / name): digest(regular(ROOT / name)) for name in DRIVER}
    include = {ROOT / name: digest(regular(ROOT / name)) for name in INCLUDES}
    out.mkdir(parents=True)

    firrtl, rtl = out / 'host.fir', out / 'rtl'
    host_profile = ('--joint-geometry-resource-bounds' if resource_bounds else
                    '--joint-geometry-fragment-buffers' if fragment_buffers else
                    '--joint-geometry-ordered-dither' if ordered_dither else
                    '--joint-geometry-sample-inputs' if joint_sample_inputs else
                    '--joint-geometry-samples' if sample_transport else
                    '--compact-joint-geometry-advanced-blend' if advanced_blend else
                    '--compact-joint-geometry-checked-textures')
    heap = '-J-Xmx6g' if advanced_blend else '-J-Xmx4g'
    bounded(['sbt', '-batch', heap, '-J-XX:ActiveProcessorCount=4', '-Dopengpu.productQualification=0',
             'Test / runMain opengpu.system.PrepareProtectedJointOwnerHost '
             + json.dumps(str(firrtl)) + ' ' + host_profile],
            16384 if advanced_blend else 12288, 900, out / 'elaboration.log')
    bounded([str(firtool), str(firrtl), '-format=fir', '--mlir-disable-threading', '--split-verilog', f'-o={rtl}',
             '--lowering-options=disallowLocalVariables,disallowPackedArrays',
             '--enable-layers=Verification,Verification.Assert'],
            16384 if advanced_blend else 10240, 900, out / 'lowering.log')
    firrtl.unlink()
    macro_file = rtl / 'NativeFourEngineSramModels.sv'
    with macro_file.open('xb') as stream:
        stream.write(sram_source)
    with (rtl / 'filelist.f').open('a') as sources:
        sources.write(macro_file.name + '\n')
    inputs, directories = simulation_inputs(rtl)
    rtl_hashes = tree_hashes(rtl)
    target = out / 'verilator'
    target.mkdir()
    model = target / 'model'
    control = target / 'hierarchy.vlt'
    filelist = target / 'inputs.f'
    control.write_text(hierarchy_control(hierarchy_plan(rtl_hashes, 'fp32')))
    filelist.write_text(''.join(json.dumps(str(path)) + '\n' for path in inputs))

    cxxflags = ['-I', str(ROOT / 'scripts')]
    sdk_flags, ldflags = [], []
    compiler = shutil.which('c++')
    if sys.platform == 'darwin':
        compiler = subprocess.check_output(['xcrun', '--find', 'clang++'], text=True).strip()
        sdk_flags = ['-isysroot', subprocess.check_output(['xcrun', '--show-sdk-path'], text=True).strip()]
        cxxflags.extend(sdk_flags)
        ldflags = ['-LDFLAGS', shlex.join(['-Wl,-ld_classic', *sdk_flags])]
    make = shutil.which('gmake') or shutil.which('make')
    verilator = shutil.which('verilator')
    require(make and compiler and verilator, 'Verilator, GNU Make and a C++ compiler are required')
    driver_flags = driver_makefile(target, sample_transport, ordered_dither, fragment_buffers, resource_bounds)
    inputs_hashes = {path: digest(regular(path)) for path in (filelist, control, driver_flags)}

    with (target / LOCK).open('xb') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        bounded([verilator, *FLAGS, '--top-module', TOP, '--prefix', PREFIX, '--Mdir', str(model),
                 '-F', str(filelist), str(control), '--exe', '-o', 'native_product_driver',
                 '-CFLAGS', shlex.join(cxxflags), *ldflags, *('-I' + str(path) for path in directories),
                 str(ROOT / DRIVER[0])], verilation_memory_mib, 3600 if advanced_blend else 1800, out / 'verilation.log')
        generated = tree_hashes(model)
        require(f'{PREFIX}.h' in generated and f'{PREFIX}.mk' in generated and
                any(name.endswith('.cpp') for name in generated), 'Verilator did not generate a usable GJP5 model')
        generation = target / 'generation.json'
        write_json(generation, dict(schema=GENERATION, head=revision, top=TOP, rtl=str(rtl), advanced_blend=advanced_blend,
                                    sample_transport=sample_transport, joint_sample_inputs=joint_sample_inputs,
                                    ordered_dither=ordered_dither, resource_bounds=resource_bounds, fragment_buffers=fragment_buffers,
                                    rtl_sha256=rtl_hashes, driver_sha256=driver, model_sha256=generated))

        command = [make, '-C', str(model), '-f', f'{PREFIX}.mk', '-f', str(driver_flags), f'-j{jobs}',
                   'CXX=' + compiler, 'OPT_FAST=-O1', 'OPT_SLOW=-O0', 'OPT_GLOBAL=-O1']
        if sdk_flags:
            command.append('CXXFLAGS=' + shlex.join(sdk_flags))
        bounded(command, build_memory_mib, build_timeout_seconds, out / 'compile.log')
        binary = regular(model / 'native_product_driver')
        profile = target / 'profile.json'
        bounded([str(binary), '--probe-joint-geometry-profile', str(profile)], 4096, 180, out / 'probe.log')
        checked = profile_words(strict_json(regular(profile)), checked_textures=True, advanced_blend=advanced_blend,
                                sample_transport=sample_transport, joint_sample_inputs=joint_sample_inputs,
                                ordered_dither=ordered_dither, resource_bounds=resource_bounds, fragment_buffers=fragment_buffers)
        receipt = dict(schema=EXECUTOR, backend='verilator', head=revision, executable=str(binary),
                       executable_sha256=digest(binary), generation_sha256=digest(generation), profile_sha256=digest(profile))
        if sample_transport:
            sample = target / 'sample-profile.json'
            bounded([str(binary), '--probe-sample-profile', str(sample)], 4096, 180, out / 'sample-probe.log')
            sample_profile = strict_json(regular(sample))
            owner = (SAMPLE_JOINT_BOUNDS_PROFILE if resource_bounds else
                     SAMPLE_JOINT_BUFFER_PROFILE if fragment_buffers else
                     SAMPLE_JOINT_DITHER_PROFILE if ordered_dither else SAMPLE_JOINT_GEOMETRY_PROFILE)
            profile_bytes(sample_profile, owner_profile=owner)
            require(tuple(row['value'] for row in sample_profile['registers']) == tuple(value for _, value in checked.registers),
                    'joint and sample probes observed different auxiliary registers')
            receipt['sample_profile_sha256'] = digest(sample)
        check_source(revision)
        require(rtl_hashes == tree_hashes(rtl), 'GJP5 RTL changed during compilation')
        identities = inputs_hashes | include | {Path(path): sha for path, sha in driver.items()} | {
            model / name: sha for name, sha in generated.items()}
        require(all(digest(regular(path)) == sha for path, sha in identities.items()),
                'GJP5 Verilator build input changed during compilation')
        write_json(target / 'executor.json', receipt)
    profile_name = 'GJP6' if joint_sample_inputs else 'GJP5'
    print(f'Verified {profile_name} discovery from {binary}', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--firtool', type=Path, required=True)
    parser.add_argument('--sram-source', type=Path, default=ROOT / SRAM)
    parser.add_argument('--jobs', type=int, default=2)
    parser.add_argument('--build-memory-mib', type=int, default=24576,
                        help='C++ compile and link memory limit (default 24576)')
    parser.add_argument('--verilation-memory-mib', '--generation-memory-mib', type=int, default=49152,
                        help='Verilator model generation memory limit (default 49152)')
    parser.add_argument('--build-timeout-seconds', type=int,
                        help='C++ compile and link timeout (default 6800, or 14400 for advanced blend)')
    parser.add_argument('--advanced-blend', action='store_true')
    parser.add_argument('--sample-transport', action='store_true',
                        help='enable GSS6 and checked GJP5 on the 640x480 dual-CU model')
    parser.add_argument('--joint-sample-inputs', action='store_true',
                        help='enable GSS6 and GJP6 joint sample inputs on the 640x480 dual-CU model')
    parser.add_argument('--ordered-dither', action='store_true',
                        help='enable GSS7 with GJP6, joint sample inputs and advanced blend')
    parser.add_argument('--fragment-buffers', action='store_true',
                        help='enable GNP1 fragment storage and counters on the GSS7/GJP6 model')
    parser.add_argument('--resource-bounds', action='store_true',
                        help='enable compute and graphics bounds on the GSS7/GJP6 fragment buffer model')
    args = parser.parse_args()
    prepare(args.output.resolve(), args.firtool.resolve(strict=True), args.sram_source.resolve(strict=True),
            args.jobs, args.build_memory_mib, args.verilation_memory_mib, advanced_blend=args.advanced_blend,
            sample_transport=args.sample_transport, joint_sample_inputs=args.joint_sample_inputs,
            ordered_dither=args.ordered_dither, fragment_buffers=args.fragment_buffers, resource_bounds=args.resource_bounds,
            build_timeout_seconds=args.build_timeout_seconds)


if __name__ == '__main__':
    main()
