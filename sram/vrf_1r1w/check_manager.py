"""Compare both read grants on paired and native vector register storage in FlashSim."""

import argparse
import os
from pathlib import Path
import random
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

from early_manager import prepare


HERE = Path(__file__).resolve().parent
TOP = 'VectorRegisterManager'
REQUEST = ('warpId', 'vs1', 'vs2', 'vd', 'useVs1', 'useVs2', 'useVs2Odd', 'readVd', 'useMask', 'writeVd')
INPUTS = ['reset', 'io_request_valid', *('io_request_bits_' + field for field in REQUEST),
          'io_issue_ready', 'io_writeback_valid', 'io_writeback_bits_warpId', 'io_writeback_bits_vd',
          *(f'io_writeback_bits_data_{i}' for i in range(16)),
          'io_cancel_valid', 'io_cancel_bits_warpId', 'io_cancel_bits_vd']
OUTPUTS = ['io_request_ready', 'io_issue_valid', 'io_issue_bits_request_warpId',
           *(f'io_issue_bits_{operand}Data_{i}' for operand in ('vs1', 'vs2', 'vs2Odd', 'oldVd') for i in range(16)),
           'io_issue_bits_predicateMask']


def build(rtl, work, native):
    from flashsim.compile import compile_file

    # Each source directory supplies its own grant logic. Only the
    # operand stores change here, preserving v0 and the read pipeline.
    work.mkdir()
    for name in [TOP, 'VectorRegisterScoreboard']:
        shutil.copyfile(rtl / f'{name}.sv', work / f'{name}.sv')
    register_file = (rtl / 'VectorRegisterFile.sv').read_text()
    if native:
        register_file, count = re.subn(r'(?m)^([ \t]*)VectorOperandStore(?=\s+\w+\s*\()',
                                       r'\1VectorOperandStore1R1W', register_file)
        if count != 4:
            raise ValueError(f'Expected four operand ports, found {count}')
        for name in ['VectorOperandStore1R1W.sv', 'vrf256x64_model.sv']:
            shutil.copyfile(HERE / name, work / name)
    else:
        for name in ['VectorOperandStore', 'L2SramArray_32', 'NativeFourEngineSramModels']:
            shutil.copyfile(rtl / f'{name}.sv', work / f'{name}.sv')
    (work / 'VectorRegisterFile.sv').write_text(register_file)
    mod = compile_file(work / f'{TOP}.sv', work / 'dut.h', frontend='circt', assertions=True)
    if mod.name != TOP or set(mod.ports) != {'clock', *INPUTS, *OUTPUTS}:
        raise ValueError('Expected the two-CU joint host register manager interface')
    if mod.always.clock != 'clock' or any(mod.signals[name].width > 32 for name in mod.ports):
        raise ValueError('Expected a single clock and ports no wider than 32 bits')
    # CIRCT can represent the paired banks as arrays of registers and 1R1W as firmem.
    memories = [s for s in mod.signals.values() if s.kind in ('reg', 'mem') and s.width == 64 and s.depth == 256]
    if len(memories) != (32 if native else 64):
        raise ValueError(f'Unexpected 256x64 memory count {len(memories)}')
    if native and len(mod.assertions) != 32:
        raise ValueError('Expected a collision check for every 1R1W slice')
    # Drive one row, sample all outputs before the rising edge, then commit that edge.
    lines = ['#include "dut.h"', '#include <iostream>', 'int main() {',
             f'  static {TOP}Dut d;', '  uint32_t x;', '  for (;;) {']
    for i, name in enumerate(INPUTS):
        end = 'return std::cin.eof() ? 0 : 1;' if not i else 'return 1;'
        lines.append(f'    if (!(std::cin >> x)) {end}')
        lines.append(f'    d.{name} = x;')
    lines.append('    d.poke_inputs();')
    for name in OUTPUTS:
        lines.append(f'    d.eval_{name}();')
        lines.append(f'    std::cout << static_cast<uint32_t>(d.{name}) << " ";')
    lines += ['    std::cout << "\\n";', '    d.tick_nba();', '  }', '}']
    (work / 'run.cpp').write_text('\n'.join(lines) + '\n')
    subprocess.run([*shlex.split(os.environ.get('CXX', 'c++')), '-std=c++17', '-O1', 'run.cpp', '-o', 'run'],
                   cwd=work, check=True)
    return work / 'run'


