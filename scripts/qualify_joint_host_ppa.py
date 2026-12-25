#!/usr/bin/env python3
"""Map the full two-CU GSS7/GJP6 resource-bounds host and check linked setup."""
import argparse
from contextlib import contextmanager
import fcntl
import math
import os
from pathlib import Path
import re
import shutil
import struct
import tempfile

from compute_owner_protocol import strict_json
from joint_emitted_components import ports as emitted_ports
from prepare_joint_geometry_rtl import SRAM, emit_joint_rtl, git, sram_models
from qualify_native_joint_geometry_live import (
    SAMPLE_JOINT_RESOURCE_PROFILE, TOP, VERILATOR_LOCK, verilator_qualification,
)
from qualify_native_owner_ppa import ROOT, retire_gate, tool_inputs
from qualify_native_product_compiled import tree_hashes
import qualify_ppa as ppa
from report_ppa_sram_inventory import inventory
from verify_yosys_checkpoint import clean_checkout, sha, verify_image


# The installed Yosys includes the two physical-flow fixes from the source
# tree shared by ebf2d34fa and the gpu-physical-pinned-v1 merge, 1cf33ea3e.
IMAGE = 'sha256:427af679a54eb477b4c2439207f7a700496eeec6fda05a1fd963e066bb11feab'
CLOCK = 'io_s_axi_aclk'
MODELS = 'NativeFourEngineSramModels.sv'
MACROS = {'srambank_64x4x32_6t122': 824, 'srambank_64x4x64_6t122': 606}


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def delay_ports(top, *, clock=CLOCK):
    """Expand the actual emitted port ranges, excluding only the core clock."""
    require(__debug__, 'Port validation requires Python assertions')
    ports = emitted_ports(top, expand_bits=True)
    require(ports.pop(clock, None) == 'input', 'Expected a scalar host clock input')
    return ports


def host_inputs(dut):
    build, rtl = dut / 'verilator', dut / 'rtl'
    _, files, _, _ = verilator_qualification(
        build, rtl, require_advanced_blend=True, ordered_dither=True, fragment_buffers=True,
        resource_bounds=True)
    generation = strict_json(build / 'generation.json')
    return physical_inputs(rtl, generation['head'], generation['rtl_sha256'], files)


def physical_inputs(rtl, revision, hashes, files):
    require((rtl / MODELS).read_bytes() == sram_models(ROOT / SRAM, revision),
            'Unexpected behavioral SRAM models')
    names = [line.strip() for line in (rtl / 'filelist.f').read_text().splitlines()
             if line.strip() and not line.strip().startswith('verification/')]
    emitted = {name: digest for name, digest in hashes.items()
               if name.endswith('.sv') and not name.startswith('verification/')}
    require(len(names) == len(emitted) and set(names) == emitted.keys() and MODELS in names and
            all(Path(name).name == name for name in names), 'Incomplete physical RTL inventory')
    tools = tool_inputs(ROOT)
    for name in ('qualify_joint_host_ppa.py', 'joint_emitted_components.py', 'prepare_joint_geometry_rtl.py',
                 'prepare_joint_geometry_verilator.py', 'run_owner_bounded.py',
                 'qualify_native_joint_geometry_live.py', 'verify_yosys_checkpoint.py'):
        path = ROOT / 'scripts' / name
        tools[str(path)] = sha(path)
    return dict(files=files, tools=tools, emitted=emitted, ports=delay_ports(rtl / (TOP + '.sv')),
                rtl_files=[str(rtl / name) for name in names if name != MODELS])


def rtl_hashes(rtl):
    require(rtl.is_dir() and not rtl.is_symlink() and not any(p.is_symlink() for p in rtl.rglob('*')),
            'Joint emission missing or contains a symbolic link')
    return tree_hashes(rtl)


def emit_for_mapping(dut, firtool, *, replay=False):
    """Only trust RTL we emit now. Rebuild separately when checking a saved mapping."""
    require(dut.is_relative_to(ROOT / '.artifacts') and not dut.is_symlink() and
            (dut.is_dir() if replay else not dut.exists()), 'Use the expected host directory under .artifacts')
    revision = git('rev-parse', 'HEAD').decode().strip()
    firtool = firtool.absolute()

    def source():
        clean_checkout(ROOT, revision)
        sbt = shutil.which('sbt')
        require(sbt and firtool.is_file() and os.access(firtool, os.X_OK), 'Both sbt and firtool must be executable')
        return {str(tool): sha(tool) for tool in (firtool.resolve(), Path(sbt).resolve())}

    def generate(out):
        emitted = emit_joint_rtl(out, firtool, sram_models(ROOT / SRAM, revision),
                                 '--joint-geometry-resource-bounds', advanced_blend=True)
        require(emitted == out / 'rtl', 'Unexpected joint emission path')
        return rtl_hashes(emitted)

    before = source()
    if replay:
        with tempfile.TemporaryDirectory(prefix='joint-replay-', dir=ROOT / '.artifacts') as scratch:
            hashes = generate(Path(scratch) / 'host')
    else:
        hashes = generate(dut)
    rtl = dut / 'rtl'

    def inspect():
        require(source() == before, 'Joint emission tools changed')
        require(not dut.is_symlink() and rtl_hashes(rtl) == hashes, 'Joint RTL differs from fresh emission')
        return physical_inputs(rtl, revision, hashes, dict(source=revision, tools=before, rtl=hashes))

    return inspect


