"""Bounded checks of complete mapping, reuse and linked timing gates."""
from collections import Counter
import json
from types import SimpleNamespace

import pytest

from check_yosys_partition import mapped_design
import link_yosys_partitions as link
import map_yosys_partitions as mapper
import report_yosys_area as area
from verify_yosys_checkpoint import sha


@pytest.fixture
def design(tmp_path, monkeypatch):
    rtl = tmp_path / 'rtl'
    rtl.mkdir()
    (rtl / 'Top.sv').write_text('module Top(input clock);\n Leaf a(.clock(clock));\nendmodule\n')
    (rtl / 'Leaf.sv').write_text('module Leaf(input clock); endmodule\n')
    work = tmp_path / 'flow/orfs-work'
    origin = work / 'designs/asap7/Top'
    origin.mkdir(parents=True)
    config, sdc = origin / 'config.mk', origin / 'constraint.sdc'
    config.write_text('export DESIGN_NAME = Top\n')
    sdc.write_text('current_design Top\n')
    checkpoint = work / 'results/base/1_1_yosys_canonicalize.rtlil'
    checkpoint.parent.mkdir(parents=True)
    checkpoint.write_text('autoidx 1\nmodule \\Leaf\n  wire input 1 \\clock\nend\n'
                          'module \\Top\n  wire input 1 \\clock\n  cell \\Leaf \\a\n'
                          '    connect \\clock \\clock\n  end\nend\n')
    source = dict(top='Top', checkpoint_sha256=sha(checkpoint), filelist_sha256=None,
                  synthesis_empty_monitors=[], expanded_sram_instances={}, tool_image='test',
                  reachable_definitions=2, library_definitions=0, config_sha256=sha(config),
                  sdc_sha256=sha(sdc), rtl_sha256={p.name: sha(p) for p in rtl.iterdir()})
    args = SimpleNamespace(qualification=tmp_path, source_worktree=tmp_path, chipagent_dir=tmp_path,
                           rtl=rtl, output=tmp_path / 'mapped', jobs=2, memory_gib=3, timeout=50,
                           resume=False, abc_direct=[])
    calls = []

    def run(command, log, timeout, cancel):
        assert command[:3] == ['--cpus=1', '--memory=3g', '--memory-swap=3g']
        assert timeout == 50 and not cancel.is_set()
        name = log.parent.name.split('-')[0]
        cfg = (log.parent / 'config.mk').read_text().splitlines()
        assert cfg[0] == 'export DESIGN_NAME = ' + name
        assert cfg[-1] == 'export SYNTH_BLACKBOXES = ' + ('Leaf' if name == 'Top' else '')
        assert (log.parent / 'constraint.sdc').read_text() == 'current_design ' + name + '\n'
        script = log.parent / 'direct.script'
        mounts = [option for option in command if mapper.SPEED_SCRIPT in option]
        if name in args.abc_direct:
            assert mounts == [f'{script}:{mapper.SPEED_SCRIPT}:ro']
            assert script.read_text() == mapper.DIRECT_SCRIPT
        else:
            assert not mounts and not script.exists()
        calls.append(name)
        if name == 'Leaf' and args.fail_leaf:
            raise ValueError('interrupted worker')
        child = '  Leaf a (\n    .clock(clock)\n  );\n' if name == 'Top' else ''
        mapped = log.parent / 'out/mapped.v'
        mapped.write_text('module ' + name + '(clock);\n  input clock;\n' + child + 'endmodule\n')
        log.write_text(f'abc -script {mapper.SPEED_SCRIPT} -liberty cells.lib\n'
                       '1_2_yosys  .v  1  211  ' + sha(mapped, 'sha1')[:20] + '\n')
        if '/sys/fs/cgroup/memory.peak' in command[-1]:
            assert command[-1].endswith('exit "$rc"')
            with log.open('a') as stream:
                stream.write('CPU time: user 4.23 sys 0.12 (98%). Peak memory: 10240KB.\n'
                             'OPENGPU_WORKER_PEAK_BYTES 16777216\n')
        (mapped.parent / 'check.txt').write_text('Found and reported 0 problems.\n')

    args.fail_leaf = False
    monkeypatch.setattr(mapper, 'verify', lambda *unused: source)
    monkeypatch.setattr(mapper, 'run_bounded', run)
    return args, source, calls


