"""Negative controls for endpoint ownership and the uncut reference."""
import json
from pathlib import Path
import subprocess
import sys
from types import SimpleNamespace

import pytest

import probe_yosys_setup as setup
from probe_yosys_setup import Probe, summarize
from verify_yosys_checkpoint import sha


BATCHES = """COUNT 4 2
e0/D launch/D
e1/D capture/D
LINKED 4
e1/D -2.0001 core_clock
e1/D -1.99 vclk_core_clock
e0/D 1.01 core_clock
END
COUNT 2 2
y2 y[0]
y3 y[1]
LINKED 2
y2 1 vclk_core_clock
y3 constant
END
"""
REFERENCE = """LINKED 5
launch/D 1.01
capture/D -2
y[0] 1
END
"""


INVENTORY = """LINKED_MASTER batch0 DFFHQNx1_ASAP7_75t_SL 2 120
LINKED_MASTER batch0 buf 2 24
LINKED_MASTER batch1 buf 1 24
"""
UNCUT = """LINKED_MASTER reference DFFHQNx1_ASAP7_75t_SL 2 120
LINKED_MASTER reference buf 3 24
"""


def analyze(directory, data=BATCHES, reference=REFERENCE, log='CHECKED_BOUNDARY 2\nCHECKED_BOUNDARY 1\n',
            inventory=INVENTORY, uncut=UNCUT, compare=True, buffering=None):
    (directory / 'paths').write_text(data)
    (directory / 'reference').write_text(reference)
    (directory / 'reference.log').write_text(uncut)
    (directory / 'reference_peak').write_text('123456')
    (directory / 'reach.log').write_text(inventory + log)
    probe = Probe('Top', 'clock', 1000, 1, {'y[0]', 'y[1]'}, [])
    args = SimpleNamespace(compare_setup=compare, setup_cell_limit=4)
    buf = 'buf'
    if buffering:
        buf = 'BUFx2_ASAP7_75t_SL'
        args.setup_max_fanout = 4
        (directory / 'buffering').write_text(buffering)
    return summarize(args, directory, probe, {'DFFHQNx1_ASAP7_75t_SL': 2, buf: 1 if buffering else 3},
                     {'DFFHQNx1_ASAP7_75t_SL': 120, buf: 24})


def test_each_target_counted_once(tmp_path):
    summary = analyze(tmp_path)
    assert 'buffering' not in summary
    assert summary['batches'] == 2 and summary['loaded_cells'] == 6
    assert summary['linked_instances'] == 5 and summary['linked_area_um2'] == 312 / 1e6
    assert summary['target_pins'] == 4 and summary['constant_pins'] == 1
    assert summary['disconnected_copy_pins'] == 3
    assert summary['estimated_period_ps']['vclk_core_clock to vclk_core_clock'] == 998
    assert summary['estimated_period_ps']['vclk_core_clock to core_clock'] == pytest.approx(1000 + 1.99 / .75)
    assert summary['suggested_trial_ps'] == 1003
    assert summary['reference_max_error_ps'] == pytest.approx(.0001)
    assert summary['groups']['core_clock'] == dict(endpoints=2, worst_slack_ps=-2.0001,
                                                  worst_endpoint='capture/D', violations=1,
                                                  total_negative_slack_ps=-2.0001)
    assert summary['groups']['vclk_core_clock']['worst_slack_ps'] == 1


@pytest.mark.parametrize('old,new', [
    ('e1/D -2.0001', 'e1/D -2.3'),
    ('e0/D 1.01', 'e0/D nan'),
    ('e0/D 1.01 core_clock\n', ''),
    ('e0/D 1.01', 'e0/D constant'),
    ('e1/D capture/D', 'e1/D launch/D'),
    ('COUNT 4 2', 'COUNT 5 2'),
    ('LINKED 4', 'LINKED 3'),
    ('y3 y[1]', 'y3 y[2]'),
    ('y2 1', 'y2 1 vclk_core_clock\ny2 1'),
    ('y2 1', 'y4 1'),
    ('y3 constant\nEND', 'y3 constant'),
])
def test_incomplete_or_inconsistent_path_inventory(tmp_path, old, new):
    with pytest.raises(ValueError):
        analyze(tmp_path, BATCHES.replace(old, new))


def test_violation_must_match_even_near_zero(tmp_path):
    with pytest.raises(ValueError, match='Setup differs'):
        analyze(tmp_path, BATCHES.replace('-2.0001', '-.0001'), REFERENCE.replace('-2', '0'))


def test_bad_link(tmp_path):
    with pytest.raises(ValueError, match='link diagnostic'):
        analyze(tmp_path, log='creating black box Leaf')


def test_missing_constraint_check(tmp_path):
    with pytest.raises(ValueError, match='boundary checks'):
        analyze(tmp_path, log='CHECKED_BOUNDARY 1\n')