@contextmanager
def input_reader(dut, firtool, *, replay=False):
    if firtool is not None:
        yield emit_for_mapping(dut, firtool, replay=replay)
    else:
        with (dut / 'verilator' / VERILATOR_LOCK).open('rb') as lock:
            fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
            yield lambda: host_inputs(dut)


def written_ps(ps):
    """Predict the pinned OpenSTA write_sdc representation at four decimal places."""
    def single(value):
        return struct.unpack('f', struct.pack('f', value))[0]

    # Each conversion between ps and seconds rounds to single precision.
    unit = single(1e-12)
    return float(f'{single(single(ps * unit) / unit):.4f}')


def check_constraints(sdc, period, *, writes=0, expected_ports=None, top=TOP, clock_port=CLOCK):
    """Check literal constraints or their exact serialization by the pinned image."""
    clock_ps, delay_ps = period, period / 4
    for _ in range(writes):
        clock_ps, delay_ps = written_ps(clock_ps), written_ps(delay_ps)
    clocks = {}
    ports = {}
    for line in sdc.splitlines():
        line = line.strip()
        if not line or line.startswith('#') or line == 'current_design ' + top:
            continue
        clock = re.fullmatch(r'create_clock -name (\w+) -period ([\d.]+)(.*)', line)
        if clock:
            name, value, port = clock.groups()
            require(name not in clocks and float(value) == clock_ps, 'Wrong or duplicated clock')
            clocks[name] = port.strip()
            continue
        delay = re.fullmatch(r'set_(input|output)_delay ([\d.]+) -clock \[get_clocks \{vclk_core_clock\}\]'
                             r' -add_delay \[get_ports \{([^}]+)\}\]', line)
        require(delay and float(delay[2]) == delay_ps, 'Unexpected I/O constraint or exception: ' + line)
        require(delay[3] not in ports and delay[3] != clock_port, 'Duplicate delay or delay on clock port')
        ports[delay[3]] = delay[1]
    require(clocks == {'core_clock': '[get_ports {' + clock_port + '}]', 'vclk_core_clock': ''} and
            set(ports.values()) == {'input', 'output'}, 'Missing host clock or I/O delays')
    if expected_ports is not None:
        require(ports == expected_ports, 'I/O delays do not exactly cover the expected port bits and directions')
    return ports


def setup_groups(report):
    """Require passing max paths in both the internal and virtual I/O groups."""
    groups = re.split(r'(?m)^Path Group:\s*(\S+)\s*$', report)
    require(set(groups[1::2]) == {'core_clock', 'vclk_core_clock'}, 'Missing core or virtual I/O timing')
    slacks = {}
    for group, body in zip(groups[1::2], groups[2::2], strict=True):
        checks = ppa.synthesis_setup_gate(body)
        require(re.findall(r'(?m)^Path Type:\s*(\S+)', body) == ['max'] and
                checks['passed'] and checks['reported_path_groups'] == 1, 'Setup failed for ' + group)
        slacks[group] = min(slacks.get(group, math.inf), *checks['reported_setup_slacks_ps'])
    return slacks


def timing_summary(report, stats, period):
    """Use a period with passing I/O and register paths, never core-only Fmax."""
    slacks = setup_groups(report)
    areas = re.findall(r"(?m)^\s*Chip area for top module '\\"
                       + TOP + r"':\s*(\S+)\s*$", stats)
    require(len(areas) == 1 and 0 < float(areas[0]) < math.inf and 'Area for cell type' not in stats,
            'Missing or incomplete mapped area')
    hz = 10**12 // period
    return dict(period_ps=period, setup_slack_ps=slacks, mapped_area_um2=float(areas[0]),
                synthesis_clock_hz=hz, service_cycles_per_frame_at_60_hz=hz // 60,
                fps_qualified=False)


