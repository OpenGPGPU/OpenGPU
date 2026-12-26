"""CPU controls for the joint host, linked setup, SRAM and area checks."""
import json
import os
import shutil
import sys

import pytest

import qualify_joint_host_ppa as joint


SDC = """current_design GpuHostSystemAxi
create_clock -name core_clock -period 1200.0000 [get_ports {io_s_axi_aclk}]
create_clock -name vclk_core_clock -period 1200.0000
set_input_delay 300.0000 -clock [get_clocks {vclk_core_clock}] -add_delay [get_ports {valid}]
set_output_delay 300.0000 -clock [get_clocks {vclk_core_clock}] -add_delay [get_ports {data[0]}]
"""
REPORT = """Path Group: core_clock
Path Type: max
    340.12 slack (MET)
Path Group: vclk_core_clock
Path Type: max
      0.001 slack (MET)
"""
STATS = r"""   Chip area for module '\Child': 1.4
   Chip area for top module '\GpuHostSystemAxi': 1234.56
"""


def test_budget_uses_passing_period_even_with_core_headroom():
    summary = joint.timing_summary(REPORT, STATS, 1200)
    assert summary['mapped_area_um2'] == 1234.56
    assert summary['synthesis_clock_hz'] == 833333333
    assert summary['service_cycles_per_frame_at_60_hz'] == 13888888
    assert not summary['fps_qualified']
    joint.check_constraints(SDC, 1200)


@pytest.mark.parametrize('sdc', [
    SDC.replace('aclk', 'other_clock'), SDC.replace('1200', '1000', 1),
    SDC.replace('300.0', '250.0'), SDC.replace('vclk_core_clock', 'core_clock'),
    SDC.split('set_output_delay')[0], SDC + 'set_false_path -from [all_inputs]\n',
    SDC + SDC.splitlines()[-1], SDC.replace('{valid}', '{io_s_axi_aclk}'),
])
def test_wrong_sdc_is_rejected(sdc):
    with pytest.raises(RuntimeError):
        joint.check_constraints(sdc, 1200)


def test_emitted_grouped_ports_and_nonzero_indices(tmp_path):
    top = tmp_path / 'host.sv'
    top.write_text(f'''module {joint.TOP}(input {joint.CLOCK}, valid, input [3:2] a, b,
                       output [0:0] q, output done); endmodule''')
    assert joint.delay_ports(top) == {
        'valid': 'input', 'a[2]': 'input', 'a[3]': 'input', 'b[2]': 'input',
        'b[3]': 'input', 'q[0]': 'output', 'done': 'output'}
    assert joint.emitted_ports(top)['b'] == ('input', 2)
    top.write_text(f'module {joint.TOP}(input [1:0] {joint.CLOCK}, output done); endmodule')
    with pytest.raises(RuntimeError, match='scalar host clock'):
        joint.delay_ports(top)


@pytest.mark.parametrize('period,clock,delay', [(1001, '1000.9999', '250.2500'),
                                               (1889, '1889.0001', '472.2500'),
                                               (3883, '3883.0002', '970.7501')])
def test_only_exact_pinned_serialization_is_accepted(period, clock, delay):
    written = SDC.replace('1200.0000', clock).replace('300.0000', delay)
    joint.check_constraints(written, period, writes=1)
    with pytest.raises(RuntimeError):
        joint.check_constraints(written, period)
    for value in (clock, delay):
        for offset in (-.0001, .0001):
            changed = written.replace(value, f'{float(value) + offset:.4f}', 1)
            with pytest.raises(RuntimeError):
                joint.check_constraints(changed, period, writes=1)


@pytest.mark.parametrize('period,clock,delay', [(1002, '1002.0002', '250.5000'),
                                               (3973, '3973.0002', '993.2502')])
def test_second_write_only_matches_a_replayed_baseline(period, clock, delay):
    written = SDC.replace('1200.0000', clock).replace('300.0000', delay)
    joint.check_constraints(written, period, writes=2)
    with pytest.raises(RuntimeError):
        joint.check_constraints(written, period, writes=1)


