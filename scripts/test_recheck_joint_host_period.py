"""Clock, provenance and negative timing controls for the linked-period replay."""
import os
from pathlib import Path
import re
import subprocess
import sys

import pytest

import recheck_joint_host_period as replay
from test_qualify_joint_host_ppa import SDC, STATS


REPORT = """Startpoint: input
Endpoint: ff
Path Group: core_clock
Path Type: max
   27.902 slack (MET)
Startpoint: ff
Endpoint: data[0]
Path Group: vclk_core_clock
Path Type: max
  775.381 slack (MET)
"""
FAIL_IO = REPORT.replace('775.381 slack (MET)', '-49.619 slack (VIOLATED)')


def test_non_round_period_and_indexed_port():
    text = replay.period_sdc(SDC, 1200, 1001)
    assert text.count('250.25') == 2
    assert text.count('period 1001') == 2
    assert replay.joint.check_constraints(text, 1001) == {'valid': 'input', 'data[0]': 'output'}


@pytest.mark.parametrize('source', [SDC.replace('300.0000', '299.0000', 1),
                                    SDC + 'set_false_path -from [all_inputs]\n',
                                    SDC.replace('valid', 'invalid port'), SDC.replace('data[0]', 'valid')])
def test_no_repair_of_wrong_source_constraints(source):
    with pytest.raises(RuntimeError):
        replay.period_sdc(source, 1200, 1000)


@pytest.mark.parametrize('report', [REPORT.split('Startpoint: ff')[0], REPORT + 'Startpoint: missing',
                                    REPORT.replace('Type: max', 'Type: min', 1), REPORT.rsplit('\n', 2)[0],
                                    REPORT.replace('Endpoint: ff\n', ''), REPORT.replace('27.902', '-27.902'),
                                    FAIL_IO.replace('-49.619', '49.619')])
def test_partial_path_reports(report):
    with pytest.raises(RuntimeError):
        replay.path_reports(report)


@pytest.mark.parametrize('filename', ['1_1_yosys_canonicalize.rtlil', '1_2_yosys.v', '1_synth.odb', '1_synth.sdc'])
def test_mapped_outputs_match_orfs(tmp_path, filename):
    logs = tmp_path / 'logs/base'
    results = tmp_path / 'results/base'
    for path in (logs, results):
        path.mkdir(parents=True)
    for name in ('1_1_yosys_canonicalize.rtlil', '1_2_yosys.v', '1_synth.odb', '1_synth.sdc'):
        data = results / name
        data.write_text(name)
        with (logs / (data.stem + '.log')).open('a') as f:
            if data.suffix == '.rtlil':
                f.write('End of script.\n')
            stats = '' if data.suffix == '.sdc' else '2 198 '
            f.write(f"{data.stem}    {data.suffix}    {stats}{replay.sha(data, 'sha1')[:20]}\n")
    assert results / '1_synth.odb' in replay.mapped_files(tmp_path)
    (results / filename).write_text('different result')
    error = ValueError if filename.endswith('.rtlil') else RuntimeError
    with pytest.raises(error, match='differs|does not match'):
        replay.mapped_files(tmp_path)


@pytest.fixture
def inputs(tmp_path, monkeypatch):
    monkeypatch.setattr(replay, 'ROOT', tmp_path)
    dut = tmp_path / '.artifacts/dut'
    (dut / 'verilator').mkdir(parents=True)
    (dut / 'verilator' / replay.joint.VERILATOR_LOCK).touch()
    run = dut.parent / 'mapped'
    run.mkdir()
    monkeypatch.setattr(replay.joint, 'host_inputs', lambda dut: {})
    monkeypatch.setattr(replay.joint, 'inventory', lambda *args: replay.MACROS)
    record = ({}, 1200, SDC, replay.path_reports(FAIL_IO), STATS)
    monkeypatch.setattr(replay, 'verify_run', lambda *args: (*record, {}))
    return dut, run, record


def test_replay_first_then_budget_for_passing_period(inputs, monkeypatch):
    dut, run, _ = inputs
    calls = []

    def measure(*, constraints, period, **kwargs):
        calls.append((constraints, period))
        return FAIL_IO if period == 1200 else REPORT

    monkeypatch.setattr(replay, 'measure', measure)
    result = replay.recheck(dut, run, 1500, 30, 1)
    assert calls == [(SDC, 1200), (replay.period_sdc(SDC, 1200, 1500), 1500)]
    assert result['mapping_period_ps'] == 1200 and result['period_ps'] == 1500
    assert result['service_cycles_per_frame_at_60_hz'] == 11111111
    assert not result['physical_timing_qualified'] and not result['fps_qualified']
    assert not list(run.iterdir())


