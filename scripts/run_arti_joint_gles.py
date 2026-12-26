#!/usr/bin/env python3
"""Run focused offscreen GLES cases on a private ARTI Debian disk copy."""
import argparse
from dataclasses import dataclass
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import tempfile
import time

from arti_flashsim import require_flashsim
from compute_owner_protocol import strict_json
from link_arti_model import digest
from native_graphics_uniform_oracle import require
from qmp_screendump import command, recv

ROOT = Path(__file__).resolve().parents[1]
FILES = ('gpu_drv.ko', 'opengpu_dri.so', 'libdrm.so.2', 'libEGL.so.1', 'libGLESv2.so.2',
         'libgbm.so.1', 'libglapi.so.0', 'libexpat.so.1', 'libffi.so.8',
         'libwayland-client.so.0', 'libwayland-server.so.0')


@dataclass(frozen=True)
class Case:
    client: str
    minor: int
    completions: tuple[str, ...]
    results: tuple[str, ...]
    options: str = ''
    args: str = ''

    @property
    def binary(self):
        return f'opengpu_{self.client}.bin'


INDIRECT = 'indirect compute offset=4092 block=2x1x1'
CASES = {
    'blit': Case('gl_framebuffer_blit', 0, ('framebuffer blit grid=2x1',),
                 ('scissored linear downscale PASS', 'smoke readback PASS'), options='OPENGPU_GL_BLIT_SMOKE=1'),
    'triangle': Case('gl_triangle', 2, ('native draw target=4x4 samples=1 primitives=1',),
                     ('GL_ANY_SAMPLES_PASSED true', 'glReadnPixels short and exact PASS',
                      'interpolated triangle and guards PASS'), args='--offscreen'),
    'texture': Case('gl_triangle', 2, ('native draw target=4x4 samples=1 primitives=1',),
                    ('GL_ANY_SAMPLES_PASSED true', 'glReadnPixels short and exact PASS',
                     'clipped texture, 8 texels and 8 guards PASS'), args='--offscreen-texture'),
    'indirect': Case('gl_compute_indirect', 1, (INDIRECT,),
                     ('unaligned and truncated arguments rejected PASS', '12 invocations and guards PASS',
                      'cross-page arguments unchanged PASS')),
    'gpu-indirect': Case(
        'gl_compute_indirect', 1,
        tuple(marker for phase in range(1, 6)
              for marker in (f'direct compute grid={phase}x1x1 block=1x1x1', INDIRECT)),
        ('GPU grid 2x1x3, 12 invocations and guards PASS',
         'GPU grid 0x1x3, 0 invocations and guards PASS',
         'GPU grid 2x0x3, 0 invocations and guards PASS',
         'GPU grid 2x1x0, 0 invocations and guards PASS',
         'GPU grid 1x2x2, 8 invocations and guards PASS'),
        args='--gpu-counts'),
}


def check_result(output, case):
    lines = output.splitlines()
    # client_command collects stderr separately. Check both streams in
    # order without assuming that a readback line follows its fence line.
    prefixes = tuple(f'{item.client}:' for item in CASES.values())
    request, renderer, *results = (line for line in lines if line.startswith(prefixes))
    require(request == f'{case.client}: requested OpenGL ES 3.{case.minor}', 'unexpected GLES request')
    version = re.fullmatch(re.escape(case.client) + r': renderer opengpu, version OpenGL ES '
                           r'3\.([012]) Mesa 22\.3\.6(?: .*)?', renderer)
    require(version and int(version[1]) >= case.minor, 'unexpected GL renderer or version')
    # gl_triangle writes these two step() diagnostics to the deferred
    # stderr stream. Only accept the exact pair after all readbacks.
    if case.client == 'gl_triangle' and results[-2:] == ['gl_triangle: context current', 'gl_triangle: program linked']:
        results = results[:-2]
    require(results == [f'{case.client}: {marker}' for marker in case.results],
            'unexpected GLES readback sequence')
    completions = [line for line in lines if line.startswith('opengpu: complete ')]
    require(completions == ['opengpu: complete ' + marker for marker in case.completions],
            'unexpected GPU completion sequence')


def check_traffic(log, offset):
    # Each case runs synchronously. Exclude discovery and earlier clients.
    with log.open('rb') as stream:
        stream.seek(offset)
        debug = stream.read()
    require(b'AXI-R m_axi' in debug and b'AXI-W m_axi' in debug and b'ARTI AXI write' not in debug,
            'missing ARTI bus traffic or failed AXI write during GLES case')