@pytest.mark.parametrize('direct', [[], ['Top']])
def test_probe_runs_one_fresh_worker_without_assembling(design, direct):
    args, _, calls = design
    args.probe = 'Top'
    args.abc_direct = direct
    result = mapper.run(args)
    assert calls == ['Top'] and not (args.output / 'assembled').exists()
    assert result.pop('worker_seconds') >= 0
    assert result == dict(module='Top', abc_direct=bool(direct), physical_qualified=False,
                          yosys_peak_kib=10240, cgroup_peak_bytes=16777216, local_cells=0, local_dffs=0)


@pytest.mark.parametrize('bad', ['', 'OPENGPU_WORKER_PEAK_BYTES 0\n',
                                 'OPENGPU_WORKER_PEAK_BYTES 99\n' * 2])
def test_probe_requires_a_unique_positive_container_peak(tmp_path, bad):
    log = tmp_path / 'probe.log'
    log.write_text('Peak memory: 7KB.\n' + bad)
    with pytest.raises(ValueError, match='peak'):
        mapper.worker_peaks(log)


@pytest.mark.parametrize('bad', ['', 'Peak memory: 0KB.\n', 'Peak memory: 99KB.\n' * 2])
def test_probe_requires_a_unique_positive_process_peak(tmp_path, bad):
    log = tmp_path / 'probe.log'
    log.write_text('OPENGPU_WORKER_PEAK_BYTES 65536\n' + bad)
    with pytest.raises(ValueError, match='peak'):
        mapper.worker_peaks(log)


def test_probe_rejects_a_different_worker_recipe(design):
    args, _, calls = design
    args.probe = 'Top'
    args.abc_direct = ['Leaf']
    with pytest.raises(ValueError, match='Unknown direct ABC module'):
        mapper.run(args)
    assert calls == []


def test_area_preserves_reuse_and_separates_sram():
    graph = area.definitions(dict(synthesis_empty_monitors=['Monitor'], partitions={
        'Top': dict(direct_child_instances={'Mid': 3, 'Leaf': 2, 'Monitor': 5}),
        'Mid': dict(direct_child_instances={'Leaf': 4}),
        'Leaf': dict(direct_child_instances={'ram': 2})}))
    counts = area.multiplicities(graph, 'Top')
    assert counts == {'Top': 1, 'Mid': 3, 'Leaf': 14, 'ram': 28}
    assert area.multiplicities(graph, 'Leaf') == {'Leaf': 1, 'ram': 2}
    with pytest.raises(ValueError, match='hardware root'):
        area.multiplicities(graph, 'Monitor')
    sizes = area.read_masters(['inv 200 300 0', 'ram 1200 2000 1'], {'ram': 28})
    cells = dict(Top={'inv': 3}, Mid={'inv': 5}, Leaf={'inv': 2, 'ram': 2})
    result = area.summarize('Top', counts, sizes, cells, {'ram': 28})
    assert result['sram_instances'] == {'ram': 28}
    assert result['standard_cells'] == 46
    assert (result['standard_cell_um2'], result['sram_um2'], result['prelink_um2']) == (2.76, 67.2, 69.96)
    assert result['largest_direct_contributions'][0] == dict(module='Leaf', instances=14, um2=68.88)
    with pytest.raises(ValueError, match='Incomplete subtree'):
        area.summarize('Top', counts, sizes, {'Top': {}}, {'ram': 28})
    cells['Leaf']['ram'] = 1
    with pytest.raises(ValueError, match='SRAM instances'):
        area.summarize('Top', counts, sizes, cells, {'ram': 28})
    for bad in (['ram 0 1 1'], ['ram 1 2 0'], ['ram 1 2 1', 'ram 1 2 1'], ['other 1 2 1']):
        with pytest.raises(ValueError):
            area.read_masters(bad, {'ram': 28})