def test_recheck_from_source_compares_again_after_probe(inputs, monkeypatch):
    dut, run, _ = inputs
    tool = dut.parent / 'firtool'
    calls = []

    def emit(directory, firtool, *, replay):
        assert directory == dut and firtool == tool and replay
        return lambda: {'measurements': len(calls)}

    def measure(*, period, **kwargs):
        calls.append(period)
        return FAIL_IO if period == 1200 else REPORT

    monkeypatch.setattr(replay.joint, 'emit_for_mapping', emit)
    monkeypatch.setattr(replay, 'measure', measure)
    with pytest.raises(RuntimeError, match='Host or mapping changed'):
        replay.recheck(dut, run, 1500, 30, 1, firtool=tool)
    assert calls == [1200, 1500]


def test_reject_changed_baseline(inputs, monkeypatch):
    dut, run, _ = inputs
    monkeypatch.setattr(replay, 'measure', lambda **kwargs: FAIL_IO.replace('ff', 'other'))
    with pytest.raises(RuntimeError, match='did not reproduce'):
        replay.recheck(dut, run, 1500, 30, 1)


def test_no_budget_for_negative_io_slack(inputs, monkeypatch):
    dut, run, _ = inputs
    monkeypatch.setattr(replay, 'measure', lambda **kwargs: FAIL_IO)
    with pytest.raises(RuntimeError, match='vclk_core_clock'):
        replay.recheck(dut, run, 1000, 30, 1)


def test_reject_changed_database(inputs, monkeypatch):
    dut, run, record = inputs
    scans = iter(['before', 'after'])
    monkeypatch.setattr(replay, 'verify_run', lambda *args: (*record, {'odb': next(scans)}))
    monkeypatch.setattr(replay, 'measure', lambda **kwargs: FAIL_IO if kwargs['period'] == 1200 else REPORT)
    with pytest.raises(RuntimeError, match='changed during'):
        replay.recheck(dut, run, 1500, 30, 1)


def test_search_returns_measured_adjacent_periods_when_critical_path_changes(inputs, monkeypatch):
    dut, run, record = inputs
    calls = []

    def slack(value):
        return f'{value:.3f} slack ({"MET" if value >= 0 else "VIOLATED"})'

    def timing(period):
        # Core starts out worst, then I/O takes over as its delay grows.
        return (REPORT.replace('27.902 slack (MET)', slack(period - 1342.125))
                .replace('775.381 slack (MET)', slack(.75 * (period - 1360.5))))

    def measure(*, constraints, period, **kwargs):
        calls.append(period)
        assert constraints == (SDC if period == 1200 else replay.period_sdc(SDC, 1200, period))
        return timing(period)

    saved = replay.path_reports(timing(1200))
    monkeypatch.setattr(replay, 'verify_run', lambda *args: (*record[:3], saved, STATS, {}))
    monkeypatch.setattr(replay, 'measure', measure)
    result = replay.recheck(dut, run, 2000, 30, 1, search=True)
    assert calls[:2] == [1200, 2000] and {1360, 1361} <= set(calls)
    assert len(calls) == len(set(calls)) <= 22
    assert result['period_ps'] == 1361 and result['adjacent_failed_period_ps'] == 1360
    assert result['setup_slack_ps'] == {'core_clock': 18.875, 'vclk_core_clock': .375}
    assert result['service_cycles_per_frame_at_60_hz'] == 10**12 // 1361 // 60
    assert not result['physical_timing_qualified'] and not result['fps_qualified']


def test_search_keeps_passing_baseline_and_rejects_missing_bracket():
    def no_probe(_):
        pytest.fail('unexpected measurement')

    assert replay.find_period(1200, REPORT, 2000, no_probe) == (1200, REPORT, None)
    with pytest.raises(RuntimeError, match='limit'):
        replay.find_period(1200, FAIL_IO, 2000, lambda _: FAIL_IO)
    with pytest.raises(RuntimeError, match='limit'):
        replay.find_period(1200, FAIL_IO, 1200, no_probe)
    for limit in (0, 1199, 1500.5, True):
        with pytest.raises(RuntimeError, match='whole ps'):
            replay.find_period(1200, FAIL_IO, limit, no_probe)


def test_search_respects_rounded_violation_and_partial_reports():
    failed = FAIL_IO.replace('-49.619', '-0.000')
    passed = REPORT.replace('775.381', '0.000')
    def probe(period):
        return passed if period >= 17 else failed

    assert replay.find_period(10, failed, 100, probe) == (17, passed, 16)
    with pytest.raises(RuntimeError, match='Incomplete'):
        replay.find_period(10, failed, 100, lambda p: passed if p == 100 else 'Startpoint: incomplete')