@pytest.mark.parametrize('change', [
    INVENTORY.replace('buf 2', 'buf 1'),
    INVENTORY.replace('buf 2 24', 'buf 2 25'),
    INVENTORY.replace('batch1', 'batch0'),
    INVENTORY.replace('buf 1', 'srambank_unknown 1'),
    INVENTORY.replace('batch1', 'reference'),
    INVENTORY.replace('batch1', 'batch2'),
    INVENTORY.replace('batch0 DFF', 'batch1 DFF'),
    INVENTORY.replace('buf 1', 'buf 2').replace('SL 2', 'SL 1'),
])
def test_linked_counts_are_mandatory_without_a_flat_reference(tmp_path, change):
    with pytest.raises(ValueError):
        analyze(tmp_path, inventory=change, compare=False)


def test_linked_reference_masters_are_checked_independently(tmp_path):
    with pytest.raises(ValueError, match='inventory differs in reference'):
        analyze(tmp_path, uncut=UNCUT.replace('buf 3', 'buf 4').replace('SL 2', 'SL 1'))


def measured(period, estimate=915):
    slack = period - 914.04
    return dict(period_ps=period, suggested_trial_ps=estimate, linked_instances=4, linked_area_um2=0.3,
                sequential_instances=2, input_bits=1, output_bits=1, target_pins=3, constant_pins=0,
                sram_instances={}, groups={
                    'core_clock': dict(endpoints=2, worst_slack_ps=slack, violations=int(slack < 0)),
                    'vclk_core_clock': dict(endpoints=1, worst_slack_ps=slack + 100, violations=0)})


@pytest.mark.parametrize('start,estimate,reruns', [
    (1000, 915, [915, 914]), (914, 915, [915]), (915, 915, [914]),
    (1000, 916, [916, 915, 914]), (1000, 914, [914, 915]),
])
def test_confirmation_measures_both_periods_and_reuses_the_first(start, estimate, reruns):
    visits = []

    def trial(period):
        visits.append(period)
        return measured(period)

    result = setup.confirm(measured(start, estimate), trial)
    assert visits == reruns
    assert result['period_ps'] == 915 and result['adjacent_failed_period_ps'] == 914
    assert result['synthesis_clock_hz'] == 10**12 // 915
    assert result['adjacent_groups']['core_clock']['violations'] == 1
    assert result['groups']['core_clock']['violations'] == 0


@pytest.mark.parametrize('bad', ['no-io', 'sram', 'area', 'period', 'all-positive', 'all-negative'])
def test_unconfirmed_boundary_rejected(bad):
    def trial(period):
        result = measured(period)
        if bad == 'no-io':
            del result['groups']['vclk_core_clock']
        elif bad == 'sram':
            result['sram_instances'] = {'wrong': 1}
        elif bad == 'area':
            result['linked_area_um2'] += 1
        elif bad == 'period':
            result['period_ps'] += 1
        else:
            result['groups'] = measured(1000 if bad == 'all-positive' else 900)['groups']
        return result

    with pytest.raises(ValueError):
        setup.confirm(measured(1000), trial)


def test_repeated_owner_in_different_batches(tmp_path):
    data = BATCHES.replace('y2', 'e0/D')
    with pytest.raises(ValueError, match='sequential owner'):
        analyze(tmp_path, data)


@pytest.mark.parametrize('change', ['input', 'output', 'image', 'sram', None])
def test_joint_profile_and_delay_ports_match_the_actual_rtl(tmp_path, monkeypatch, change):
    inputs = dict(clock_port=setup.CLOCK, clock_period=1000, cell_vt='SLVT', corner='TC', io_delay_percent=.25)
    manifest = tmp_path / 'manifest.json'
    image = setup.IMAGE if change != 'image' else 'other'
    manifest.write_text(json.dumps(dict(inputs=inputs, hierarchy_profile=dict(base_image_id=image))))
    macros = dict(setup.MACROS)
    if change == 'sram':
        narrow, wide = macros
        macros[narrow] -= 1
        macros[wide] += 1
    source = dict(top=setup.TOP, expanded_sram_instances=macros, source_manifest_sha256=sha(manifest))
    (tmp_path / (setup.TOP + '.sv')).write_text(
        f'module {setup.TOP}(input {setup.CLOCK}, input [1:0] d, output y); endmodule\n')
    ports = {setup.CLOCK: ('input', 1), 'd': ('input', 2), 'y': ('output', 1)}
    if change in ('input', 'output'):
        ports['renamed'] = ports.pop('d' if change == 'input' else 'y')
    monkeypatch.setattr(setup, 'ports_for', lambda *unused: ports)
    args = SimpleNamespace(qualification=tmp_path, rtl=tmp_path, setup_period_ps=None, compare_setup=False)
    parameters = (args, tmp_path, tmp_path, source, {}, tmp_path, setup.TOP, '')
    if change:
        with pytest.raises(ValueError, match='delay ports differ|setup profile'):
            setup.prepare(*parameters)
    else:
        probe = setup.prepare(*parameters)
        assert probe.clock == setup.CLOCK and probe.input_bits == 2 and probe.outputs == {'y'}


