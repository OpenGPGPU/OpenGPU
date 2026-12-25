#!/usr/bin/env python3
"""Check another clock period on a completed two-CU synthesis database."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import sys
import tempfile

import qualify_joint_host_ppa as joint
from qualify_joint_host_ppa import CLOCK, MACROS, ROOT, TOP, ppa, require, sha, strict_json
from verify_yosys_checkpoint import check_inputs, clean_checkout, verify_canonical_log, verify_sources


FLOW = '/OpenROAD-flow-scripts/flow'


def period_sdc(source, old, new, *, top=TOP, clock=CLOCK):
    """Scale both clocks and every explicit I/O delay, preserving the port set."""
    ports = joint.check_constraints(source, old, writes=1, top=top, clock_port=clock)
    require(type(new) is int and new > 0, 'Expected a positive period in whole ps')
    require(all(re.fullmatch(r'[A-Za-z_][A-Za-z0-9_$]*(?:\[\d+\])*', name) for name in ports),
            'Unsupported port name in linked SDC')
    lines = [f'current_design {top}',
             f'create_clock -name core_clock -period {new} [get_ports {{{clock}}}]',
             f'create_clock -name vclk_core_clock -period {new}']
    for name, direction in ports.items():
        lines.append(f'set_{direction}_delay {new / 4:.2f} -clock [get_clocks {{vclk_core_clock}}] '
                     f'-add_delay [get_ports {{{name}}}]')
    result = '\n'.join(lines) + '\n'
    require(joint.check_constraints(result, new, top=top, clock_port=clock) == ports, 'Changed linked I/O inventory')
    return result


def path_reports(log):
    """Retain the baseline path identities as well as their reported slacks."""
    paths = re.findall(r'(?ms)^Startpoint: .*?^\s*[-+]?\d+(?:\.\d+)?\s+slack\s+\((?:MET|VIOLATED)\)', log)
    require(len(paths) == log.count('Startpoint:') == log.count('Endpoint:') == log.count('Path Group:') ==
            ppa.synthesis_setup_gate(log)['reported_path_groups'], 'Incomplete linked path report')
    groups = set()
    for path in paths:
        group = re.findall(r'(?m)^Path Group:\s*(\S+)\s*$', path)
        require(len(group) == 1 and re.search(r'(?m)^Endpoint: \S', path)
                and re.findall(r'(?m)^Path Type:\s*(\S+)\s*$', path) == ['max'],
                'Incomplete linked setup path')
        groups.add(group[0])
        slack = ppa.synthesis_setup_gate(path)['reported_setup_slacks_ps'][0]
        # A violated path can print as -0.000 at three decimal places.
        require(math.isfinite(slack) and (slack >= 0 if path.endswith('(MET)') else slack <= 0),
                'Inconsistent linked slack and verdict')
    require(groups == {'core_clock', 'vclk_core_clock'}, 'Expected both core and virtual I/O setup paths')
    return sorted(paths)


def measure(odb, design, image, script, constraints, period, timeout, memory, *,
            baseline=False, top=TOP, clock=CLOCK, macros=None):
    """Each call loads a fresh database with only one set of clocks and delays."""
    # ORFS has already serialized the baseline once. The new trial is literal.
    prior_writes = 1 if baseline else 0
    macros = MACROS if macros is None else macros
    ports = joint.check_constraints(constraints, period, writes=prior_writes, top=top, clock_port=clock)
    base = f'{FLOW}/results/asap7/{top}/base'
    collateral = ['-v', f'{design}/macros:{FLOW}/designs/asap7/{top}/macros:ro'] if macros else []
    with tempfile.TemporaryDirectory(prefix='linked-period-', dir=ROOT / '.artifacts') as tmp:
        scratch = Path(tmp)
        (scratch / 'period.sdc').write_text(constraints)
        (scratch / 'check.tcl').write_text(script + '\nwrite_sdc -digits 4 /trial/expanded.sdc\n'
                                          + ppa.constraint_coverage_tcl())
        command = ['docker', 'run', '--rm', '--pull=never', '--network', 'none',
                   '-v', f'{odb}:{base}/1_synth.odb:ro', *collateral,
                   '-v', f'{scratch}/period.sdc:{base}/1_synth.sdc:ro',
                   '-v', f'{scratch}:/trial', '-w', FLOW, image, 'timeout', str(timeout),
                   'openroad', '-exit', '-no_init', '-no_splash', '/trial/check.tcl']
        report, code, _, _ = ppa.run_odb_check(command, timeout, memory, 'joint-period')
        coverage = ppa.synthesis_constraint_gate(report, code)
        require(coverage['passed'], 'Linked setup coverage failed: ' + (coverage['issues'] or report[-600:]))
        require(ppa.sram_macro_gate(report, code, macros)['passed'], 'Physical SRAM inventory differs')
        actual = (scratch / 'expanded.sdc').read_text()
        joint.check_constraints(actual, period, writes=prior_writes + 1, expected_ports=ports, top=top, clock_port=clock)
        path_reports(report)
        return report


def mapped_files(work):
    """ORFS reports the first 20 hex digits for each generated artifact."""
    results = work / 'results/base'
    logs = work / 'logs/base'
    canonical = '1_1_yosys_canonicalize'
    verify_canonical_log(logs / (canonical + '.log'), results / (canonical + '.rtlil'))
    paths = []
    for stage, extensions in [('1_2_yosys', ('v',)), ('1_synth', ('odb', 'sdc'))]:
        log = logs / (stage + '.log')
        text = log.read_text()
        paths.append(log)
        for ext in extensions:
            data = results / f'{stage}.{ext}'
            matches = re.findall(rf'^{stage}[ \t]+\.{ext}[ \t]+(?:\d+[ \t]+\d+[ \t]+)?([0-9a-f]{{20}})[ \t]*$',
                                 text, re.M)
            require(matches == [sha(data, 'sha1')[:20]], f'ORFS log does not match {data.name}')
            paths.append(data)
    return paths


def check_flow(work, inputs, original):
    """Bind the emitted files, merged synthesis input and original flow parameters."""
    from chipagent.tools.phys_flow_asap7 import _manifest, _rtl_source, _sdc
    design = work / 'designs/asap7' / TOP
    placement = ROOT / 'timing/asap7/compute_unit_sram_macro_placement.tcl'
    require(inputs['macro_placement_tcl'] == str(placement) and
            sha(placement) == sha(design / 'macro_placement.tcl'), 'Macro placement input differs')
    rtl = _rtl_source('', inputs['rtl_files'])
    merged = work / 'src' / TOP / (TOP + '.sv')
    require(hashlib.sha256((rtl + '\n').encode()).hexdigest() == sha(merged), 'Merged host RTL changed')
    parameters = dict(original['parameters'])
    del parameters['macros']
    expected = _manifest(reg_code=rtl, module_name=TOP, image=original['openroad_image'],
                         macro_libs=list(map(Path, inputs['macro_libs'])),
                         macro_lefs=list(map(Path, inputs['macro_lefs'])),
                         macro_placement_tcl=placement, **parameters)
    require(expected == original, 'ChipAgent flow inputs differ')
    require((design / 'constraint.sdc').read_text() ==
            _sdc(TOP, CLOCK, inputs['clock_period'], io_delay_percent=.25), 'Original constraints changed')


def verify_run(run, host):
    """Only replay a completed mapping, including one that missed setup."""
    manifest = joint.checked_manifest(run, host)
    verify_sources(ROOT, manifest['source_sha256'])
    clean_checkout(Path(os.environ.get('CHIPAGENT_DIR', ROOT.parent / 'chipagent')), manifest['chipagent_commit'])
    flow = run / 'flow'
    work = flow / 'orfs-work'
    original = strict_json(flow / 'flow_manifest.json')
    inputs, _ = check_inputs(manifest, original)
    image = manifest['tool_image_id']
    require(original['openroad_image'] == image and inputs['module_name'] == TOP
            and inputs['clock_port'] == CLOCK and inputs['cell_vt'] == 'SLVT'
            and inputs['corner'] == 'TC' and inputs['io_delay_percent'] == .25
            and inputs['output_dir'] == str(flow), 'Unexpected host synthesis profile')
    result = strict_json(run / 'result.json')
    require(result.get('stage') == '1_synth' and result.get('module_name') == TOP
            and result.get('platform') == 'asap7' and result.get('status') in ('success', 'failed')
            and result.get('reproducibility') == original and result.get('cached') is False
            and result.get('output_dir') == str(flow), 'No completed host mapping and linked STA')
    physical = ROOT / joint.SRAM / 'generated'
    names = {physical / folder / f'{master}.{ext}'
             for master in MACROS for folder, ext in [('LIB', 'lib'), ('LEF', 'lef')]}
    hashes = {str(path): sha(path) for path in names}
    require(manifest['macro_sha256'] == hashes and
            all(sorted(inputs['macro_' + ext + 's']) == sorted(str(p) for p in names if p.suffix == '.' + ext)
                for ext in ('lib', 'lef')), 'Original SRAM collateral changed')
    copied = ppa.macro_collateral_inputs(work, TOP, {Path(p).name: h for p, h in hashes.items()})
    require(copied is not None, 'Copied SRAM collateral changed')
    check_flow(work, inputs, original)
    mapped = mapped_files(work)
    require(ppa.mapping_proof(result, run)['passed'], 'Missing or failed synthesis mapping')
    from chipagent.tools.phys_flow_asap7 import _synthesis_sta_tcl
    script = _synthesis_sta_tcl(TOP, 'SLVT', inputs['macro_libs'])
    require((flow / 'synthesis_sta.tcl').read_text() == script, 'Original linked STA script differs')
    stats = work / 'reports/base/synth_stat.txt'
    odb = work / 'results/base/1_synth.odb'
    sdc = odb.with_suffix('.sdc')
    source = sdc.read_text()
    period = inputs['clock_period']
    joint.check_constraints(source, period, writes=1, expected_ports=host['ports'])
    saved = flow / 'synthesis_sta.log'
    paths = path_reports(saved.read_text())
    files = [stats, saved, *mapped, *copied.values(), flow / 'synthesis_sta.tcl', run / 'manifest.json',
             run / 'result.json', flow / 'flow_manifest.json']
    require(all(p.is_file() and not p.is_symlink() and p.resolve().is_relative_to(run) for p in files),
            'Invalid mapping inputs')
    return (dict(odb=odb, image=image, design=work / 'designs/asap7' / TOP, script=script),
            period, source, paths, stats.read_text(), {p: sha(p) for p in files})


def find_period(old, baseline, limit, probe):
    """Relax a failing period on the same mapping, returning measured adjacent endpoints."""
    require(int(old) == old and type(limit) is int and limit >= old,
            'Search needs whole ps and a limit at least as large as the original period')

    def setup(report):
        path_reports(report)
        gate = ppa.synthesis_setup_gate(report)
        return gate['passed'], min(gate['reported_setup_slacks_ps'])

    low, high = int(old), limit
    passed, lo_slack = setup(baseline)
    if passed:
        return low, baseline, None
    require(low < high, 'Original setup failed at the search limit')
    passing = probe(high)
    passed, hi_slack = setup(passing)
    require(passed, 'Setup failed at the search limit')

    # Interpolation only proposes a trial. A change of critical path can
    # change the slope. Bisect after any step that discarded less than half.
    bisect = False
    while high - low > 1:
        span = high - low
        if bisect or hi_slack == lo_slack:
            step = span // 2
        else:
            step = max(1, min(span - 1, math.ceil(-lo_slack * span / (hi_slack - lo_slack))))
        trial = low + step
        report = probe(trial)
        passed, slack = setup(report)
        if passed:
            high, hi_slack, passing = trial, slack, report
        else:
            low, lo_slack = trial, slack
        bisect = high - low > (span + 1) // 2
    return high, passing, low


def recheck(dut, run, period, timeout, memory, *, search=False, firtool=None):
    require(firtool is None or not dut.is_symlink(), 'Use a direct host directory')
    dut, run = dut.resolve(), run.resolve()
    require(run.is_relative_to(ROOT / '.artifacts') and not run.is_relative_to(dut),
            'Use the original mapping directory under .artifacts')
    with joint.input_reader(dut, firtool, replay=True) as inspect:
        host = inspect()
        require(dict(joint.inventory(dut / 'rtl', TOP)) == MACROS, 'Wrong joint host SRAM hierarchy')
        original = verify_run(run, host)
        config, old, source, saved, stats, _ = original
        baseline = measure(**config, constraints=source, period=old, timeout=timeout, memory=memory, baseline=True)
        require(path_reports(baseline) == saved, 'Original linked timing did not reproduce')

        def probe(target):
            trial = period_sdc(source, old, target)
            return measure(**config, constraints=trial, period=target, timeout=timeout, memory=memory)

        extra = {}
        if search:
            period, report, failed = find_period(old, baseline, period, probe)
            extra['adjacent_failed_period_ps'] = failed
        else:
            report = probe(period)
        require(host == inspect() and original == verify_run(run, host),
                'Host or mapping changed during period check')
        summary = joint.timing_summary(report, stats, period)
        return dict(summary, mapping_period_ps=old, scope='Linked synthesis setup on the original mapping',
                    physical_timing_qualified=False, **extra)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--dut', type=Path, required=True)
    parser.add_argument('--firtool', type=Path, help='regenerate and match the original --emit host from source')
    parser.add_argument('--run', type=Path, required=True, help='original joint host synthesis directory')
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument('--period-ps', type=ppa.positive_integer, help='check one period in whole ps')
    target.add_argument('--search-up-to-ps', type=ppa.positive_integer,
                        help='keep a passing original period or relax a miss up to this limit in whole ps')
    parser.add_argument('--timeout', type=ppa.positive_integer, default=7200, help='seconds per OpenROAD run')
    parser.add_argument('--memory-gib', type=ppa.positive_integer, default=24)
    args = parser.parse_args()
    sys.path.insert(0, os.environ.get('CHIPAGENT_DIR', str(ROOT.parent / 'chipagent')))
    print(json.dumps(recheck(args.dut, args.run, args.period_ps or args.search_up_to_ps, args.timeout,
                             args.memory_gib, search=args.search_up_to_ps is not None, firtool=args.firtool), indent=2))


if __name__ == '__main__':
    main()