@pytest.mark.parametrize('report,stats', [
    (REPORT.replace('0.001 slack (MET)', '-0.001 slack (VIOLATED)'), STATS),
    (REPORT.split('Path Group: vclk')[0], STATS), (REPORT.rsplit('\n', 2)[0], STATS),
    (REPORT.replace('Type: max', 'Type: min'), STATS),
    (REPORT, STATS.replace('GpuHostSystemAxi', 'Other')), (REPORT, STATS + STATS),
    (REPORT, STATS.replace('1234.56', 'nan')), (REPORT, STATS + 'Area for cell type unknown is unknown!\n'),
])
def test_ambiguous_or_incomplete_metrics_are_rejected(report, stats):
    with pytest.raises(RuntimeError):
        joint.timing_summary(report, stats, 1200)


@pytest.fixture
def model(tmp_path, monkeypatch):
    dut = tmp_path / '.artifacts/model'
    build = dut / 'verilator'
    build.mkdir(parents=True)
    (build / joint.VERILATOR_LOCK).touch()
    rtl = dut / 'rtl'
    rtl.mkdir()
    sources = {joint.TOP + '.sv': 'top', joint.MODELS: 'behavioral'}
    (rtl / (joint.TOP + '.sv')).write_text(
        f'module {joint.TOP}(input {joint.CLOCK}, valid, output [0:0] data); endmodule')
    (rtl / 'filelist.f').write_text('\n'.join(sources) + '\n')
    (rtl / joint.MODELS).write_bytes(b'models')
    (build / 'generation.json').write_text(json.dumps(dict(head='rev', rtl_sha256=sources)))
    monkeypatch.setattr(joint, 'ROOT', tmp_path)
    monkeypatch.setattr(joint, 'tool_inputs', lambda root: {})
    monkeypatch.setattr(joint, 'sram_models', lambda root, revision: b'models')
    monkeypatch.setattr(joint, 'sha', lambda path: 'fixture')
    monkeypatch.setattr(joint, 'inventory', lambda rtl, top: joint.MACROS)
    monkeypatch.setattr(joint, 'verify_image', lambda profile: 'image')

    def verify(path, source, **selection):
        assert source == rtl and path == build
        assert selection == dict(require_advanced_blend=True, ordered_dither=True,
                                 fragment_buffers=True, resource_bounds=True)
        return None, {}, True, True

    monkeypatch.setattr(joint, 'verilator_qualification', verify)
    return dut, dut.parent / 'output'


@pytest.fixture
def source(model, monkeypatch):
    template, output = model
    fresh = template.parent / 'fresh'
    firtool = template.parent / 'firtool'
    firtool.write_text('tool')
    firtool.chmod(0o755)
    monkeypatch.setattr(joint, 'git', lambda *args: b'rev\n')
    monkeypatch.setattr(joint.shutil, 'which', lambda name: sys.executable if name == 'sbt' else None)
    monkeypatch.setattr(joint, 'clean_checkout', lambda root, head: None)
    monkeypatch.setattr(joint, 'host_inputs', lambda *_: pytest.fail('unexpected executor dependency'))

    def emit(out, tool, models, profile, *, advanced_blend):
        assert tool == firtool and models == b'models'
        assert profile == '--joint-geometry-resource-bounds' and advanced_blend
        assert not out.exists()
        return shutil.copytree(template / 'rtl', out / 'rtl')

    monkeypatch.setattr(joint, 'emit_joint_rtl', emit)
    return fresh, output, firtool


def test_source_only_preflight_and_replay(source):
    dut, _, tool = source
    check = joint.qualify(dut, None, 1000, [], firtool=tool)
    assert check['physical_rtl_files'] == 1 and not check['synthesis_run']
    with pytest.raises(RuntimeError, match='host directory'):
        joint.qualify(dut, None, 1000, [], firtool=tool)
    with joint.input_reader(dut, tool, replay=True) as inspect:
        inputs = inspect()
        assert inputs['rtl_files'] == [str(dut / 'rtl' / (joint.TOP + '.sv'))]
        assert inputs['files']['source'] == 'rev'
        assert 'filelist.f' in inputs['files']['rtl']
    assert not list(dut.parent.glob('joint-replay-*'))
    (dut / 'rtl/filelist.f').write_text('stale')
    with joint.input_reader(dut, tool, replay=True) as inspect:
        with pytest.raises(RuntimeError, match='fresh emission'):
            inspect()
    assert (dut / 'rtl/filelist.f').read_text() == 'stale'