def client_command(case):
    # SSH may interleave packets from stderr (including shader dumps) and
    # stdout in the middle of a result line. Send both over one channel in
    # sequence, preserving diagnostics and the actual client exit status.
    return f"""set -eu
err=$(mktemp)
trap 'rm -f "$err"' EXIT
rc=0
env -i PATH=/usr/bin:/bin HOME=/root LD_LIBRARY_PATH=/root LIBGL_DRIVERS_PATH=/root \\
  OPENGPU_TRACE_DRAWS=1 OPENGPU_FENCE_TIMEOUT_MS=1800000 {case.options} /root/{case.binary} {case.args} 2>"$err" || rc=$?
printf '\\n'
cat "$err"
exit "$rc"
"""


def guest_test(proc, port, guest, cases, log):
    def ssh(script, timeout):
        require(proc.poll() is None, 'QEMU exited before guest command')
        return subprocess.run([ROOT / 'scripts/gtk_coverage_guest.exp', port, str(timeout), script],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=timeout + 30)

    start = time.monotonic()
    deadline = start + 600
    while time.monotonic() < deadline:
        if ssh('systemctl is-active --quiet opengpu-sync.service', 20).returncode == 0:
            break
        time.sleep(5)
    else:
        raise RuntimeError('Debian guest module sync timed out')
    print(f'Debian guest module sync ready after {time.monotonic() - start:.1f} s', flush=True)

    files = dict.fromkeys((*FILES, *(case.binary for case in cases)))
    checks = '\n'.join(f'{digest(guest / name)}  {name}' for name in files)
    result = ssh(f"""set -eu
cd /root
test "$(uname -m)" = aarch64
test -s /etc/debian_version
cat /etc/debian_version
uname -r
sha256sum -c - <<'FILES'
{checks}
FILES
test ! -d /sys/module/gpu_drv
/root/load_opengpu.sh
test -c /dev/dri/card0
test -c /dev/dri/renderD128
""", 600)
    print(result.stdout, flush=True)
    result.check_returncode()
    require('OPENGPU DRM PASS' in result.stdout and 'stride=2560 mode=640x480' in result.stdout
            and 'executors=2' in result.stdout, 'expected the dual-CU 640x480 DRM device')
    for case in cases:
        offset = log.stat().st_size
        start = time.monotonic()
        result = ssh(client_command(case), 3900)
        print(result.stdout, flush=True)
        result.check_returncode()
        check_result(result.stdout, case)
        check_traffic(log, offset)
        label = f'{case.client} {case.args}'.strip()
        print(f'ARTI Debian GLES 3.{case.minor} {label} readback PASS in {time.monotonic() - start:.1f} s',
              flush=True)
    # SSH closes during power-down. Require serial confirmation and a clean
    # process exit, independently of the test command and its markers.
    ssh('sync && /sbin/poweroff -f', 120)
    require(proc.wait(timeout=120) == 0, 'QEMU failed during guest power-down')


def add_indirect_client(work, guest):
    # ARTI stages a fixed list of clients. Add this example to the disposable
    # modules ISO and check its hash inside Debian just like the built-in ones.
    binary = CASES['indirect'].binary
    original = work / 'opengpu-modules.iso'
    updated = work / 'with-indirect.iso'
    subprocess.run(['xorriso', '-abort_on', 'FAILURE', '-indev', original, '-outdev', updated,
                    '-volid', 'OPENGPU', '-map', guest / binary, '/' + binary, '-commit', '-end'],
                   check=True, timeout=120)
    updated.replace(original)


