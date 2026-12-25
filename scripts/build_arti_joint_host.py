#!/usr/bin/env python3
"""Attach ARTI to an existing two-CU GSS7/GJP6 Verilator resource build.

Create a separate QEMU and guest DTB. The paused QMP probe checks the device
interface only. Guest driver, rendering and presentation checks are separate.
"""
import argparse
import fcntl
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys

from build_arti_native_compute_model import arti_config, check_guest_memory
from compute_owner_protocol import strict_json, uint
from native_graphics_uniform_oracle import require
from qualify_native_joint_geometry_live import (
    VERILATOR_LOCK, check_inputs, digest, regular, verilator_link_inputs, verilator_qualification,
)
from set_arti_guest_extent import build as build_extent

ROOT = Path(__file__).resolve().parents[1]
BASE = 0x0b000000


def device_config(rtl):
    sources = [rtl / name for name in (rtl / 'filelist.f').read_text().splitlines() if name.strip()]
    require(len(set(sources)) == len(sources) and set(sources) == set(rtl.glob('*.sv')),
            'expected each joint host RTL file exactly once')
    files, = (line for line in arti_config(sources).splitlines() if line.startswith('  source_files:'))
    template = (ROOT / 'driver/gpu_integration_debian.yaml').read_text()
    config, count = re.subn(r'^  source_files:.*$', lambda _: files, template, flags=re.M)
    require(count == 1, 'expected one ARTI source list')
    return config


def register_map(joint, sample):
    def collect(profile, size):
        require(len(profile['words']) == size and len(profile['registers']) == 5,
                'unexpected discovery profile length')
        values = {}
        for row in profile['words'] + profile['registers']:
            offset = uint(row['address'], 12)
            require(offset % 4 == 0 and offset not in values, 'invalid or duplicate MMIO offset')
            values[offset] = uint(row['value'])
        return values

    values = collect(joint, 116)
    # The four GJP6 words follow the shared sample discovery block.
    shared = {k: v for k, v in values.items() if k not in range(0x600, 0x610, 4)}
    require(collect(sample, 112) == shared, 'inconsistent sample and joint MMIO')
    return values


def check_replies(lines, values):
    replies = iter(json.loads(line) for line in lines if line.strip())
    require('QMP' in next(replies, {}), 'missing QMP greeting')
    pending = {'cap', 'exit', *values}
    for reply in replies:
        if 'event' in reply and 'id' not in reply:
            continue
        key = reply.get('id')
        require(type(key) in (int, str) and key in pending and 'return' in reply and 'error' not in reply,
                f'unexpected or failed QMP response: {reply}')
        pending.remove(key)
        if key in values:
            address = BASE + key
            require(isinstance(reply['return'], str), 'expected QMP monitor text')
            word = re.fullmatch(r'([0-9a-fA-F]+):\s*(0x[0-9a-fA-F]+)', reply['return'].strip())
            require(word and int(word[1], 16) == address and int(word[2], 16) == values[key],
                    f'expected {values[key]:#010x} at {address:#x}, got {reply["return"]!r}')
    require(not pending, f'missing QMP replies: {pending}')


def probe(qemu, dtb, values):
    commands = [{'execute': 'qmp_capabilities', 'id': 'cap'}]
    for offset in sorted(values):
        commands.append({'execute': 'human-monitor-command', 'id': offset,
                         'arguments': {'command-line': f'xp /1xw {BASE + offset:#x}'}})
    commands.append({'execute': 'quit', 'id': 'exit'})
    result = subprocess.run([*qemu, '-machine', 'virt', '-dtb', dtb, '-S', '-qmp', 'stdio'],
                            input=''.join(json.dumps(c) + '\n' for c in commands),
                            stdout=subprocess.PIPE, text=True, check=True, timeout=600)
    check_replies(result.stdout.splitlines(), values)


def device_command(commands, generated, out):
    """Reuse the configured QEMU C flags, redirecting the object and depfile."""
    matches = [shlex.split(line) for line in commands if 'hw_misc_arti-rtl.c.o' in line
               and line.rstrip().endswith('/hw/misc/arti-rtl.c')]
    require(len(matches) == 1, 'expected a single ARTI device compilation rule')
    cmd = matches[0]
    require(cmd[-2] == '-c' and cmd.count('-o') == 1 and not any(a.startswith('@') for a in cmd),
            'expected an expanded ARTI compilation rule')
    for flag, name in [('-o', 'arti-device.o'), ('-MQ', 'arti-device.o'),
                       ('-MT', 'arti-device.o'), ('-MF', 'arti-device.d')]:
        if flag in cmd:
            require(cmd.count(flag) == 1, f'ambiguous device flag {flag}')
            cmd[cmd.index(flag) + 1] = str(out / name)
    cmd[-2:] = ['-I' + str(generated / 'embedded'), '-c', str(out / 'arti-rtl.c')]
    return cmd