def trace():
    """Predict accepted requests and pre-edge outputs independently of either implementation."""
    rng = random.Random(732)
    rows = {}
    busy = set()
    pending = response = issue = None
    inputs, expected = [], []

    def step(request=None, *, ready=True, write=None, cancel=None, reset=False):
        nonlocal pending, response, issue
        warp, a, b, d, reserve = request or (0, 0, 0, 0, False)
        data = [rng.getrandbits(32) for _ in range(16)] if write else [0] * 16
        pins = [reset, request is not None, warp, a, b, d, 1, 1, 1, not reserve, 1, reserve,
                ready, write is not None, *(write or (0, 0)), *data, cancel is not None, *(cancel or (0, 0))]
        inputs.append(' '.join(str(int(value)) for value in pins))
        if reset:
            pending = response = issue = None
            busy.clear()
            expected.append([])
            return
        if cancel is not None:
            busy.remove(cancel)
        if write is not None:
            busy.discard(write)
            rows[write] = data
        # A full issue queue can hold one more synchronous read, then one waiting request.
        if issue is None or ready:
            next_issue, response = response, None
        else:
            next_issue = issue
        if pending and response is None:
            w, a, b, d, reserve = pending
            registers = (a, b, b + 1, d)
            if (not write or w != write[0]) and all((w, reg) not in busy for reg in (*registers, 0)):
                response = [w, *(lane for reg in registers for lane in rows[w, reg]), rows[w, 0][0] & 65535]
                if reserve:
                    busy.add((w, d))
                pending = None
        expected.append([int(pending is None), int(issue is not None), *(issue or ())])
        if pending is None:
            pending = request
        elif request:
            raise ValueError('Trace tried to change a blocked request')
        issue = next_issue

    def drain():
        for _ in range(4):
            step()
        if pending or response or issue or busy:
            raise ValueError('Trace did not drain')

    step(reset=True)
    for row in range(256):
        step(write=divmod(row, 32))
    # One launch per clock. Each operand uses every legal register across all eight warps.
    for w in range(8):
        for reg in range(32):
            step((w, reg, reg & ~1, (reg + 11) % 32, False), write=((w + 1) % 8, reg))
    drain()
    # Fill both pipeline stages and the input queue. Overwrite the held source and predicate.
    for w in (0, 7, 7):
        step((w, 0, 30, 1, False), ready=False)
    for reg in (0, 31, 30, 1):
        step(ready=False, write=(7, reg))
    drain()
    # Block the second reservation until cancellation. A dependent read then waits
    # for writeback and for a same-warp write to a different register.
    step((3, 1, 2, 31, True))
    step((3, 1, 2, 31, True))
    step()
    step()
    step((3, 31, 2, 4, False), cancel=(3, 31))
    step()
    step()
    step(write=(3, 31))
    step(write=(3, 0))
    drain()
    # Cancelling the same address in a different warp must not clear a
    # dependency. Clearing vs1 still leaves the odd half of vs2 pending.
    step((5, 1, 4, 31, True))
    step((5, 1, 4, 7, True))
    step((4, 1, 4, 7, True))
    step((5, 7, 30, 9, False))
    step(cancel=(4, 7))
    step(cancel=(5, 7))
    step(cancel=(5, 31))
    drain()
    # Only the predicate depends on v0 here.
    step((6, 1, 4, 0, True))
    step((6, 1, 4, 12, False))
    step()
    step(cancel=(6, 0))
    drain()
    # Reset discards a stalled issue, a response, a queued request and a reservation.
    for w in (2, 4, 6):
        step((w, 0, 30, 1, True), ready=False)
    step(reset=True)
    for row in reversed(range(256)):
        w, reg = divmod(row, 32)
        step((w, reg, reg & ~1, 31 - reg, False))
    drain()
    return '\n'.join(inputs) + '\n', expected


def check(executable, inputs, expected):
    output = subprocess.run([executable], input=inputs, stdout=subprocess.PIPE, text=True, check=True)
    lines = output.stdout.splitlines()
    if len(lines) != len(expected):
        raise ValueError(f'Expected {len(expected)} cycles, got {len(lines)}')
    for cycle, (line, want) in enumerate(zip(lines, expected)):
        got = [int(x) for x in line.split()]
        if len(got) != len(OUTPUTS):
            raise ValueError(f'Incomplete output at cycle {cycle}')
        for name, actual, value in zip(OUTPUTS, got, want):
            if actual != value:
                raise ValueError(f'{executable.parent.name} cycle {cycle} {name} = {actual}, expected {value}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('rtl', type=Path, help='emitted joint host RTL directory')
    args = parser.parse_args()
    if os.getenv('FLASHSIM_DIR'):
        sys.path.insert(0, os.environ['FLASHSIM_DIR'])
    inputs, expected = trace()
    scratch = HERE.parents[1] / '.artifacts'
    scratch.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=scratch, prefix='vrf-manager-') as tmp:
        early = Path(tmp) / 'early-rtl'
        prepare(args.rtl, early)
        shutil.copy(args.rtl / 'NativeFourEngineSramModels.sv', early)
        valid = sum(bool(row and row[1]) for row in expected)
        for prefix, rtl in (('', args.rtl), ('early-', early)):
            for store in ('paired', 'native'):
                name = prefix + store
                exe = build(rtl, Path(tmp) / name, store == 'native')
                check(exe, inputs, expected)
                print(f'{name} passed {len(expected)} cycles, {valid} valid issue cycles')


if __name__ == '__main__':
    main()