def test_area_rejects_unmapped_logic_and_inconsistent_children(tmp_path):
    path = tmp_path / 'mapped.v'
    header = 'module Top(clock);\n  input clock;\n'
    cell = '  inv gate (\n    .A(clock),\n    .Y(out)\n  );\n'
    cells = cell + cell.replace('gate', 'gate2') + cell.replace('inv gate', 'ram mem')
    path.write_text(header + cells + 'endmodule\n')
    inventory = Counter()
    mapped_design(path, {}, inventory=inventory)
    assert inventory == {'inv': 2, 'ram': 1}
    for bad in ('  assign out = clock;\n', '  always @* out = clock;\n', '  wire out = clock;\n',
                cell.replace('.A(clock)', '.A(clock & in2)'),
                '  inv gate (.A(clock));\n', '  inv gate (\n', '  inv gate (\n' + cell,
                '  inv gate (\n    malformed\n  );\n'):
        path.write_text(header + bad + 'endmodule\n')
        with pytest.raises(ValueError):
            mapped_design(path, {}, inventory=Counter())

    def read(counts):
        return area.cell_counts(counts, 'Top', {'Leaf': 2, 'ram': 1}, {'inv': 5, 'ram': 40}, {'ram': 1})

    assert read(dict(inventory, Leaf=2)) == inventory
    for changed in ({'Leaf': 2, '$add': 4, 'ram': 1}, {'Leaf': 2, 'inv': 5}, {'Leaf': 3, 'inv': 3, 'ram': 1}):
        with pytest.raises(ValueError, match='Unknown master or changed child'):
            read(changed)


@pytest.mark.parametrize('direct', [[], ['Top'], ['Leaf']])
def test_area_rechecks_only_complete_selected_subtrees(design, monkeypatch, direct):
    args, source, calls = design
    args.abc_direct = direct
    source['source_commit'] = 'test'
    config = args.qualification / 'flow/orfs-work/designs/asap7/Top/config.mk'
    config.write_text(config.read_text() + 'export ASAP7_USE_VT = SLVT\n')
    source['config_sha256'] = sha(config)
    mapper.run(args)
    calls.clear()
    monkeypatch.setattr(area, 'verify', lambda *unused: source)

    def count(command, log, timeout, cancel):
        assert 'openroad' in command and f'{log.parent}:/out' in command
        assert not any('/parts' in arg for arg in command)
        (log.parent / 'masters.txt').write_text('inv 100 200 0\n')

    def run(label, roots=None):
        args.module = roots
        scratch = args.qualification / label
        scratch.mkdir()
        result = area.report(args, scratch)
        assert result['abc_direct'] == ([] if roots == ['Leaf'] and direct == ['Top'] else direct)
        return result['roots']

    monkeypatch.setattr(area, 'run_bounded', count)
    assert run('all')[0]['definitions'] == 2
    args.abc_direct = [] if direct else ['Leaf']
    with pytest.raises(ValueError, match='partitions failed'):
        run('changed-script')
    args.abc_direct = direct
    with pytest.raises(ValueError, match='Repeated root'):
        run('repeat', ['Top', 'Top'])
    with pytest.raises(ValueError, match='hardware root'):
        run('unknown', ['Unknown'])
    netlist = args.output / 'parts/Top/mapped.v'
    original = netlist.read_bytes()

    def modify_after_check(*args):
        count(*args)
        netlist.write_bytes(original + b'\n')

    monkeypatch.setattr(area, 'run_bounded', modify_after_check)
    with pytest.raises(ValueError, match='Mapped module changed: Top'):
        run('concurrent')
    monkeypatch.setattr(area, 'run_bounded', count)
    netlist.unlink()
    assert run('subtree', ['Leaf'])[0]['definitions'] == 1
    with pytest.raises(ValueError, match='Missing mapped implementation: Top'):
        run('incomplete')
    assert not calls and not netlist.exists()
    leaf = args.output / 'parts/Leaf/mapped.v'
    leaf.write_text(leaf.read_text() + '\n')
    with pytest.raises(ValueError, match='partitions failed: Leaf'):
        run('changed', ['Leaf'])
    assert not calls


def test_no_partial_result_for_missing_or_changed_inputs(design, monkeypatch):
    args, source, calls = design
    args.resume = True
    with pytest.raises(ValueError, match='No mapping to resume'):
        mapper.run(args)
    assert not args.output.exists()
    args.resume = False
    monkeypatch.setattr(mapper, 'verify', lambda *unused: dict(source, changed=bool(calls)))
    with pytest.raises(ValueError, match='Source inputs changed during mapping'):
        mapper.run(args)
    assert sorted(calls) == ['Leaf', 'Top']
    assert not (args.output / 'assembled').exists()


