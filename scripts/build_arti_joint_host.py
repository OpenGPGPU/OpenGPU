#!/usr/bin/env python3
"""Attach ARTI to an existing two-CU GSS7/GJP6 FlashSim resource build.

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
import subprocess
import sys

from arti_flashsim import check_environment, require_flashsim
from build_arti_native_compute_model import arti_config, check_guest_memory
from build_native_flashsim import digest
from compute_owner_protocol import strict_json
from native_graphics_uniform_oracle import require
from native_joint_geometry_live_oracle import SAMPLE_INPUT_PROFILE
from native_sample_owner_controller import regular
from owner_resource_contract import SAMPLE_JOINT_RESOURCE_WORDS
from prepare_arti_joint_flashsim import SHARDS, model_identity
from qualify_native_product_flashsim import Runner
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


def register_map():
    # Compare the device against the fixed two-CU resource contract, including
    # auxiliary registers outside the contiguous discovery blocks.
    values = {word['address']: word['value'] for word in SAMPLE_JOINT_RESOURCE_WORDS}
    values.update((0x600 + 4 * i, word) for i, word in enumerate(SAMPLE_INPUT_PROFILE))
    values.update({0: 0x47550002, 0x60: 0x3fee80f9, 0x68: 0x160, 0x320: 1048576, 0x158: 0x02040810})
    require(len(values) == 121, 'incomplete two-CU GSS7/GJP6 resource contract')
    return values


def check_inputs(identities):
    for path, expected in identities.items():
        require(digest(regular(path)) == expected, f'changed FlashSim input: {path}')


def flashsim_objects(build, dut, files):
    # Link only the generated model objects. Exclude the standalone driver's
    # main(), cached libraries and unrelated objects in the build directory.
    receipt = strict_json(regular(build / 'native-flashsim-build.json'))
    shards = {name: value for name, value in files.items() if name != 'dut.h'}
    require(shards and receipt.get('dut_sources') == shards and
            receipt.get('dut_header_sha256') == files['dut.h'],
            'compiled FlashSim model differs from generated sources')
    objects = [build / (Path(name).stem + '.o') for name in sorted(shards)]
    hashes = receipt.get('objects')
    require(isinstance(hashes, dict) and {path.name for path in objects} == set(hashes),
            'incomplete or unexpected FlashSim objects')
    identities = {path: hashes[path.name] for path in objects}
    identities[dut / 'dut.h'] = files['dut.h']
    check_inputs(identities)
    return objects, identities


def checked_model(host, reshard_tool):
    dut = host / 'flashsim-dut'
    identity = model_identity(host)
    require(strict_json(regular(dut / 'generation.json')) == identity,
            'generated FlashSim model or its RTL changed')
    model = identity['generated']
    if reshard_tool:
        dut = host / 'resharded'
        runner = Runner(host, False, reshard_tool, shards=SHARDS, reshard=dut,
                        reshard_tool=reshard_tool, two_cu_vga=True)
        model = runner.checked_reshard(model)['derived']
    return dut, model['files']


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
    # Each model tick runs under QEMU's global lock. Keep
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


def link(dut, objects, qemu_build, generated, out, identities):
    embedded = generated / 'embedded'
    # This host exposes a test-only invalidation channel. The guest uses AXI.
    adapter = embedded / 'arti_rtl_model.cpp'
    text = adapter.read_text()
    for assignment in ['io_jointTessellationGeometryInvalidate_valid = 0;',
                       'io_jointTessellationGeometryInvalidate_bits_lineAddress = 0;',
                       'io_jointTessellationGeometryInvalidateDone_ready = 1;']:
        require(assignment in text, 'missing ARTI tie-off: ' + assignment)
    wrapper = out / 'arti_rtl_model.o'
    subprocess.run(['c++', '-std=gnu++17', '-O1', '-fPIC', '-DOPENGPU_FLASHSIM_ARTI',
                    '-I', ROOT / 'scripts/flashsim_native', '-I', dut, '-I', embedded,
                    '-DARTI_MODEL_IDLE_GRACE=4', '-c', adapter, '-o', wrapper], check=True)
    archive = out / 'libarti_rtl_model.a'
    subprocess.run(['ar', 'rcs', archive, wrapper, *objects], check=True)
    check_inputs(identities)

    (out / 'arti-rtl.c').write_text(poll_interval((generated / 'qemu/arti-rtl.c').read_text()))
    commands = subprocess.check_output(['ninja', '-C', qemu_build, '-t', 'commands', 'qemu-system-aarch64'],
                                       text=True).splitlines()
    subprocess.run(device_command(commands, generated, out), cwd=qemu_build, check=True)
    binary = out / 'qemu-system-aarch64'
    subprocess.run([sys.executable, ROOT / 'scripts/link_arti_model.py', archive, binary,
                    '--qemu-build', qemu_build, '--device-object', out / 'arti-device.o'], check=True)
    return require_flashsim(binary)


def build_host(host, arti, qemu_build, firmware, dtc, out, reshard_tool=None):
    check_environment()
    build, rtl = host / 'executor', host / 'rtl'
    with regular(build / '.native-flashsim-build.lock').open('rb') as lock:
        fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
        dut, files = checked_model(host, reshard_tool)
        objects, identities = flashsim_objects(build, dut, files)
        values = register_map()
        config = device_config(rtl)
        regular(arti / 'src/arti/cli.py')
        out.mkdir(parents=True, exist_ok=False)
        yaml, generated = out / 'arti.yaml', out / 'generated'
        yaml.write_text(config)
        env = dict(os.environ, PYTHONPATH=str(arti / 'src'), PYTHONDONTWRITEBYTECODE='1')
        subprocess.run([sys.executable, '-m', 'arti.cli', 'generate', yaml, '--output', generated],
                       cwd=out, env=env, check=True)
        binary = link(dut, objects, qemu_build, generated, out, identities)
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
    parser.add_argument('--host', type=Path, required=True, help='prepare_arti_joint_flashsim.py output with executor/')
    parser.add_argument('--reshard-tool', type=Path, help='verify and use host/resharded with this FlashSim checkout')
    parser.add_argument('--arti', type=Path, required=True)
    parser.add_argument('--qemu-build', type=Path, required=True)
    parser.add_argument('--firmware', type=Path, required=True)
    parser.add_argument('--dtc', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True, help='new private model directory')
    args = parser.parse_args()
    build_host(args.host.resolve(strict=True), args.arti.resolve(strict=True), args.qemu_build.resolve(strict=True),
               args.firmware.resolve(strict=True), args.dtc.resolve(strict=True), args.output.resolve(),
               args.reshard_tool.resolve(strict=True) if args.reshard_tool else None)


if __name__ == '__main__':
    main()
