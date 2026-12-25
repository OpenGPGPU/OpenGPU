#!/usr/bin/env python3
"""Prepare the assertion-enabled GSS7/GJP6 resource host for ARTI."""
import argparse
from pathlib import Path
import subprocess
import sys

from arti_flashsim import check_environment
from build_native_flashsim import digest, write_json
from compute_owner_protocol import strict_json
from native_graphics_uniform_oracle import require
from native_sample_owner_controller import regular
from prepare_joint_geometry_rtl import ROOT, SRAM, emit_joint_rtl, sram_models
from qualify_native_product_compiled import TOP, simulation_inputs
from qualify_native_product_flashsim import generated_sources, verify_flashsim_sources

SHARDS = 128


def rtl_hashes(rtl):
    inputs, _ = simulation_inputs(rtl)
    return {str(path): digest(regular(path)) for path in inputs}


def model_identity(host):
    dut = host / 'flashsim-dut'
    rtl = rtl_hashes(host / 'rtl')
    require(regular(dut / 'hw.mlir.top').read_text().strip() == TOP and
            regular(dut / 'hw.mlir.assertions').read_text().strip() == '1' and
            strict_json(regular(dut / 'hw.mlir.assertion-sources.json')) == rtl,
            'FlashSim did not import this host and its assertion sources')
    return dict(rtl=rtl, generated=generated_sources(dut, SHARDS))


def generate(host, flashsim):
    check_environment()
    rtl = host / 'rtl'
    verify_flashsim_sources(flashsim, rtl)
    inputs = rtl_hashes(rtl)
    dut = host / 'flashsim-dut'
    dut.mkdir()
    command = ('from pathlib import Path; import sys; from flashsim.compile import compile_file; '
               'm = compile_file(Path(sys.argv[1]), Path(sys.argv[2]), frontend="circt", '
               'assertions=True, split=int(sys.argv[3])); '
               'print("module", m.name, "clocked observations", len(m.assertions))')
    subprocess.run([sys.executable, '-B', '-u', '-c', command, rtl / (TOP + '.sv'), dut / 'dut.h',
                    str(SHARDS)], cwd=flashsim, check=True)
    identity = model_identity(host)
    require(identity['rtl'] == inputs, 'RTL changed during FlashSim generation')
    # The imported list can also contain clocked prints. Count assertions
    # from the verified model header, which excludes those print actions.
    print('Emitted assertions', identity['generated']['assertions'])
    write_json(dut / 'generation.json', identity)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True, help='new host directory inside .artifacts')
    parser.add_argument('--firtool', type=Path, required=True)
    parser.add_argument('--sram-source', type=Path, default=ROOT / SRAM)
    parser.add_argument('--flashsim', type=Path, required=True)
    args = parser.parse_args()
    check_environment()
    host = args.output.resolve()
    require(host.is_relative_to(ROOT / '.artifacts'), 'use a private host under .artifacts')
    flashsim = args.flashsim.resolve(strict=True)
    regular(flashsim / 'flashsim/compile.py')
    emit_joint_rtl(host, args.firtool.resolve(strict=True), sram_models(args.sram_source.resolve(), 'HEAD'),
                   '--joint-geometry-resource-bounds', advanced_blend=True)
    generate(host, flashsim)


if __name__ == '__main__':
    main()
