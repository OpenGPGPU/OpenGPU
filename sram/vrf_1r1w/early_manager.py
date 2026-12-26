"""Build an isolated early-grant copy of the emitted joint manager for the VRF fixture."""

import argparse
from pathlib import Path
import re
import shutil


def require_once(source, pattern, what):
    matches = list(re.finditer(pattern, source, re.MULTILINE))
    if len(matches) != 1:
        raise ValueError(f'Expected exactly one {what} in the joint manager')
    return matches[0]


def specialize(manager, scoreboard):
    # The scoreboard output becomes a grant, valid only inside this manager.
    # Keep the launch and busy update equations and the register file intact.
    logic = re.sub(r'//.*', '', manager)
    # One declaration, the scoreboard port and the gated launch. Additional
    # consumers could observe the changed value when reserve_valid is low.
    if len(re.findall(r'\b_scoreboard_io_reserve_ready\b', logic)) != 3:
        raise ValueError('Unexpected uses of scoreboard ready')
    connections = re.sub(r'\s+', '', logic)
    for fragment in (
        'wire scoreboard_io_reserve_valid = requestValid & (~readValid | moveRead)'
        ' & ~(io_writeback_valid & io_writeback_bits_warpId == requestBits_warpId);',
        'wire launchRead = _scoreboard_io_reserve_ready & scoreboard_io_reserve_valid;',
        '.io_reserve_ready(_scoreboard_io_reserve_ready)',
        '.io_reserve_valid(scoreboard_io_reserve_valid)',
        '.io_reserve_bits_warpId(requestBits_warpId)',
        '.io_release_valid(io_writeback_valid)',
        '.io_release_bits_warpId(io_writeback_bits_warpId)',
    ):
        if connections.count(fragment.replace(' ', '')) != 1:
            raise ValueError(f'Unexpected manager gating or wiring at {fragment}')
    read = require_once(manager, r'^\s*\.io_readEnable\s*\((launchRead)\)', 'register file enable')
    manager = manager[:read.start(1)] + '_scoreboard_io_reserve_ready' + manager[read.end(1):]

    require_once(scoreboard, r'^\s*input\s+\[2:0\]\s+io_reserve_bits_warpId,', '3-bit warp ID')
    if re.findall(r'^\s*reg\s+\[31:0\]\s+busy_(\d+);', scoreboard, re.MULTILINE) != list('01234567'):
        raise ValueError('Expected eight 32-bit busy words')
    require_once(scoreboard, r"^\s*wire\s+\[31:0\]\s+cancelOH\s*=\s*32'h1 << io_cancel_bits_vd;",
                 'cancellation decoder')
    require_once(scoreboard, r'^  wire\s+reserveEnabled\s*=\s*io_reserve_ready_0\s*&\s*'
                 r'io_reserve_valid\s*&\s*io_reserve_bits_writeVd;', 'reservation gate')
    # Replace only the ready equation. Synthesis prunes the disconnected
    # hazard logic. Keep the original release, cancel and reserve updates.
    mux = require_once(scoreboard, r'^  wire\s+io_reserve_ready_0\s*=[^;]+;', 'ready equation')
    grant = Path(__file__).with_name('read_grant.svh').read_text().rstrip()
    scoreboard = scoreboard[:mux.start()] + grant + scoreboard[mux.end():]
    ready = require_once(scoreboard, r'^  assign io_reserve_ready = io_reserve_ready_0;', 'ready output')
    qualified = '  assign io_reserve_ready = io_reserve_ready_0 & io_reserve_valid;'
    scoreboard = scoreboard[:ready.start()] + qualified + scoreboard[ready.end():]
    return manager, scoreboard


def prepare(rtl, out):
    top = 'VectorRegisterManager.sv'
    board = 'VectorRegisterScoreboard.sv'
    manager, scoreboard = specialize((rtl / top).read_text(), (rtl / board).read_text())
    out.mkdir()
    (out / top).write_text(manager)
    (out / board).write_text(scoreboard)
    for name in ('VectorRegisterFile.sv', 'VectorOperandStore.sv', 'L2SramArray_32.sv'):
        shutil.copyfile(rtl / name, out / name)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('rtl', type=Path, help='original emitted joint host RTL directory')
    parser.add_argument('out', type=Path, help='new scratch directory for the five manager sources')
    args = parser.parse_args()
    prepare(args.rtl, args.out)