@pytest.mark.parametrize('root,modules', [('Leaf', ['Leaf']), ('Top', ['Leaf', 'Top'])])
def test_subtree_maps_dependencies_once_then_resumes_full_assembly(design, root, modules, capsys):
    args, source, calls = design
    args.subtree, args.abc_direct = root, ['Leaf']
    mapper.run(args)
    assert sorted(calls) == modules
    assert sorted(p.name for p in (args.output / 'parts').iterdir()) == modules
    assert not (args.output / 'assembled').exists()
    assert json.loads(capsys.readouterr().out.splitlines()[-1]) == dict(
        subtree=root, modules=len(modules), abc_direct=['Leaf'], assembled=False, physical_qualified=False)
    args.subtree, args.resume = None, True
    mapper.run(args)
    assert sorted(calls) == ['Leaf', 'Top']
    mapped, digest = link.assembled(args.output, source, args.abc_direct)
    assert digest == sha(mapped)


@pytest.mark.parametrize('root,direct,reason', [('Unknown', [], 'hardware root'),
                                                ('Leaf', ['Top'], 'direct ABC module')])
def test_invalid_subtree_request_starts_no_workers(design, root, direct, reason):
    args, _, calls = design
    args.subtree, args.abc_direct = root, direct
    with pytest.raises(ValueError, match=reason):
        mapper.run(args)
    assert not calls


def test_subtree_checks_inputs_again_after_mapping(design, monkeypatch):
    args, source, calls = design
    args.subtree = 'Leaf'
    monkeypatch.setattr(mapper, 'verify', lambda *unused: dict(source, tool_image='changed') if calls else source)
    with pytest.raises(ValueError, match='Source inputs changed'):
        mapper.run(args)
    assert calls == ['Leaf'] and not (args.output / 'assembled').exists()


def test_resume_requires_all_definitions_and_same_source(design):
    args, source, calls = design
    args.fail_leaf = True
    with pytest.raises(ValueError, match='partitions failed: Leaf'):
        mapper.run(args)
    assert not (args.output / 'assembled').exists()
    args.resume, args.fail_leaf = True, False
    source['tool_image'] = 'changed'
    with pytest.raises(ValueError, match='different source'):
        mapper.run(args)
    source['tool_image'] = 'test'
    mapper.run(args)
    assert calls.count('Top') == 1 and calls.count('Leaf') == 2
    mapped, digest = link.assembled(args.output, source)
    assert digest == sha(mapped)
    assert [line.split('(')[0] for line in mapped.read_text().splitlines()
            if line.startswith('module ')] == ['module Leaf', 'module Top']
    with pytest.raises(ValueError, match='already complete'):
        mapper.run(args)
    mapped.write_text(mapped.read_text().replace('clock', 'reset'))
    with pytest.raises(ValueError, match='Assembled netlist changed'):
        link.assembled(args.output, source)


@pytest.mark.parametrize('names', [['Leaf', 'Leaf'], ['Missing'], ['Top*'], ['../Leaf']])
def test_bad_direct_selection_starts_no_workers(design, names):
    args, _, calls = design
    args.abc_direct = names
    with pytest.raises(ValueError, match='direct ABC module'):
        mapper.run(args)
    assert not calls


def test_direct_resume_changes_only_unfinished_modules(design):
    args, source, calls = design
    args.fail_leaf = True
    with pytest.raises(ValueError, match='partitions failed: Leaf'):
        mapper.run(args)
    args.resume, args.fail_leaf = True, False
    args.abc_direct = ['Leaf']
    mapper.run(args)
    assert calls.count('Top') == 1 and calls.count('Leaf') == 2
    parts = args.output / 'parts'
    assert 'abc_script' not in json.loads((parts / 'Top/receipt.json').read_text())['inputs']
    assert json.loads((parts / 'Leaf/receipt.json').read_text())['inputs']['abc_script'] == mapper.DIRECT_SCRIPT
    link.assembled(args.output, source, ['Leaf'])
    for names in ([], ['Top']):
        with pytest.raises(ValueError, match='Direct ABC selection differs'):
            link.assembled(args.output, source, names)


