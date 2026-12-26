"""Negative controls for endpoint ownership and the uncut reference."""
from types import SimpleNamespace

import pytest

from probe_yosys_setup import Probe, summarize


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


def analyze(directory, data=BATCHES, reference=REFERENCE, log='CHECKED_BOUNDARY 2\nCHECKED_BOUNDARY 1\n'):
    (directory / 'paths').write_text(data)
    (directory / 'reference').write_text(reference)
    (directory / 'reference.log').write_text('')
    (directory / 'reference_peak').write_text('123456')
    (directory / 'reach.log').write_text(log)
    probe = Probe('Top', 'clock', 1000, 1, {'y[0]', 'y[1]'}, [])
    return summarize(SimpleNamespace(compare_setup=True, setup_cell_limit=4), directory, probe,
                     {'DFFHQNx1_ASAP7_75t_SL': 2, 'buf': 3})


def test_each_target_counted_once(tmp_path):
    summary = analyze(tmp_path)
    assert summary['batches'] == 2 and summary['loaded_cells'] == 6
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


def test_missing_constraint_check_or_extra_ram(tmp_path):
    with pytest.raises(ValueError, match='boundary checks'):
        analyze(tmp_path, log='CHECKED_BOUNDARY 1\n')
    with pytest.raises(ValueError, match='SRAM ownership'):
        analyze(tmp_path, log='CHECKED_BOUNDARY 1\nCHECKED_BOUNDARY 0\nOWNED_SRAM wrong_cell\n')


def test_repeated_owner_in_different_batches(tmp_path):
    data = BATCHES.replace('y2', 'e0/D')
    with pytest.raises(ValueError, match='sequential owner'):
        analyze(tmp_path, data)