def boot(args, work):
    model = args.model
    binary = require_flashsim(model / 'qemu-system-aarch64')
    for name in ('qemu-system-aarch64', 'guest.dtb'):
        metadata = strict_json(model / (name + '.json'))
        require(digest(model / name) == metadata['output_sha256'], f'changed ARTI input: {name}')
    kernel = args.linux_build / 'arch/arm64/boot/Image'
    shutil.copyfile(args.disk, work / 'guest.qcow2')
    env = dict(os.environ, ARTI_DIR=str(args.arti), ARTI_WORK=str(work), TMPDIR=str(work),
               LINUX_BUILD=str(args.linux_build), INTEGRATION_CONFIG=str(model / 'arti.yaml'),
               DRIVER_KO=str(args.guest / FILES[0]), DRIVER_MANIFEST=str(args.guest / 'gpu_drv.deps'),
               OPENGPU_USERSPACE_DIR=str(args.guest), OPENGPU_AUTO_DISPLAY='0',
               OUTPUT=str(work / 'cloud-init.iso'), MODULES_ISO=str(work / 'opengpu-modules.iso'))
    subprocess.run(['bash', args.arti / 'examples/linux_arti_driver/build_cloudinit.sh'],
                   env=env, check=True, timeout=180)
    if any(CASES[name].binary == CASES['indirect'].binary for name in args.case):
        add_indirect_client(work, args.guest)
    # Keep the same RAM, vCPU and machine parameters as the DTB dump. With
    # virtio-mmio the last attached block device becomes /dev/vda.
    argv = [binary, '-machine', 'virt', '-accel', 'tcg', '-cpu', 'cortex-a53',
            '-smp', '2', '-m', '2048M', '-L', args.firmware, '-nodefaults', '-display', 'none',
            '-monitor', 'none', '-serial', 'file:serial.log', '-qmp', 'stdio', '-dtb', model / 'guest.dtb',
            '-global', 'virtio-mmio.force-legacy=false']
    for drive, image in [('opengpu', 'opengpu-modules.iso'), ('cidata', 'cloud-init.iso'), ('hd0', 'guest.qcow2')]:
        fmt = 'qcow2' if drive == 'hd0' else 'raw,read-only=on'
        argv.extend(['-drive', f'if=none,file={image},id={drive},format={fmt}',
                     '-device', f'virtio-blk-device,drive={drive}'])
    argv.extend(['-device', 'virtio-keyboard-device', '-device', 'virtio-tablet-device',
                 '-netdev', 'user,id=net0,restrict=on,hostfwd=tcp:127.0.0.1:0-:22',
                 '-device', 'virtio-net-device,netdev=net0', '-kernel', kernel,
                 '-append', 'root=/dev/vda1 console=tty0 console=ttyAMA0 rw rootwait cma=768M@0x60000000 '
                 'systemd.mask=opengpu-boot-display.service systemd.mask=systemd-resolved.service '
                 'systemd.mask=systemd-networkd-wait-online.service systemd.mask=boot-efi.mount'])
    control, stdio = socket.socketpair()
    control.settimeout(60)
    with control, stdio, control.makefile('rb') as stream, (work / 'device.log').open('w') as log:
        with subprocess.Popen(argv, cwd=work, stdin=stdio, stdout=stdio, stderr=log,
                              env=dict(env, ARTI_MODEL_DEBUG='1', ARTI_DISPLAY_REFRESH_HZ='0')) as proc:
            stdio.close()
            try:
                require('QMP' in recv(stream), 'missing QMP greeting')
                command(control, stream, 'qmp_capabilities')
                network = command(control, stream, 'human-monitor-command', {'command-line': 'info usernet'})
                port, = re.findall(r'TCP\[HOST_FORWARD\]\s+\d+\s+127\.0\.0\.1\s+(\d+)\s+\S+\s+22\b',
                                   network['return'])
                guest_test(proc, port, args.guest, [CASES[name] for name in args.case], work / 'device.log')
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=15)
                    except subprocess.TimeoutExpired:
                        proc.kill()
    console = (work / 'serial.log').read_text(errors='replace')
    require('Power down' in console and 'Kernel panic' not in console, 'missing clean guest power-down')
    require(b'ARTI AXI write' not in (work / 'device.log').read_bytes(), 'ARTI AXI write failed')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--arti', type=Path, required=True)
    parser.add_argument('--linux-build', type=Path, required=True)
    parser.add_argument('--firmware', type=Path, required=True)
    parser.add_argument('--model', type=Path, required=True, help='build_arti_joint_host.py output')
    parser.add_argument('--guest', type=Path, required=True, help='driver and Mesa staging directory')
    parser.add_argument('--disk', type=Path, required=True, help='offline ARTI Debian ARM64 qcow2 image')
    parser.add_argument('--case', choices=tuple(CASES), action='append',
                        help='repeat to run multiple cases in one guest (default: blit)')
    args = parser.parse_args()
    args.case = args.case or ['blit']
    if len(set(args.case)) != len(args.case):
        parser.error('duplicate GLES case')
    for key, value in vars(args).items():
        if isinstance(value, Path):
            setattr(args, key, value.resolve(strict=True))
    temporary = ROOT / '.artifacts'
    temporary.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='arti-gles-', dir=temporary) as name:
        work = Path(name)
        try:
            boot(args, work)
        except Exception:
            for log in (work / 'serial.log', work / 'device.log'):
                if log.is_file():
                    print(log.read_bytes()[-1200:].decode(errors='replace'))
            raise
    print('ARTI Debian GLES ' + ', '.join(args.case) + ' PASS')


if __name__ == '__main__':
    main()
