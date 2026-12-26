#!/usr/bin/env python3
"""Local mapping controls for arithmetic and packed vector-store checkpoint slices.

Both compare linked setup with a complete two-module baseline. Only the
arithmetic fixture checks equivalence. Neither qualifies whole-host timing.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from qualify_ppa import sram_macro_gate, sram_macro_tcl, synthesis_setup_gate
from split_yosys_rtlil import prepare
from check_yosys_partition import check as check_partition

ROOT = Path(__file__).resolve().parents[1]
RTL = ROOT / 'timing/tests/partition_probe'
FLOW = '/OpenROAD-flow-scripts/flow'
TOP = 'HierarchyProbe'
VRF = 'VectorOperandStore'
VRF_LEAF = 'L2SramArray_32'
VRF_MASTER = 'srambank_64x4x64_6t122'
VRF_MACROS = {VRF_MASTER: 16}


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def run(output, stage, command, expected=0):
    with (output / (stage + '.log')).open('w') as stream:
        proc = subprocess.run(command, cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT)
    print(json.dumps(dict(stage=stage, exit_code=proc.returncode)), flush=True)
    if proc.returncode != expected:
        raise RuntimeError(f'{stage} exited {proc.returncode}; inspect {output / (stage + ".log")}')


def mounts(directory, top):
    pairs = [(directory / 'src', f'{FLOW}/designs/src/{top}'),
             (directory / 'designs', f'{FLOW}/designs/asap7/{top}')]
    pairs += [(directory / name, f'{FLOW}/{name}/asap7/{top}')
              for name in ('logs', 'reports', 'results', 'objects')]
    return [arg for host, container in pairs for arg in ('-v', str(host) + ':' + container)]


def docker(image, directory, top, *command):
    return ['docker', 'run', '--rm', '--cpus=1', '--memory=2g', '--memory-swap=2g',
            *mounts(directory, top), '-w', FLOW, image, *command]


def definitions(text):
    return re.findall(r'(?m)^module\s+([^\s(]+)', text)


def assemble(parts, expected):
    modules = [name for text in parts for name in definitions(text)]
    if len(modules) != len(set(modules)) or set(modules) != set(expected):
        raise ValueError('Partition implementations are incomplete or duplicated')
    return '\n'.join(parts)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--rtl', type=Path, default=RTL, help='Small HierarchyProbe fixture directory')
    parser.add_argument('--expect-dead-logic', action='store_true', help='Require dead instances to be removed after linking')
    parser.add_argument('--vrf-rtl', type=Path, help='check the packed vector store from a joint RTL directory')
    parser.add_argument('--sram-root', type=Path, help='generated ASAP7 SRAM collateral for --vrf-rtl')
    parser.add_argument('--check-batch', action='store_true',
                        help='compare the general mapping and link drivers to the unsplit ODB and SDC')
    args = parser.parse_args()
    if args.vrf_rtl and (args.rtl != RTL or args.expect_dead_logic):
        parser.error('Select a single control fixture')
    if args.sram_root and not args.vrf_rtl:
        parser.error('--sram-root requires --vrf-rtl')
    rtl = args.rtl.resolve()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    root, leaf = (VRF, VRF_LEAF) if args.vrf_rtl else (TOP, 'Leaf')
    if args.vrf_rtl:
        rtl = output / 'rtl'
        rtl.mkdir()
        for name in (root, leaf):
            source = args.vrf_rtl / (name + '.sv')
            shutil.copy2(source, rtl / source.name)
    image, directory, sta_script, timing, removed = map_and_link(args, output, rtl, root, leaf)
    summary = dict(passed=True, image=image, structural_partitions_checked=True,
                   batch_odb_and_sdc_identical=args.check_batch,
                   unused_instances_removed=int(removed[0][0]) if len(removed) == 1 else None,
                   linked_setup_slacks_ps=timing['reported_setup_slacks_ps'],
                   constraint_coverage_checked=True, missing_clock_rejected=True,
                   missing_output_delay_rejected=True, missing_child_rejected=True)
    if args.check_batch:
        summary['fixture_setup_boundary_ps'] = check_batch(output, rtl)
        summary['live_inventory_checked'] = True
        summary['batched_setup_checked'] = True
    if args.vrf_rtl:
        summary.update(physical_srams=VRF_MACROS, wrong_sram_count_rejected=True, equivalence_checked=False,
                       scope='Isolated paired 1RW vector store synthesis and linked setup only')
    else:
        crossing = check_arithmetic(output, rtl, image, directory, sta_script)
        summary.update(cross_module_setup_slacks_ps=crossing, changed_constant_rejected=True,
                       scope='Two-module control only; no GPU host, product, or FPS qualification')
    (output / 'control.json').write_text(json.dumps(summary, indent=2) + '\n')
    print(json.dumps(summary, indent=2))


def check_batch(output, rtl):
    baseline = output / 'baseline'
    batch, linked = output / 'batch', output / 'linked'
    options = [str(baseline), str(rtl), '--source-worktree', str(ROOT), '--chipagent-dir',
               os.environ.get('CHIPAGENT_DIR', str(ROOT.parent / 'chipagent')), '--timeout', '180',
               '--memory-gib', '3']
    run(output, 'batch-map', [sys.executable, str(ROOT / 'scripts/map_yosys_partitions.py'), *options,
                              '--output', str(batch), '--jobs', '2'])
    run(output, 'batch-link', [sys.executable, str(ROOT / 'scripts/link_yosys_partitions.py'), *options,
                               '--mapping', str(batch), '--output', str(linked), '--cpus', '1'])
    for name in ('1_synth.odb', '1_synth.sdc'):
        if sha(baseline / 'flow/orfs-work/results/base' / name) != sha(linked / 'results/base' / name):
            raise RuntimeError('Batch link differs from unsplit synthesis: ' + name)
    linked_result = json.loads((linked / 'linked.json').read_text())
    limit = 1700 if linked_result['top'] == VRF else 90
    probe = [sys.executable, str(ROOT / 'scripts/report_yosys_area.py'), *options,
             '--mapping', str(batch), '--compare-setup']
    command = [*probe, '--setup-cell-limit', str(limit)]
    run(output, 'reachability', command)
    report = json.loads((output / 'reachability.log').read_text())['roots'][0]
    removed = re.findall(r'(?m)^Removed (\d+) unused instances and \d+ unused nets\.$',
                         (linked / 'link.log').read_text())
    area = re.findall(r'(?m)^LIVE_AREA_NM2 (\d+) (\d+)$', (output / 'sta.log').read_text())
    live = report['reachability']
    if (removed != [str(live['removed_instances'])] or
            area != [(str(live['retained_instances']), str(round(live['retained_um2'] * 1e6)))] or
            report['sram_instances'] != linked_result['sram_instances']):
        raise RuntimeError('Structural driver traversal differs from the linked control')
    setup = report['setup_probe']
    if (not setup['assembly_checked'] or setup['batches'] < 2 or setup['reference_max_error_ps'] is None or
            setup['linked_instances'] != live['retained_instances'] or
            setup['linked_area_um2'] != live['retained_um2'] or
            setup['constant_pins'] or setup['output_bits'] != linked_result['output_bits'] or
            setup['input_bits'] != linked_result['input_bits'] or
            any(abs(setup['groups'][group]['worst_slack_ps'] - slack) > .001
                for group, slack in linked_result['setup_slack_ps'].items())):
        raise RuntimeError('Setup batches differ from the linked database')
    boundary = check_periods(baseline, linked)
    if setup['suggested_trial_ps'] != boundary:
        raise RuntimeError('Clock-pair estimate differs from the linked fixture boundary')
    run(output, 'setup-failure', [*command, '--setup-workers', '2', '--confirm-setup',
                                  '--setup-period-ps', str(boundary - 1)])
    trials = json.loads((output / 'setup-failure.log').read_text())['roots'][0]
    failed = trials['setup_probe']
    measured = trials['setup_boundary']
    if (measured['period_ps'] != boundary or measured['adjacent_failed_period_ps'] != boundary - 1 or
            measured['adjacent_groups'] != failed['groups'] or 'service_cycles_per_frame_at_60_hz' in measured):
        raise RuntimeError('Measured setup boundary differs from the uncut search')
    if (failed['target_pins'] != setup['target_pins'] or failed['constant_pins'] or
            not any(g['violations'] for g in failed['groups'].values())):
        raise RuntimeError('Setup batches missed the adjacent failing period')
    # Confirm the modified circuit against its own independent uncut link.
    # The original assembly, endpoint inventory and SRAM count must survive.
    # The small fixture cap of two adds several levels to the longest path.
    run(output, 'buffered', [*probe, '--setup-cell-limit', str(2 * limit),
                             '--setup-max-fanout', '2', '--confirm-setup'])
    tree = json.loads((output / 'buffered.log').read_text())['roots'][0]
    buffered = tree['setup_probe']
    repair = buffered['buffering']
    inventory = ('retained_instances', 'removed_instances', 'retained_um2')
    if (any(tree['reachability'][k] != live[k] for k in inventory) or not buffered['assembly_checked'] or
            not repair['trees'] or repair['max_after'] > 2 or not repair['added_instances'] or
            tree['setup_boundary']['buffering'] != repair or buffered['reference_max_error_ps'] is None or
            buffered['linked_instances'] != setup['linked_instances'] + repair['added_instances'] or
            abs(buffered['linked_area_um2'] - setup['linked_area_um2'] - repair['added_um2']) > 1e-6 or
            any(buffered[k] != setup[k] for k in ('input_bits', 'output_bits', 'target_pins', 'constant_pins',
                                                  'sequential_instances', 'sram_instances'))):
        raise RuntimeError('Buffered setup disagrees with the fixture inventory')
    return boundary


def check_periods(baseline, linked):
    """Force a setup failure and recover on the same ODB, including virtual I/O."""
    from link_yosys_partitions import measurements
    from qualify_ppa import constraint_coverage_tcl
    from recheck_joint_host_period import measure, period_sdc

    source = json.loads((baseline / 'manifest.json').read_text())
    top, clock = (source['inputs'][name] for name in ('module_name', 'clock_port'))
    macros = VRF_MACROS if top == VRF else {}
    odb = linked / 'results/base/1_synth.odb'
    original = odb.with_suffix('.sdc').read_text()
    script = (linked / 'sta.tcl').read_text().removesuffix(constraint_coverage_tcl())

    def probe(target):
        trial = period_sdc(original, 1000, target, top=top, clock=clock)
        return measure(odb, baseline / 'flow/orfs-work/designs/asap7' / top, source['tool_image_id'],
                       script, trial, target, 180, 3, top=top, clock=clock, macros=macros)

    result = measurements(probe(100), macros, 100, 1000, probe)
    if result['adjacent_failed_period_ps'] != result['period_ps'] - 1:
        raise RuntimeError('Expected adjacent failing and passing periods')
    return result['period_ps']


def map_and_link(args, output, rtl, root, leaf):
    baseline = output / 'baseline'
    command = [sys.executable, str(ROOT / 'scripts/qualify_ppa.py'), str(rtl), root,
               '--synthesis-engine', 'yosys', '--yosys-preserve-hierarchy', '--clock', 'clock',
               '--period-ps', '1000', '--io-delay', '.25', '--timeout', '180', '--output', str(baseline)]
    if args.vrf_rtl:
        command += ['--docker-cpus', '1', '--docker-memory-gib', '3', '--coverage-memory-gib', '2']
        if args.sram_root:
            command += ['--sram-root', str(args.sram_root.resolve())]
        for master, count in VRF_MACROS.items():
            command += ['--expected-sram-macro', f'{master}={count}']
    run(output, 'baseline', command)
    manifest = json.loads((baseline / 'manifest.json').read_text())
    image = manifest['hierarchy_profile']['image_id']
    if not re.fullmatch(r'sha256:[0-9a-f]{64}', image):
        raise RuntimeError('Baseline tool image is not pinned')
    checkpoint = baseline / 'flow/orfs-work/results/base/1_1_yosys_canonicalize.rtlil'
    baseline_work = baseline / 'flow/orfs-work'
    batch = prepare(rtl, checkpoint, root, None, output / 'slices')
    if batch['emitted_sha256'] != manifest['emitted_sha256'] or set(batch['partitions']) != {leaf, root}:
        raise RuntimeError('Partition set differs from baseline emission')
    if args.vrf_rtl and (batch['expanded_sram_instances'] != VRF_MACROS or
                         batch['partitions'][root]['direct_child_instances'] != {leaf: 2} or
                         batch['partitions'][leaf]['direct_child_instances'] != {VRF_MASTER: 8}):
        raise RuntimeError('Unexpected vector store source SRAM inventory')
    parts = {}
    for top in (leaf, root):
        partition = output / 'slices' / top
        plan = batch['partitions'][top]
        directory = output / 'mapped' / top
        for name in ('src', 'designs', 'logs', 'reports', 'results', 'objects'):
            (directory / name).mkdir(parents=True)
        shutil.copy2(baseline_work / 'src' / root / (root + '.sv'), directory / 'src/design.sv')
        origin = baseline_work / 'designs/asap7' / root
        if args.vrf_rtl:
            shutil.copytree(origin / 'macros', directory / 'designs/macros')
            shutil.copy2(origin / 'macro_placement.tcl', directory / 'designs/macro_placement.tcl')
        config = (origin / 'config.mk').read_text()
        if config.count('export DESIGN_NAME = ' + root) != 1:
            raise RuntimeError('Unexpected baseline design configuration')
        config = config.replace('export DESIGN_NAME = ' + root, 'export DESIGN_NAME = ' + top)
        config += (f'\nexport SYNTH_CHECKPOINT = {FLOW}/designs/asap7/{top}/partition.rtlil\n'
                   'export SYNTH_SKIP_KEEP = 1\nexport SYNTH_BLACKBOXES = '
                   + ' '.join(plan['direct_dut_children_to_blackbox']) + '\n')
        (directory / 'designs/config.mk').write_text(config)
        sdc = (baseline_work / 'designs/asap7' / root / 'constraint.sdc').read_text()
        if sdc.count('current_design ' + root) != 1:
            raise RuntimeError('Unexpected baseline clock constraint')
        (directory / 'designs/constraint.sdc').write_text(sdc.replace('current_design ' + root, 'current_design ' + top))
        shutil.copy2(partition / 'partition.rtlil', directory / 'designs/partition.rtlil')
        if sha(directory / 'designs/partition.rtlil') != plan['partition_sha256']:
            raise RuntimeError('Partition changed when copied to the mapping flow')
        shell = f'source /OpenROAD-flow-scripts/env.sh >/dev/null && make DESIGN_CONFIG=./designs/asap7/{top}/config.mk do-yosys'
        run(output, 'map-' + top, docker(image, directory, top, 'bash', '-lc', shell))
        mapped = directory / 'results/base/1_2_yosys.v'
        structural = check_partition(partition / 'partition.rtlil', partition / 'manifest.json', mapped)
        if structural['module'] != top:
            raise RuntimeError('Mapped partition structure did not match: ' + top)
        parts[top] = mapped.read_text()
        if definitions(parts[top]) != [top]:
            raise RuntimeError('Unexpected mapped module inventory: ' + top)
        if 'Found and reported 0 problems' not in (directory / 'reports/base/synth_check.txt').read_text():
            raise RuntimeError('Partition mapping check failed: ' + top)
        log = (output / ('map-' + top + '.log')).read_text()
        if re.search(r'skipping unexpected instance type|used but has no driver|Found and reported [1-9]\d* problems', log, re.I):
            raise RuntimeError('Partition omitted or failed to drive logic: ' + top)

    try:
        assemble([parts[root]], (root, leaf))
    except ValueError:
        pass
    else:
        raise RuntimeError('Missing-child control was not rejected')
    directory = output / 'mapped' / root
    mapped = directory / 'results/base/1_2_yosys.v'
    mapped.write_text(assemble([parts[root], parts[leaf]], (root, leaf)))
    mapped_hash = sha(mapped)
    target = f'results/asap7/{root}/base/1_2_yosys'
    shell = (f'source /OpenROAD-flow-scripts/env.sh >/dev/null && make -o {target}.v -o {target}.sdc '
             f'DESIGN_CONFIG=./designs/asap7/{root}/config.mk synth')
    run(output, 'link', docker(image, directory, root, 'bash', '-lc', shell))
    link_log = (output / 'link.log').read_text()
    if sha(mapped) != mapped_hash or re.search(r'creating black box|module .* not found|\[ERROR ', link_log, re.I):
        raise RuntimeError('Linked netlist changed or contains unresolved logic')
    removed = re.findall(r'(?m)^Removed (\d+) unused instances and (\d+) unused nets\.$', link_log)
    if args.expect_dead_logic and (len(removed) != 1 or int(removed[0][0]) == 0):
        raise RuntimeError('Dead-output control did not remove unused instances')

    sta_script = (baseline / 'flow/synthesis_sta.tcl').read_text()
    if args.vrf_rtl:
        sta_script += '\n' + sram_macro_tcl()
    if args.check_batch:
        # Sum integer OpenDB dimensions. Converting the floating design area
        # back from square metres loses precision on the large memory blocks.
        sta_script += """