@pytest.mark.parametrize('head,dirty', [('other', False), ('rev', True)])
def test_source_rejects_mismatched_mapping_revision(source, head, dirty):
    dut, output, tool = source
    with joint.input_reader(dut, tool) as inspect:
        output.mkdir()
        (output / 'manifest.json').write_text(json.dumps(dict(commit=head, dirty=dirty)))
        with pytest.raises(RuntimeError, match='clean emission revision'):
            joint.checked_manifest(output, inspect())


@pytest.mark.parametrize('change', ['additional', 'filelist', 'symlink', 'source', 'firtool'])
def test_source_mapping_invalidates_changed_inputs(source, change, monkeypatch):
    dut, output, tool = source
    gate = output / 'qualification.json'

    def fail_checkout(root, revision):
        assert root == joint.ROOT and revision == 'rev'
        raise ValueError('dirty checkout')

    def flow(args):
        assert args[0] == str(dut / 'rtl')
        output.mkdir()
        gate.write_text('{"passed":true}')
        if change == 'additional':
            (dut / 'rtl/extra.sv').touch()
        elif change == 'filelist':
            (dut / 'rtl/filelist.f').write_text('stale')
        elif change == 'symlink':
            (dut / 'rtl/subdir').symlink_to(dut.parent)
        elif change == 'source':
            monkeypatch.setattr(joint, 'clean_checkout', fail_checkout)
        else:
            monkeypatch.setattr(joint, 'sha', lambda path: 'changed' if path == tool else 'fixture')

    monkeypatch.setattr(joint.ppa, 'main', flow)
    with pytest.raises((ValueError, RuntimeError), match='fresh emission|symbolic link|dirty checkout|tools changed'):
        joint.qualify(dut, output, 1000, [], firtool=tool)
    assert not gate.exists()


def test_source_rejects_dirty_checkout_and_nested_output(source, monkeypatch):
    dut, output, tool = source
    with pytest.raises(RuntimeError, match='outside the model'):
        joint.qualify(output / 'host', output, 1000, [], firtool=tool)

    def dirty(root, revision):
        raise ValueError('dirty checkout')

    monkeypatch.setattr(joint, 'clean_checkout', dirty)
    with pytest.raises(ValueError, match='dirty checkout'):
        joint.qualify(dut, output, 1000, [], firtool=tool)
    assert not dut.exists() and not output.exists()


@pytest.mark.parametrize('args', [('--emit', 'host'), ('--dut', 'dut', '--firtool', 'tool')])
def test_cli_pairs_emission_and_firtool(args, monkeypatch):
    monkeypatch.setattr(sys, 'argv', ['qualify', *args, '--check-inputs'])
    with pytest.raises(SystemExit) as error:
        joint.main()
    assert error.value.code == 2


def test_input_check_is_separate_from_mapping(model, monkeypatch):
    dut, _ = model
    monkeypatch.setattr(joint.ppa, 'main', lambda _: pytest.fail('preflight ran synthesis'))
    assert joint.qualify(dut, None, 1200, []) == dict(
        profile=joint.SAMPLE_JOINT_RESOURCE_PROFILE, source_sram=joint.MACROS,
        physical_rtl_files=1, synthesis_run=False)
    (dut / 'rtl/filelist.f').write_text(joint.MODELS + '\n')
    with pytest.raises(RuntimeError, match='inventory'):
        joint.qualify(dut, None, 1200, [])


