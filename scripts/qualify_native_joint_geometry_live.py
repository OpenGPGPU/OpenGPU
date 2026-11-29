#!/usr/bin/env python3
import argparse
import fcntl
import os
from pathlib import Path
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import uuid

from build_native_flashsim import digest
from build_native_joint_geometry_live_producer import producer_sources
from compute_owner_protocol import strict_json
from native_graphics_uniform_oracle import SparseMemory, require
from native_joint_geometry_live_oracle import (
    RECORDS, capture, cleanup_checked, original_records, owned_writable, profile_words,
    receipt_words, retired_receipt, verify_guards,
)
from native_sample_graphics_controller import wait_cleanup
from native_sample_owner_controller import atomic, regular, wait_file
from owner_process_lifetime import CleanupIncomplete, remove_container, stop_group
from qualify_native_joint_live import build_executor, driver_qualification

ROOT = Path(__file__).resolve().parents[1]
IMAGE = 'sha256:cc860b33283c55bb906f73dbe48621b6dbb4dcce6d65098f7f29550e49459d72'
PRODUCER_SUCCESS = ('SYNTHETIC_PRIVATE_GEOMETRY_DUT_CLEANUP records=3 domains=isoline,triangle,quad '
                    'originalMesa=false held=retired resetCount=1')


