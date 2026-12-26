#!/usr/bin/env python3
"""Link a complete partition mapping and measure synthesis setup in OpenROAD."""
import argparse
import json
import math
from pathlib import Path
import re
import shutil
import threading

from map_yosys_partitions import FLOW, SAFE, add_mapping_options, direct_modules, run_bounded
from qualify_joint_host_ppa import CLOCK, IMAGE, MACROS, TOP, check_constraints, delay_ports, setup_groups
from qualify_ppa import constraint_coverage_tcl, sram_macro_gate, synthesis_constraint_gate
from recheck_joint_host_period import find_period, measure, path_reports, period_sdc
from verify_yosys_checkpoint import require, sha, verify


def assembled(mapping, source, abc_direct=()):
    require(json.loads((mapping / 'source.json').read_text()) == source, 'Mapping source differs')
    directory = mapping / 'assembled'
    result = json.loads((directory / 'result.json').read_text())
    require(result.get('abc_direct', []) == direct_modules(abc_direct), 'Direct ABC selection differs')
    count = source['reachable_definitions'] - len(source['synthesis_empty_monitors'])
    require(result['modules'] == count and result['top'] == source['top'] and
            result['checkpoint_sha256'] == source['checkpoint_sha256'], 'Wrong assembled hierarchy')
    path = directory / 'mapped.v'
    require(path.is_file() and not path.is_symlink() and sha(path) == result['mapped_sha256'],
            'Assembled netlist changed')
    return path, result['mapped_sha256']


def check_link(log, top, results):
    require(re.findall(r'(?m)^link_design (\S+)$', log) == [top], 'Missing or repeated design link')
    require(not re.search(r'creating black box|module .* not found|unresolved reference|'
                          r'skipping unexpected instance type|used but has no driver|\[ERROR\b|^ERROR:', log, re.I | re.M),
            'Unresolved instance or failed link')
    # Check both artifacts against ORFS's log before starting a separate STA process.
    digests = {}
    for ext in ('odb', 'sdc'):
        path = results / ('1_synth.' + ext)
        rows = re.findall(r'(?m)^1_synth\s+\.' + ext + r'\s+(?:\d+\s+\d+\s+)?([0-9a-f]{20})\s*$', log)
        require(rows == [sha(path, 'sha1')[:20]], 'Linked artifact differs: ' + ext)
        digests[ext] = sha(path)
    return digests


def checked_area(report, macros):
    require(synthesis_constraint_gate(report, 0)['passed'], 'Incomplete linked constraint coverage')
    require(sram_macro_gate(report, 0, macros)['passed'], 'Wrong linked SRAM master counts')
    areas = re.findall(r'(?m)^OPENGPU_DESIGN_AREA_UM2 (\S+)$', report)
    require(len(areas) == 1 and 0 < float(areas[0]) < math.inf, 'Invalid linked design area')
    return float(areas[0])