def poll_interval(source):
    # Each Verilator tick holds QEMU's global lock for milliseconds. Keep
    # polling through boot, but use the short interval only once the guest
    # touches the device. Both MMIO handlers already call arti_irq_wake.
    anchor = '#define ARTI_IRQ_ACTIVE_NS 100000\n'
    init = '    s->irq_poll_ns = ARTI_IRQ_ACTIVE_NS;\n    s->irq_timer = timer_new_ns('
    reset = '    else\n        s->irq_poll_ns = ARTI_IRQ_ACTIVE_NS;\n'
    require(all(source.count(part) == 1 for part in (
                anchor, '#define ARTI_IRQ_IDLE_NS 8000000\n', init, reset,
                'if (s->irq_poll_ns != ARTI_IRQ_ACTIVE_NS) {')) and
            source.count('    arti_irq_wake(s);') == 2,
            'unexpected ARTI IRQ timer policy')
    source = source.replace(anchor, '#define ARTI_IRQ_BOOT_NS 128000000\n#define ARTI_IRQ_ACTIVE_NS 8000000\n')
    source = source.replace(init, init.replace('ARTI_IRQ_ACTIVE_NS', 'ARTI_IRQ_BOOT_NS'))
    return source.replace(reset, reset.replace('else', 'else if (s->irq_poll_ns != ARTI_IRQ_BOOT_NS)'))


def link(build, qemu_build, generated, out, identities):
    include, objects = verilator_link_inputs(build)
    identities.update({path: digest(path) for path in objects})
    embedded = generated / 'embedded'
    # This host exposes a test-only invalidation channel. The guest uses AXI.
    adapter = embedded / 'arti_rtl_model.cpp'
    text = adapter.read_text()
    for assignment in ['io_jointTessellationGeometryInvalidate_valid = 0;',
                       'io_jointTessellationGeometryInvalidateDone_ready = 1;']:
        require(assignment in text, 'missing ARTI tie-off: ' + assignment)
    wrapper = out / 'arti_rtl_model.o'
    subprocess.run(['c++', '-std=gnu++17', '-O1', '-fPIC', '-I', build / 'model', '-I', embedded,
                    '-I', include, '-I', include / 'vltstd', '-DARTI_MODEL_IDLE_GRACE=4',
                    '-c', adapter, '-o', wrapper], check=True)
    archive = out / 'libarti_rtl_model.a'
    shutil.copyfile(objects[0], archive)
    subprocess.run(['ar', 'rcs', archive, wrapper, *objects[1:]], check=True)
    check_inputs(identities)

    (out / 'arti-rtl.c').write_text(poll_interval((generated / 'qemu/arti-rtl.c').read_text()))
    commands = subprocess.check_output(['ninja', '-C', qemu_build, '-t', 'commands', 'qemu-system-aarch64'],
                                       text=True).splitlines()
    subprocess.run(device_command(commands, generated, out), cwd=qemu_build, check=True)
    binary = out / 'qemu-system-aarch64'
    subprocess.run([sys.executable, ROOT / 'scripts/link_arti_model.py', archive, binary,
                    '--qemu-build', qemu_build, '--device-object', out / 'arti-device.o'], check=True)
    return binary


def build_host(host, arti, qemu_build, firmware, dtc, out):
    build, rtl = host / 'verilator', host / 'rtl'
    with regular(build / VERILATOR_LOCK).open('rb') as lock:
        fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
        _, identities, _, _ = verilator_qualification(
            build, rtl, require_advanced_blend=True, ordered_dither=True,
            fragment_buffers=True, resource_bounds=True)
        values = register_map(strict_json(build / 'profile.json'), strict_json(build / 'sample-profile.json'))
        config = device_config(rtl)
        regular(arti / 'src/arti/cli.py')
        out.mkdir(parents=True, exist_ok=False)
        yaml, generated = out / 'arti.yaml', out / 'generated'
        yaml.write_text(config)
        env = dict(os.environ, PYTHONPATH=str(arti / 'src'), PYTHONDONTWRITEBYTECODE='1')
        subprocess.run([sys.executable, '-m', 'arti.cli', 'generate', yaml, '--output', generated],
                       cwd=out, env=env, check=True)
        binary = link(build, qemu_build, generated, out, identities)
        check_inputs(identities)

    qemu = [binary, '-accel', 'tcg', '-cpu', 'cortex-a53', '-smp', '2', '-m', '2048M',
            '-L', firmware, '-nodefaults', '-display', 'none', '-monitor', 'none', '-serial', 'none']
    original, guest = out / 'original.dtb', out / 'guest.dtb'
    subprocess.run([*qemu, '-machine', f'virt,dumpdtb={original}'], check=True, timeout=120)
    # Establish that QEMU maps the optional apertures before advertising
    # either one to Linux. Repeat discovery on the final private DTB.
    probe(qemu, original, values)
    build_extent(original, guest, 640, 480, 2560, dtc, joint_registers=values)
    decoded = subprocess.check_output([dtc, '-I', 'dtb', '-O', 'dts', guest], text=True)
    check_guest_memory(decoded)
    probe(qemu, guest, values)
    print(f'ARTI joint host MMIO matched all {len(values)} registers. Guest execution remains separate.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', type=Path, required=True, help='prepare_joint_geometry_verilator.py output')
    parser.add_argument('--arti', type=Path, required=True)
    parser.add_argument('--qemu-build', type=Path, required=True)
    parser.add_argument('--firmware', type=Path, required=True)
    parser.add_argument('--dtc', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True, help='new private model directory')
    args = parser.parse_args()
    build_host(args.host.resolve(strict=True), args.arti.resolve(strict=True), args.qemu_build.resolve(strict=True),
               args.firmware.resolve(strict=True), args.dtc.resolve(strict=True), args.output.resolve())


if __name__ == '__main__':
    main()