@pytest.mark.parametrize('counts', [(752, 992), (824, 1006), (824, 606)])
def test_frozen_macros_cannot_start_the_joint_flow(model, monkeypatch, counts):
    dut, output = model
    monkeypatch.setattr(joint, 'inventory', lambda rtl, top: dict(zip(joint.MACROS, counts)))
    monkeypatch.setattr(joint.ppa, 'main', lambda _: pytest.fail('stale geometry started synthesis'))
    with pytest.raises(RuntimeError, match='SRAM hierarchy'):
        joint.qualify(dut, output, 1200, [])
    assert not output.exists()


@pytest.mark.parametrize('change', ['none', 'driver', 'behavioral', 'tool', 'image', 'macro', 'rtl', 'stale', 'odb',
                                    'missing', 'extra', 'wrong_bit', 'direction'])
def test_pinned_flow_and_changed_inputs(model, change, monkeypatch):
    dut, output = model
    monkeypatch.setenv('CHIPAGENT_OPENROAD_IMAGE', 'previous')
    if change == 'missing':
        (dut / 'rtl' / (joint.TOP + '.sv')).write_text(
            f'module {joint.TOP}(input {joint.CLOCK}, valid, ready, output [0:0] data); endmodule')
    inputs = joint.host_inputs(dut)
    gate = output / 'qualification.json'

    def flow(args):
        assert os.environ['CHIPAGENT_OPENROAD_IMAGE'] == joint.IMAGE
        assert args[1] == joint.TOP and args[args.index('--clock') + 1] == joint.CLOCK
        assert args[args.index('--period-ps') + 1] == '1200'
        assert '--yosys-preserve-hierarchy' in args and args[args.index('--io-delay') + 1] == '0.25'
        assert all(f'{name}={count}' in args for name, count in joint.MACROS.items())
        output.mkdir()
        if change == 'driver':
            monkeypatch.setattr(joint, 'verilator_qualification', lambda *a, **kw: (None, {'path': 1}, True, True))
        if change == 'behavioral':
            (dut / 'rtl' / joint.MODELS).write_bytes(b'changed')
        if change == 'tool':
            monkeypatch.setattr(joint, 'tool_inputs', lambda root: {'other': 'changed'})
        profile = dict(base_image_id='other' if change == 'image' else joint.IMAGE)
        manifest = dict(hierarchy_profile=profile, tool_image_id='image', expected_sram_macros=joint.MACROS,
                        emitted_sha256=inputs['emitted'], excluded_simulation_models=[joint.MODELS],
                        inputs=dict(rtl_files=[] if change == 'rtl' else inputs['rtl_files']))
        (output / 'manifest.json').write_text(json.dumps(manifest))
        coverage = dict(passed=True, image='image', input_sha256=dict(sdc='fixture', odb='old' if change == 'odb' else 'fixture'),
                        sram_macros=dict(passed=True, actual={} if change == 'macro' else joint.MACROS))
        gate.write_text(json.dumps(dict(passed=True, mapping=dict(passed=True), constraint_coverage=coverage,
                                        report_sha256='old' if change == 'stale' else 'fixture')))
        sdc = SDC
        if change == 'extra':
            sdc += SDC.splitlines()[-1].replace('data[0]', 'extra') + '\n'
        if change == 'wrong_bit':
            sdc = SDC.replace('data[0]', 'data[1]')
        if change == 'direction':
            sdc = SDC.replace('{valid}', '{tmp}').replace('{data[0]}', '{valid}').replace('{tmp}', '{data[0]}')
        for filename, content in [('orfs-work/results/base/1_synth.sdc', sdc),
                                  ('orfs-work/reports/base/synth_stat.txt', STATS), ('synthesis_sta.log', REPORT)]:
            path = output / 'flow' / filename
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content)

    monkeypatch.setattr(joint.ppa, 'main', flow)
    if change == 'none':
        assert joint.qualify(dut, output, 1200, []) == joint.timing_summary(REPORT, STATS, 1200)
        assert gate.exists()
    else:
        with pytest.raises(RuntimeError):
            joint.qualify(dut, output, 1200, [])
        assert not gate.exists()
    assert os.environ['CHIPAGENT_OPENROAD_IMAGE'] == 'previous'