def measurements(report, macros, period, limit, probe):
    """Only relax setup on a linked design with complete constraints and the expected SRAMs."""
    area = checked_area(report, macros)
    path_reports(report)

    def checked_probe(target):
        trial = probe(target)
        require(checked_area(trial, macros) == area, 'Linked area changed at trial period')
        return trial

    require(period == int(period) and period > 0, 'Expected a positive whole-ps mapping period')
    target, failed = int(period), None
    if limit is not None:
        target, report, failed = find_period(period, report, limit, checked_probe)
    hz = 10**12 // target
    return dict(setup_slack_ps=setup_groups(report), linked_area_um2=area, sram_instances=macros,
                mapping_period_ps=period, period_ps=target, adjacent_failed_period_ps=failed,
                synthesis_clock_hz=hz, service_cycles_per_frame_at_60_hz=hz // 60)


def link(args):
    def verified():
        return verify(args.qualification, args.rtl, args.source_worktree, args.chipagent_dir)

    source = verified()
    # verify() loads this module from the pinned ChipAgent checkout.
    from chipagent.tools.phys_flow_asap7 import _synthesis_sta_tcl
    manifest = args.qualification / 'manifest.json'
    require(sha(manifest) == source['source_manifest_sha256'], 'Changed source manifest')
    record = json.loads(manifest.read_text())
    top, inputs = source['top'], record['inputs']
    period, clock = inputs['clock_period'], inputs['clock_port']
    macros = source['expanded_sram_instances']
    require(SAFE.fullmatch(top) and inputs['io_delay_percent'] == .25 and
            inputs['cell_vt'] == 'SLVT' and inputs['corner'] == 'TC', 'Unexpected synthesis profile')
    if top == TOP:
        require(clock == CLOCK and macros == MACROS and record['hierarchy_profile']['base_image_id'] == IMAGE,
                'Unexpected joint host clock, macros or tool image')
    ports = delay_ports(args.rtl / (top + '.sv'), clock=clock)
    direct = direct_modules(args.abc_direct)
    mapped, digest = assembled(args.mapping, source, direct)
    origin = args.qualification / 'flow/orfs-work'
    design = origin / 'designs/asap7' / top
    output = args.output
    output.mkdir(parents=True, exist_ok=False)
    results = output / 'results/base'
    results.mkdir(parents=True)
    target = results / '1_2_yosys.v'
    sdc = results / '1_2_yosys.sdc'
    shutil.copyfile(mapped, target)
    shutil.copyfile(design / 'constraint.sdc', sdc)

    def check_inputs():
        require(sha(target) == digest and sha(sdc) == source['sdc_sha256'], 'Changed netlist or input constraints')

    def execute(name, *command):
        mounts = [(origin / 'src' / top, f'designs/src/{top}', 'ro'),
                  (design, f'designs/asap7/{top}', 'ro'), (output / 'results', f'results/asap7/{top}', 'rw')]
        if name == 'sta':
            mounts[-1] = (*mounts[-1][:2], 'ro')
            mounts.append((output / 'sta.tcl', 'linked_sta.tcl', 'ro'))
        log = output / (name + '.log')
        run_bounded([f'--cpus={args.cpus}', f'--memory={args.memory_gib}g', f'--memory-swap={args.memory_gib}g',
                     *[a for host, dest, mode in mounts for a in ('-v', f'{host}:{FLOW}/{dest}:{mode}')],
                     '-w', FLOW, source['tool_image'], *command], log, args.timeout, threading.Event())
        return log.read_text()

    check_inputs()
    prefix = f'results/asap7/{top}/base/1_2_yosys'
    log = execute('link', 'bash', '-lc', 'source /OpenROAD-flow-scripts/env.sh >/dev/null && '
                  f'make -o {prefix}.v -o {prefix}.sdc DESIGN_CONFIG=./designs/asap7/{top}/config.mk synth')
    check_inputs()
    linked = check_link(log, top, results)
    constraints = (results / '1_synth.sdc').read_text()
    check_constraints(constraints, period, writes=1, expected_ports=ports,
                      top=top, clock_port=clock)
    sta = _synthesis_sta_tcl(top, inputs['cell_vt'], inputs['macro_libs'])
    sta += '\nputs "OPENGPU_DESIGN_AREA_UM2 [expr {[rsz::design_area] * 1.0e12}]"\n'
    baseline = sta + constraint_coverage_tcl()
    (output / 'sta.tcl').write_text(baseline)
    report = execute('sta', 'openroad', '-exit', '-no_init', '-no_splash', '-threads', str(args.cpus), 'linked_sta.tcl')

    def probe(target):
        print(f'Checking setup at {target} ps', flush=True)
        trial = period_sdc(constraints, period, target, top=top, clock=clock)
        return measure(results / '1_synth.odb', design, source['tool_image'], sta, trial, target,
                       args.timeout, args.memory_gib, top=top, clock=clock, macros=macros)

    result = measurements(report, macros, period, args.search_limit_ps, probe)
    require((output / 'sta.tcl').read_text() == baseline and check_link(log, top, results) == linked,
            'STA inputs changed')
    require(verified() == source and assembled(args.mapping, source, direct) == (mapped, digest), 'Mapping inputs changed')
    result.update(top=top, input_bits=list(ports.values()).count('input'),
                  output_bits=list(ports.values()).count('output'), source_commit=source['source_commit'],
                  linked_sha256=linked, mapped_sha256=digest, abc_direct=direct,
                  physical_qualified=False, fps_qualified=False,
                  scope='Partitioned synthesis and linked setup only. No RTL equivalence or physical signoff.')
    (output / 'linked.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('qualification', type=Path)
    parser.add_argument('rtl', type=Path)
    parser.add_argument('--mapping', type=Path, required=True)
    add_mapping_options(parser)
    parser.add_argument('--source-worktree', type=Path, required=True)
    parser.add_argument('--chipagent-dir', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--cpus', type=int, default=2)
    parser.add_argument('--memory-gib', type=int, default=8)
    parser.add_argument('--timeout', type=int, default=7200)
    parser.add_argument('--search-limit-ps', type=int,
                        help='If setup fails, retest the same database up to this period with 25%% I/O delays')
    args = parser.parse_args()
    if min(args.cpus, args.memory_gib, args.timeout) < 1:
        parser.error('CPU, memory and timeout must be positive')
    args.qualification, args.output = args.qualification.resolve(), args.output.resolve()
    link(args)


if __name__ == '__main__':
    main()