def docker_command(directory, name, timeout):
    command = ['docker', 'run', '--rm', '--init', '--pull=never', '--memory=768m',
               '--memory-swap=768m', '--cpus=1', '--network=none', '--read-only', '--name', name,
               '-v', f'{ROOT}:/joint-src:ro', '-v', f'{directory}:/joint-out:rw', '-w', '/joint-src']
    environment = dict(TMPDIR='/joint-out', PYTHONDONTWRITEBYTECODE='1',
                       OPENGPU_NATIVE_HOST_TIMEOUT=str(timeout),
                       ASAN_OPTIONS='detect_leaks=0:halt_on_error=1',
                       UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
    for key, value in environment.items():
        command.extend(('-e', f'{key}={value}'))
    recipe = ('python3 -B scripts/build_native_joint_geometry_live_producer.py --sanitize '
              '--build /joint-out/build && exec /joint-out/build/native-joint-geometry '
              '/joint-out/profile.bin /joint-out/session')
    return [*command, IMAGE, '/bin/bash', '-ec', recipe]


def check_inputs(identities):
    require(all(digest(regular(path)) == value for path, value in identities.items()),
            'synthetic geometry qualification input changed')


def check_producer_build(directory, identities, *, sanitize=True):
    receipt = strict_json(regular(directory / 'build/producer-build.json'))
    require(receipt.get('schema') == 'opengpu-synthetic-joint-geometry-producer-build-v1' and
            receipt.get('sanitize') is sanitize, 'wrong synthetic geometry producer build')
    sources = {path.relative_to(ROOT).as_posix(): digest(path) for path in producer_sources()}
    recorded = receipt.get('sources')
    require(type(recorded) is dict and all(recorded.get(name) == value for name, value in sources.items()),
            'synthetic producer build used different sources')
    bound = {}
    for name, value in recorded.items():
        require(type(name) is str and not Path(name).is_absolute() and '..' not in Path(name).parts,
                'invalid synthetic producer source path')
        path = regular(ROOT / name)
        require(type(value) is str and digest(path) == value, 'synthetic producer dependency changed')
        bound[path] = value
    executable = regular(directory / 'build/native-joint-geometry')
    require(receipt.get('executable_sha256') == digest(executable), 'synthetic producer binary changed')
    identities.update(bound)
    identities.update({path: digest(path) for path in
                       (directory / 'build/producer-build.json', executable)})


def exchange(directory, start, bridge, discovery, identities, timeout):
    session, results = directory / 'session', directory / 'results'
    memory, layout = session / 'union.memory', session / 'original-inputs.json'
    first = session / 'record-0.capture'
    wait_file(directory / 'build/producer-build.json', bridge, None, timeout)
    for path in (layout, memory, first):
        wait_file(path, bridge, None, timeout)
    check_producer_build(directory, identities)
    with SparseMemory(memory) as initial:
        context, rows = original_records(strict_json(layout), initial)
    identities.update({path: digest(path) for path in (layout, memory, first)})
    running = start(memory, results, session)
    commands, retired_records = set(), []
    previous = memory
    try:
        for index, row in enumerate(rows):
            stem = f'record-{index}'
            packet = session / (stem + '.capture')
            if index:
                wait_file(packet, bridge, running, timeout)
                identities[packet] = digest(packet)
            data = packet.read_bytes()
            command, _, writable = capture(data, discovery, context, row)
            require(command not in commands, 'synthetic geometry command identity was reused')
            owned_writable(rows, row, writable)
            commands.add(command)
            held_path = session / (stem + '.held.json')
            wait_file(held_path, bridge, running, timeout)
            held = receipt_words(strict_json(held_path), 'held', command, context, row)
            check_inputs(identities)
            atomic(session / (stem + '.held.response'), b'OGJH0001' + held)
            retired_path = session / (stem + '.retired.json')
            wait_file(retired_path, bridge, running, timeout)
            retired = strict_json(retired_path)
            response = retired_receipt(retired, held, command, context, row)
            trace = regular(session / (stem + '.retire'))
            identities[trace] = digest(trace)
            result = results / (stem + '.memory')
            wait_file(result, bridge, running, timeout)
            identities[result] = digest(result)
            with SparseMemory(previous) as before, SparseMemory(result) as after:
                verify_guards(before, after, rows, row, writable)
            previous = result
            check_inputs(identities)
            atomic(session / (stem + '.retired.response'), b'OGJR0001' + response)
            retired_records.append(retired)
            print(f'Synthetic geometry record {index} retired in {retired["serviceCycles"]} service cycles',
                  flush=True)
        check_inputs(identities)
        atomic(session / 'oracle-authorized.response', b'OGJBA001' + struct.pack('<I', len(rows)))
        wait_cleanup(session / 'cleanup.json', bridge, running, timeout)
        cleanup_checked(strict_json(session / 'cleanup.json'), len(rows))
        require(running.wait(timeout=timeout) == 0, 'DUT rejected synthetic geometry cleanup')
        check_inputs(identities)
        atomic(session / 'final-authorized.response', b'OGJOK001' + struct.pack('<I', len(rows)))
        require(bridge.wait(timeout=timeout) == 0, 'synthetic producer rejected final release')
        return retired_records
    finally:
        stop_group(running)


def run(build, dut, timeout):
    artifact = ROOT / '.artifacts'
    artifact.mkdir(exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix='joint-geometry-live-', dir=artifact))
    name = 'opengpu-joint-geometry-' + uuid.uuid4().hex
    bridge = probe = running = None
    keep = False

    def terminate(_number, _stack):
        raise KeyboardInterrupt('synthetic geometry qualification interrupted')

    previous_sigterm = signal.signal(signal.SIGTERM, terminate)
    try:
        with regular(build / '.native-flashsim-build.lock').open('rb') as lock:
            fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
            executable, identities = driver_qualification(build, dut)
            identities.update({path: digest(path) for path in producer_sources()})
            identities.update({ROOT / name: digest(ROOT / name) for name in
                               ('scripts/qualify_native_joint_geometry_live.py',
                                'scripts/native_joint_geometry_live_oracle.py')})
            env = dict(os.environ, OPENGPU_NATIVE_HOST_TIMEOUT=str(timeout))
            profile = directory / 'profile.json'
            with (directory / 'probe.log').open('xb') as log:
                probe = subprocess.Popen([executable, '--probe-joint-geometry-profile', profile], env=env,
                                         stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
                require(probe.wait(timeout=timeout) == 0, 'protected geometry DUT discovery failed')
            discovery = profile_words(strict_json(regular(profile)))
            atomic(directory / 'profile.bin', discovery.packet())
            (directory / 'session').mkdir()
            identities.update({path: digest(path) for path in (profile, directory / 'profile.bin')})
            with (directory / 'producer.log').open('xb') as log, \
                    (directory / 'executor.log').open('xb') as run_log:
                bridge = subprocess.Popen(docker_command(directory, name, timeout), stdout=log,
                                          stderr=subprocess.STDOUT, start_new_session=True)

                def start(memory, results, session):
                    nonlocal running
                    running = subprocess.Popen(
                        [executable, '--active-joint-geometry-owner-series', memory, results, session,
                         str(RECORDS)], stdout=run_log, stderr=subprocess.STDOUT, env=env,
                        start_new_session=True)
                    return running

                records = exchange(directory, start, bridge, discovery.discovery, identities, timeout)
            lines = (directory / 'producer.log').read_text().splitlines()
            require(lines.count(PRODUCER_SUCCESS) == 1,
                    'synthetic producer did not confirm acknowledged DUT cleanup')
            return records
    except BaseException as error:
        keep = isinstance(error, CleanupIncomplete)
        if bridge is not None and bridge.poll() is None:
            try:
                atomic(directory / 'error', b'synthetic geometry qualification failed; no release authorization\n')
            except (OSError, ValueError):
                pass
        for path in (directory / 'probe.log', directory / 'producer.log', directory / 'executor.log'):
            if path.is_file():
                print(''.join(path.read_text(errors='replace').splitlines(keepends=True)[-15:]),
                      file=sys.stderr, end='')
        raise
    finally:
        try:
            try:
                if running is not None and running.poll() is None:
                    stop_group(running)
            finally:
                try:
                    stop_group(probe)
                finally:
                    try:
                        stop_group(bridge)
                    finally:
                        if bridge is not None:
                            remove_container(name)
        except CleanupIncomplete:
            keep = True
            raise
        finally:
            signal.signal(signal.SIGTERM, previous_sigterm)
            if keep:
                print(f'Retained possibly active synthetic geometry inputs at {directory}', file=sys.stderr)
            else:
                shutil.rmtree(directory)


def main():
    parser = argparse.ArgumentParser(description='Qualify three synthetic private-host geometry records.')
    parser.add_argument('--executor-build', type=Path, required=True)
    parser.add_argument('--dut-dir', type=Path, required=True)
    parser.add_argument('--timeout', type=int, default=900)
    parser.add_argument('--build-only', action='store_true')
    parser.add_argument('--jobs', type=int, default=2)
    parser.add_argument('--shard-opt', choices=('-O0', '-O1', '-O2', '-O3'), default='-O2')
    parser.add_argument('--link-flag', action='append', default=[])
    parser.add_argument('--shared-model', action='store_true')
    args = parser.parse_args()
    require(0 < args.timeout <= 86400 and args.jobs > 0, 'invalid geometry timeout or C++ job count')
    dut = args.dut_dir.resolve(strict=True)
    if args.build_only:
        build_executor(args.executor_build.resolve(), dut, args.jobs, args.shard_opt,
                       args.link_flag, args.shared_model)
        return
    records = run(args.executor_build.resolve(strict=True), dut, args.timeout)
    print('Synthetic Stage A geometry DUT passed three records, physical guards, actual retirement and cleanup; '
          'originalMesa=false clock/FPS=false')


if __name__ == '__main__':
    main()
