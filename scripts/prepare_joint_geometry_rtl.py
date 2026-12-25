"""Elaborate and lower joint host RTL, including the pinned SRAM simulation models."""
import json
from pathlib import Path
import subprocess
import sys

from native_graphics_uniform_oracle import require

ROOT = Path(__file__).resolve().parents[1]
SRAM = 'depends/asap7_sram_0p0'


def git(*args, cwd=ROOT):
    return subprocess.check_output(['git', *args], cwd=cwd)


def sram_models(repository, revision):
    pin = git('ls-tree', revision, SRAM).split()[2].decode()
    return b'\n\n'.join(git('show', f'{pin}:generated/verilog/srambank_64x4x{width}_6t122.v',
                           cwd=repository).rstrip() for width in (32, 64)) + b'\n\n'


def bounded(command, memory_mib, timeout, log):
    print(f'{log.stem} … {log}', flush=True)
    with log.open('xb') as stream:
        result = subprocess.run([sys.executable, '-B', str(ROOT / 'scripts/run_owner_bounded.py'),
                                 '--memory-mib', str(memory_mib), '--timeout-seconds', str(timeout),
                                 '--', *command], cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT)
    require(result.returncode == 0, f'{log.stem} failed with status {result.returncode}. See {log}')


def emit_joint_rtl(out, firtool, sram_source, host_profile, *, advanced_blend):
    out.mkdir(parents=True)
    firrtl, rtl = out / 'host.fir', out / 'rtl'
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
    return rtl