@pytest.mark.parametrize('fail', [False, True])
def test_parallel_setup_collects_in_order_and_propagates_failure(tmp_path, fail):
    for i in range(3):
        stem = f'batch{i}'
        (tmp_path / (stem + '.pins')).write_text(f'p{i}\n')
        for suffix in ('.v', '.boundary'):
            (tmp_path / (stem + suffix)).touch()
    # Force batch 1 to reach the end before batch 0 without depending
    # on the relative speed of the workers.
    fake = """
workers=2
openroad() {
    if test "$STEM" = batch0; then
        while ! test -e completed; do sleep .01; done
    fi
    echo "$STEM"
    echo "$STEM" > "$STEM.paths"
    if test "$STEM" = batch1; then
        touch completed
        return "$result"
    fi
}
"""
    script = fake + f'result={int(fail)}\n' + setup.RUN.replace('/out/paths', 'all')
    process = subprocess.run(['bash', '-ec', script], cwd=tmp_path, capture_output=True, text=True, timeout=10)
    if fail:
        assert process.returncode and 'batch1' in process.stderr
        assert (tmp_path / 'all').read_text().splitlines() == ['p0', 'batch0']
    else:
        assert process.returncode == 0, process.stderr
        assert process.stdout.splitlines() == ['batch0', 'batch1', 'batch2']
        assert (tmp_path / 'all').read_text().splitlines() == ['p0', 'batch0', 'p1', 'batch1', 'p2', 'batch2']


def test_buffered_counts_and_flat_reference(tmp_path):
    buf = 'BUFx2_ASAP7_75t_SL'
    reference = REFERENCE.replace('launch/D', 'e0/D').replace('capture/D', 'e1/D').replace('y[0]', 'y2')
    options = dict(inventory=INVENTORY.replace('buf', buf), uncut=UNCUT.replace('buf', buf),
                   buffering=f'{buf} 4 1 2 5 3')
    summary = analyze(tmp_path, reference=reference, **options)
    assert summary['linked_instances'] == 5 and summary['linked_area_um2'] == 312 / 1e6
    assert summary['buffering'] == dict(master=buf, pin_limit=4, trees=1, added_instances=2,
                                        added_um2=48 / 1e6, max_before=5, max_after=3)
    assert summary['groups']['core_clock']['worst_endpoint'] == 'capture/D'
    assert summary['reference_max_error_ps'] == pytest.approx(.0001)
    with pytest.raises(ValueError, match='Unexpected or repeated endpoint'):
        analyze(tmp_path, **options)
    # Still require the linked owners to match if the uncut link is disabled.
    options['buffering'] = f'{buf} 4 1 3 9 3'
    with pytest.raises(ValueError, match='inventory differs'):
        analyze(tmp_path, compare=False, **options)


@pytest.mark.parametrize('record', ['4 0 0 5 5', '4 0 0 4 3', '4 2 2 5 3', '3 1 2 5 3', '4 1 2 5 6'])
def test_bad_repair_counts_rejected(tmp_path, record):
    with pytest.raises(ValueError, match='fanout repair|buffer master'):
        analyze(tmp_path, buffering='BUFx2_ASAP7_75t_SL ' + record)


def test_buffered_trial_cannot_confirm_another_tree():
    tree = {'pin_limit': 4, 'added_instances': 2}
    initial = dict(measured(1000), buffering=tree)
    result = setup.confirm(initial, lambda ps: dict(measured(ps), buffering=tree))
    assert result['buffering'] == tree and 'BUFx2' in result['scope']
    with pytest.raises(ValueError, match='trial period or inventory'):
        setup.confirm(initial, lambda ps: dict(measured(ps), buffering=dict(tree, pin_limit=5)))


@pytest.mark.parametrize('options,reason', [
    (['--setup-max-fanout', '4'], 'require --setup-cell-limit'),
    (['--setup-max-fanout', '1', '--setup-cell-limit', '16'], 'fanout bound'),
])
def test_fanout_option_requires_timing_and_valid_limit(tmp_path, options, reason):
    script = Path(setup.__file__).with_name('report_yosys_area.py')
    command = [sys.executable, '-B', str(script), '.', '.', '--mapping', '.', '--source-worktree', '.',
               '--chipagent-dir', '.', *options]
    result = subprocess.run(command, cwd=tmp_path, text=True, capture_output=True)
    assert result.returncode == 2 and reason in result.stderr