def test_search_rejects_changed_mapping_after_a_passing_trial(inputs, monkeypatch):
    dut, run, record = inputs
    scans = iter(['original', 'changed'])
    monkeypatch.setattr(replay, 'verify_run', lambda *args: (*record, {'odb': next(scans)}))
    monkeypatch.setattr(replay, 'measure', lambda **kw: FAIL_IO if kw['period'] == 1200 else REPORT)
    with pytest.raises(RuntimeError, match='changed during'):
        replay.recheck(dut, run, 1500, 30, 1, search=True)


@pytest.mark.skipif(os.environ.get('OPENGPU_PERIOD_INTEGRATION') != '1', reason='explicit OpenROAD fixture')
def test_tiny_linked_sram(tmp_path, monkeypatch):
    from verify_ppa_sram_macros import NETLIST, M32, M64
    rtl = tmp_path / 'rtl'
    rtl.mkdir()
    tiny = NETLIST.replace('module Top(', f'module {replay.TOP}(').replace('clock', replay.CLOCK)
    for name in ('Pair', replay.TOP):
        module = re.search(r'(?s)module ' + name + r'\(.*?endmodule', tiny)[0]
        (rtl / (name + '.sv')).write_text(module + '\n')
    run = tmp_path / 'mapped'
    sram = Path(os.environ.get('OPENGPU_PERIOD_SRAM', replay.ROOT / replay.joint.SRAM / 'generated'))
    monkeypatch.setenv('CHIPAGENT_OPENROAD_IMAGE', replay.joint.IMAGE)
    subprocess.run([sys.executable, '-B', str(replay.ROOT / 'scripts/qualify_ppa.py'), str(rtl), replay.TOP,
                    '--stage', 'synthesis', '--clock', replay.CLOCK, '--period-ps', '1000', '--io-delay', '.25',
                    '--synthesis-engine', 'yosys', '--yosys-preserve-hierarchy', '--sram-root', str(sram),
                    '--expected-sram-macro', M32 + '=2', '--expected-sram-macro', M64 + '=1',
                    '--docker-cpus', '1', '--docker-memory-gib', '2', '--coverage-memory-gib', '1',
                    '--timeout', '420', '--output', str(run)], check=True)
    flow = run / 'flow'
    work = flow / 'orfs-work'
    chipagent = os.environ.get('CHIPAGENT_DIR', str(replay.ROOT.parent / 'chipagent'))
    monkeypatch.syspath_prepend(chipagent)
    manifest = replay.strict_json(run / 'manifest.json')
    replay.check_flow(work, manifest['inputs'], replay.strict_json(flow / 'flow_manifest.json'))
    replay.mapped_files(work)
    odb = work / 'results/base/1_synth.odb'
    sdc = odb.with_suffix('.sdc').read_text()
    script = (flow / 'synthesis_sta.tcl').read_text()
    image = manifest['tool_image_id']
    stats = (work / 'reports/base/synth_stat.txt').read_text()

    def measure(target):
        source = sdc if target == 1000 else replay.period_sdc(sdc, 1000, target)
        return replay.measure(odb, work / 'designs/asap7' / replay.TOP, image, script, source, target, 90, 2)

    # This is an isolated three-macro fixture. It must fail the product inventory.
    with pytest.raises(RuntimeError, match='SRAM inventory'):
        measure(1000)
    monkeypatch.setattr(replay, 'MACROS', {M32: 2, M64: 1})
    assert replay.path_reports(measure(1000)) == replay.path_reports((flow / 'synthesis_sta.log').read_text())
    assert replay.joint.timing_summary(measure(1200), stats, 1200)['synthesis_clock_hz'] == 833333333
    assert replay.joint.check_constraints(sdc, 1000) == replay.joint.delay_ports(rtl / (replay.TOP + '.sv'))
    replay.joint.timing_summary(measure(3883), stats, 3883)
    baseline = measure(100)
    with pytest.raises(RuntimeError, match='vclk_core_clock'):
        replay.joint.timing_summary(baseline, stats, 100)
    passing, report, failing = replay.find_period(100, baseline, 1001, measure)
    assert (failing, passing) == (166, 167)
    assert replay.joint.timing_summary(report, stats, passing)['setup_slack_ps']['vclk_core_clock'] > 0
    assert odb.with_suffix('.sdc').read_text() == sdc
