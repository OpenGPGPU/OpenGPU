"""Bounded checks of complete mapping, reuse and linked timing gates."""
import json
from types import SimpleNamespace

import pytest

import link_yosys_partitions as link
import map_yosys_partitions as mapper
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
                           rtl=rtl, output=tmp_path / 'mapped', jobs=2, memory_gib=3, timeout=50, resume=False)
    calls = []

    def run(command, log, timeout, cancel):
        assert command[:3] == ['--cpus=1', '--memory=3g', '--memory-swap=3g']
        assert timeout == 50 and not cancel.is_set()
        name = log.parent.name.split('-')[0]
        cfg = (log.parent / 'config.mk').read_text().splitlines()
        assert cfg[0] == 'export DESIGN_NAME = ' + name
        assert cfg[-1] == 'export SYNTH_BLACKBOXES = ' + ('Leaf' if name == 'Top' else '')
        assert (log.parent / 'constraint.sdc').read_text() == 'current_design ' + name + '\n'
        calls.append(name)
        if name == 'Leaf' and args.fail_leaf:
            raise ValueError('interrupted worker')
        child = '  Leaf a (\n    .clock(clock)\n  );\n' if name == 'Top' else ''
        mapped = log.parent / 'out/mapped.v'
        mapped.write_text('module ' + name + '(clock);\n  input clock;\n' + child + 'endmodule\n')
        log.write_text('1_2_yosys  .v  1  211  ' + sha(mapped, 'sha1')[:20] + '\n')
        (mapped.parent / 'check.txt').write_text('Found and reported 0 problems.\n')

    args.fail_leaf = False
    monkeypatch.setattr(mapper, 'verify', lambda *unused: source)
    monkeypatch.setattr(mapper, 'run_bounded', run)
    return args, source, calls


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