@pytest.mark.parametrize('extra', [b'changed', b'\n'])
def test_setup_assembly_must_be_the_checked_netlist(design, extra):
    args, source, _ = design
    mapper.run(args)
    parts = args.output / 'parts'
    checked = {p.name: dict(module=p.name, mapped_sha256=sha(p / 'mapped.v')) for p in parts.iterdir()}
    netlist, digest = area.check_assembly(args.output, source, checked, [])
    assert digest == sha(netlist)
    data = netlist.read_bytes()
    netlist.write_bytes(data + extra if extra == b'\n' else extra + data)
    result = netlist.with_name('result.json')
    result.write_text(json.dumps(dict(json.loads(result.read_text()), mapped_sha256=sha(netlist))))
    with pytest.raises(ValueError, match='Assembly differs|Trailing bytes'):
        area.check_assembly(args.output, source, checked, [])


def test_direct_script_must_match_completed_work(design, monkeypatch, capsys):
    args, _, calls = design
    args.abc_direct, args.fail_leaf = ['Top'], True
    with pytest.raises(ValueError, match='partitions failed: Leaf'):
        mapper.run(args)
    args.resume, args.fail_leaf = True, False
    monkeypatch.setattr(mapper, 'DIRECT_SCRIPT', mapper.DIRECT_SCRIPT + 'stime -c\n')
    with pytest.raises(ValueError, match='partitions failed: Top'):
        mapper.run(args)
    assert 'Changed mapping inputs' in capsys.readouterr().out
    assert calls.count('Top') == 1 and not (args.output / 'assembled').exists()


def test_direct_requires_one_speed_invocation(tmp_path):
    log, report, mapped = [tmp_path / name for name in ('log', 'report', 'mapped')]
    mapped.write_text('netlist')
    report.write_text('Found and reported 0 problems.\n')
    line = f'abc -script {mapper.SPEED_SCRIPT} -liberty cells.lib\n'
    for script in ('', line * 2, line.replace('abc_speed', 'abc_area')):
        log.write_text(script + '1_2_yosys  .v  1  211  ' + sha(mapped, 'sha1')[:20] + '\n')
        with pytest.raises(ValueError, match='ABC script selection'):
            mapper.validate_run(log, report, mapped, direct=True)


@pytest.mark.parametrize('change,reason', [
    ('bytes', 'Mapped partition changed'), ('receipt', 'Changed mapping inputs'),
    ('extra', 'Missing or extra implementation'), ('child', 'child instances differ'),
])
def test_never_publish_changed_parts(design, change, reason, capsys):
    args, _, _ = design
    args.fail_leaf = True
    with pytest.raises(ValueError, match='partitions failed'):
        mapper.run(args)
    root = args.output / 'parts/Top'
    receipt = root / 'receipt.json'
    mapped = root / 'mapped.v'
    data = json.loads(receipt.read_text())
    if change == 'bytes':
        mapped.write_text(mapped.read_text() + '\n')
    elif change == 'receipt':
        data['inputs']['config'] += 'export SYNTH_GUT = 1\n'
    elif change == 'extra':
        (root.parent / 'Another').mkdir()
    else:
        mapped.write_text(mapped.read_text().replace('Leaf a', 'Leaf b'))
        data['mapped'] = sha(mapped)
    receipt.write_text(json.dumps(data))
    args.resume, args.fail_leaf = True, False
    with pytest.raises(ValueError, match='Missing or extra' if change == 'extra' else 'partitions failed: Top'):
        mapper.run(args)
    if change != 'extra':
        assert reason in capsys.readouterr().out
    assert not (args.output / 'assembled').exists()


def test_stale_slices_and_untrusted_names_fail(design):
    args, source, _ = design
    source['rtl_sha256']['Leaf.sv'] = '0' * 64
    with pytest.raises(ValueError, match='Changed partition emission'):
        mapper.run(args)
    for child in ('Leaf;discard', '*', 'Top', 'Unrelated'):
        plan = dict(module='Top', direct_dut_children_to_blackbox=[child], direct_child_instances={'Leaf': 1})
        with pytest.raises(ValueError):
            mapper.configuration('export DESIGN_NAME = Top\n', 'current_design Top\n', 'Top', plan)