def checked_manifest(output, inputs):
    manifest = strict_json(output / 'manifest.json')
    if 'source' in inputs['files']:
        require(manifest['commit'] == inputs['files']['source'] and manifest['dirty'] is False,
                'Mapping did not use the clean emission revision')
    profile = manifest['hierarchy_profile']
    require(profile['base_image_id'] == IMAGE and verify_image(profile) == manifest['tool_image_id'],
            'Wrong physical tool image')
    require(manifest['emitted_sha256'] == inputs['emitted'] and
            manifest['inputs']['rtl_files'] == inputs['rtl_files'] and
            manifest['excluded_simulation_models'] == [MODELS] and manifest['expected_sram_macros'] == MACROS,
            'Synthesis inputs differ from the qualified joint host')
    return manifest


def checked_result(output, inputs, period):
    manifest = checked_manifest(output, inputs)
    gate = strict_json(output / 'qualification.json')
    coverage = gate['constraint_coverage']
    require(coverage['image'] == manifest['tool_image_id'] and gate['passed'] is True and
            gate['mapping']['passed'] is True and coverage['passed'] is True and
            coverage['sram_macros']['passed'] is True and coverage['sram_macros']['actual'] == MACROS,
            'Incomplete whole-host mapping, constraints or physical SRAM retention')
    work = output / 'flow/orfs-work'
    sdc = work / 'results/base/1_synth.sdc'
    sta = output / 'flow/synthesis_sta.log'
    require(sha(sdc) == coverage['input_sha256']['sdc'] and sha(sta) == gate['report_sha256'] and
            sha(sdc.with_suffix('.odb')) == coverage['input_sha256']['odb'],
            'Saved database, constraints or timing report changed')
    check_constraints(sdc.read_text(), period, writes=1, expected_ports=inputs['ports'])
    return timing_summary(sta.read_text(), (work / 'reports/base/synth_stat.txt').read_text(), period)


def qualify(dut, output, period, resources, *, firtool=None):
    require(firtool is None or not dut.is_symlink(), 'Use a direct host directory')
    dut = dut.resolve()
    if output is not None:
        output = output.resolve()
        require(output.is_relative_to(ROOT / '.artifacts') and not output.exists() and
                not output.is_relative_to(dut) and not dut.is_relative_to(output),
                'Use a new artifact directory outside the model')
    with input_reader(dut, firtool) as inspect:
        inputs = inspect()
        require(dict(inventory(dut / 'rtl', TOP)) == MACROS, 'Wrong joint host SRAM hierarchy')
        if output is None:
            if firtool is not None:
                require(inspect() == inputs, 'Joint host or physical tools changed during inventory')
            return dict(profile=SAMPLE_JOINT_RESOURCE_PROFILE, source_sram=MACROS,
                        physical_rtl_files=len(inputs['rtl_files']), synthesis_run=False)
        previous = os.environ.get('CHIPAGENT_OPENROAD_IMAGE')
        os.environ['CHIPAGENT_OPENROAD_IMAGE'] = IMAGE
        try:
            try:
                ppa.main([str(dut / 'rtl'), TOP, '--stage', 'synthesis', '--synthesis-engine', 'yosys',
                          '--yosys-preserve-hierarchy', '--clock', CLOCK, '--period-ps', str(period),
                          '--io-delay', '0.25', '--output', str(output),
                          *[item for name, count in MACROS.items()
                            for item in ('--expected-sram-macro', f'{name}={count}')], *resources])
            finally:
                require(inspect() == inputs, 'Joint host or physical tools changed during synthesis')
            return checked_result(output, inputs, period)
        except BaseException:
            retire_gate(output)
            raise
        finally:
            if previous is None:
                del os.environ['CHIPAGENT_OPENROAD_IMAGE']
            else:
                os.environ['CHIPAGENT_OPENROAD_IMAGE'] = previous


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    model = parser.add_mutually_exclusive_group(required=True)
    model.add_argument('--dut', type=Path, help='existing qualified joint executor directory')
    model.add_argument('--emit', type=Path, help='fresh host directory for RTL-only emission from clean source')
    parser.add_argument('--firtool', type=Path, help='firtool executable for --emit')
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument('--check-inputs', action='store_true')
    action.add_argument('--output', type=Path)
    parser.add_argument('--period-ps', type=ppa.positive_integer, default=1000)
    resources = {'timeout': 43200, 'docker-cpus': 6, 'docker-memory-gib': 26,
                 'coverage-timeout': 7200, 'coverage-memory-gib': 24}
    for key, default in resources.items():
        parser.add_argument('--' + key, type=ppa.positive_integer, default=default)
    args = parser.parse_args()
    if (args.emit is None) != (args.firtool is None):
        parser.error('--emit and --firtool must be used together')
    options = [token for key in resources for token in ('--' + key, str(getattr(args, key.replace('-', '_'))))]
    print(qualify(args.dut or args.emit, args.output, args.period_ps, options, firtool=args.firtool))


if __name__ == '__main__':
    main()