if {[[ord::get_db_tech] getDbUnitsPerMicron] != 1000} { error "Expected nm database units" }
set instances [[ord::get_db_block] getInsts]
set nm2 0
foreach inst $instances {
    set master [$inst getMaster]
    incr nm2 [expr {wide([$master getWidth]) * [$master getHeight]}]
}
puts "LIVE_AREA_NM2 [llength $instances] $nm2"
"""
    (directory / 'designs/linked_sta.tcl').write_text(sta_script)
    run(output, 'sta', docker(image, directory, root, 'openroad', '-exit', '-no_init', '-no_splash',
                             f'./designs/asap7/{root}/linked_sta.tcl'))
    sta = (output / 'sta.log').read_text()
    timing = synthesis_setup_gate(sta)
    if args.vrf_rtl:
        if not sram_macro_gate(sta, 0, VRF_MACROS)['passed']:
            raise RuntimeError('Linked vector store lost physical SRAM blocks')
        if sram_macro_gate(sta, 0, {VRF_MASTER: 8})['passed']:
            raise RuntimeError('Incorrect vector store macro count was accepted')
    prior = json.loads((baseline / 'qualification.json').read_text())
    if (not prior['passed'] or not timing['passed'] or
            timing['reported_setup_slacks_ps'] != prior['reported_setup_slacks_ps']):
        raise RuntimeError('Linked setup differs from the complete baseline')

    # A positive slack alone does not show whether every endpoint has a clock
    # and I/O delay. Exercise the linked design with deliberately incomplete
    # constraints as well as the original constraints.
    sdc_path = f'{FLOW}/results/asap7/{root}/base/1_synth.sdc'
    sdc = (directory / 'results/base/1_synth.sdc').read_text().splitlines(keepends=True)
    clock_lines = [line for line in sdc if re.match(r'^create_clock -name core_clock\b', line)]
    output_lines = [line for line in sdc if re.match(r'^set_output_delay\b', line)]
    if len(clock_lines) != 1 or not output_lines or sta_script.count('read_sdc ' + sdc_path) != 1:
        raise RuntimeError('Unexpected linked clock or output constraints')

    def check_setup(stage, removed):
        selected = [line for line in sdc if line not in removed]
        name = stage + '.sdc'
        (directory / 'designs' / name).write_text(''.join(selected))
        modified = sta_script.replace('read_sdc ' + sdc_path,
                                      f'read_sdc ./designs/asap7/{root}/{name}')
        modified += '\nputs "CHECK_SETUP_BEGIN"\ncheck_setup\nputs "CHECK_SETUP_END"\n'
        (directory / 'designs' / (stage + '.tcl')).write_text(modified)
        run(output, stage, docker(image, directory, root, 'openroad', '-exit', '-no_init', '-no_splash',
                                  f'./designs/asap7/{root}/{stage}.tcl'))
        log = (output / (stage + '.log')).read_text()
        if log.count('CHECK_SETUP_BEGIN\n') != 1 or log.count('CHECK_SETUP_END') != 1:
            raise RuntimeError('Missing constraint coverage report: ' + stage)
        return log.split('CHECK_SETUP_BEGIN\n', 1)[1].split('CHECK_SETUP_END', 1)[0].strip()

    if check_setup('coverage', []):
        raise RuntimeError('Linked design has missing timing constraints')
    missing_clock = check_setup('coverage-no-clock', clock_lines)
    if 'unclocked register/latch pins' not in missing_clock or 'unconstrained endpoints' not in missing_clock:
        raise RuntimeError('Missing-clock control did not expose unconstrained registers')
    missing_output = check_setup('coverage-no-output-delay', output_lines)
    if 'output ports missing set_output_delay' not in missing_output or 'unconstrained endpoints' not in missing_output:
        raise RuntimeError('Missing-output-delay control did not expose unconstrained outputs')

    return image, directory, sta_script, timing, removed


def check_arithmetic(output, rtl, image, directory, sta_script):
    cross_script = (sta_script + '\nputs "CROSS_START"\n'
                    'report_checks -from [get_pins u0/*/QN] -to [get_pins u1/*/D] -path_delay max -digits 3\n'
                    'puts "CROSS_END"\n')
    (directory / 'designs/cross_sta.tcl').write_text(cross_script)
    run(output, 'cross-sta', docker(image, directory, TOP, 'openroad', '-exit', '-no_init', '-no_splash',
                                   f'./designs/asap7/{TOP}/cross_sta.tcl'))
    cross_log = (output / 'cross-sta.log').read_text()
    cross = cross_log.split('CROSS_START\n', 1)[-1].split('CROSS_END', 1)[0]
    crossing = synthesis_setup_gate(cross)
    if ('CROSS_START\n' not in cross_log or 'CROSS_END' not in cross_log or
            not re.search(r'(?m)^Startpoint: u0/', cross) or
            not re.search(r'(?m)^Endpoint: u1/', cross) or not crossing['passed']):
        raise RuntimeError('Linked timing did not report the cross-module register path')

    gold = (rtl / 'Leaf.sv').read_text() + '\n' + (rtl / (TOP + '.sv')).read_text()
    if gold.count("16'h35") != 1:
        raise RuntimeError('Unexpected arithmetic control fixture')
    libs = re.findall(r'(?m)^read_liberty (\S+)\s*$', sta_script)
    if not libs:
        raise RuntimeError('Baseline timing did not identify its cell libraries')
    design = directory / 'designs'
    (design / 'gold.sv').write_text(gold)
    (design / 'gold-negative.sv').write_text(gold.replace("16'h35", "16'h34"))
    def equivalence(gold_name):
        return (f'read_verilog -sv ./designs/asap7/{TOP}/{gold_name}\n'
                f'hierarchy -check -top {TOP}\nproc\nflatten\nopt\nrename {TOP} gold\n'
                'design -stash gold_source\n'
                + ''.join('read_liberty -ignore_miss_func ' + lib + '\n' for lib in libs)
                + f'read_verilog ./results/asap7/{TOP}/base/1_2_yosys.v\n'
                f'hierarchy -check -top {TOP}\nproc\nsetattr -mod -unset keep_hierarchy\n'
                f'flatten\nopt\ncheck -assert\nrename {TOP} gate\n'
                'design -copy-from gold_source gold\nequiv_make gold gate equiv\n'
                'hierarchy -top equiv\nequiv_simple -seq 3\nequiv_status -assert\n')
    for stage, name, expected in (('equivalence', 'gold.sv', 0), ('equivalence-negative', 'gold-negative.sv', 1)):
        (design / (stage + '.ys')).write_text(equivalence(name))
        command = docker(image, directory, TOP, 'yosys', '-T', '-s', f'./designs/asap7/{TOP}/{stage}.ys')
        run(output, stage, command, expected)
    if 'Equivalence successfully proven!' not in (output / 'equivalence.log').read_text():
        raise RuntimeError('Formal equivalence did not prove its checks')
    if not re.search(r'ERROR: Found [1-9]\d* unproven \$equiv cells', (output / 'equivalence-negative.log').read_text()):
        raise RuntimeError('Changed-constant negative control did not fail equivalence')
    return crossing['reported_setup_slacks_ps']


if __name__ == '__main__':
    main()