def test_mapping_diagnostics_and_report_digest(tmp_path):
    log, report, netlist = [tmp_path / name for name in ['log', 'check', 'mapped.v']]
    netlist.write_text('module Top(); endmodule\n')
    success = '1_2_yosys .v 1 512 ' + sha(netlist, 'sha1')[:20] + '\n'
    report.write_text('Found and reported 0 problems.\n')
    for bad in ('', success * 2, 'Warning: wire x is used but has no driver\n' + success,
                'skipping unexpected instance type\n' + success, success + 'unmapped cell\n'):
        log.write_text(bad)
        with pytest.raises(ValueError):
            mapper.validate_run(log, report, netlist)
    log.write_text(success)
    mapper.validate_run(log, report, netlist)
    report.write_text('Found and reported 1 problems.\n')
    with pytest.raises(ValueError, match='Yosys check'):
        mapper.validate_run(log, report, netlist)


def test_link_requires_both_exact_reports(tmp_path):
    log = 'link_design Top\n'
    for ext in ['odb', 'sdc']:
        path = tmp_path / ('1_synth.' + ext)
        path.write_text('design ' + ext)
        log += f"1_synth .{ext} " + ('1 123 ' if ext == 'odb' else '') + sha(path, 'sha1')[:20] + '\n'
    assert set(link.check_link(log, 'Top', tmp_path)) == {'sdc', 'odb'}
    for bad in [log * 2, log + 'creating black box', log + 'module Leaf not found', log + '[ERROR ORD-1]']:
        with pytest.raises(ValueError):
            link.check_link(bad, 'Top', tmp_path)
    (tmp_path / '1_synth.sdc').write_text('changed')
    with pytest.raises(ValueError, match='artifact differs'):
        link.check_link(log, 'Top', tmp_path)


@pytest.fixture
def report():
    return ('Startpoint: a\nEndpoint: b\nPath Group: core_clock\nPath Type: max\n  1.123 slack (MET)\n'
            'Startpoint: c\nEndpoint: d\nPath Group: vclk_core_clock\nPath Type: max\n  0.113 slack (MET)\n'
            'OPENGPU_CHECK_SETUP_BEGIN\nOPENGPU_CHECK_SETUP_END\nOPENGPU_DESIGN_AREA_UM2 120.37\n'
            'OPENGPU_SRAM_MACROS_BEGIN\nOPENGPU_SRAM_MACRO ram 2 2\nOPENGPU_SRAM_MACROS_END\n')


def test_link_requires_io_timing_complete_coverage_and_physical_blocks(report):
    result = link.measurements(report, {'ram': 2}, 1000., None, None)
    assert result['setup_slack_ps'] == {'core_clock': 1.123, 'vclk_core_clock': .113}
    assert result['linked_area_um2'] == 120.37
    for bad in (report.replace('0.113', '-0.113'), report.replace('vclk_core_clock', 'other'),
                report.replace('120.37', 'nan'), report.replace('ram 2 2', 'ram 2 1'),
                report.replace('SETUP_BEGIN', 'SETUP_BEGIN\nmissing clock')):
        with pytest.raises((ValueError, RuntimeError)):
            link.measurements(bad, {'ram': 2}, 1000., None, None)


def test_recheck_measures_both_periods_without_changing_the_mapping(report):
    failed = report.replace('0.113 slack (MET)', '-0.500 slack (VIOLATED)')
    with pytest.raises(RuntimeError, match='Setup failed'):
        link.measurements(failed, {'ram': 2}, 1000., None, None)
    trials = []

    def probe(target):
        trials.append(target)
        return report if target >= 1017 else failed

    result = link.measurements(failed, {'ram': 2}, 1000., 1024, probe)
    assert {1016, 1017} <= set(trials)
    assert result['period_ps'] == 1017 and result['adjacent_failed_period_ps'] == 1016
    assert result['mapping_period_ps'] == 1000 and result['service_cycles_per_frame_at_60_hz'] == 10**12 // 1017 // 60
    for bad in (report.replace('ram 2 2', 'ram 1 1'), report.replace('120.37', '121.37'),
                report.replace('SETUP_BEGIN', 'SETUP_BEGIN\nunconstrained')):
        with pytest.raises(ValueError):
            link.measurements(failed, {'ram': 2}, 1000, 1024, lambda target: bad)
