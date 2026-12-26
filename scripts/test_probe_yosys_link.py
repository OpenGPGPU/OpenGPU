"""A structural link may only omit the explicitly modelled child instances."""
from collections import Counter

import pytest

import probe_yosys_link as probe
from verify_yosys_checkpoint import sha


def test_reused_cut_below_a_retained_sibling_counts_both_occurrences():
    # A logical SRAM in the hierarchy is a physical master in the inventory.
    children = {'Top': {'Mid': 1, 'Leaf': 3}, 'Mid': {'Leaf': 1, 'ram': 2}, 'Leaf': {}}
    cells = {'Top': {'buf': 1}, 'Mid': {'ram': 2}, 'Leaf': {'buf': 10}}
    kept, cuts, real = probe.plan_link('Top', children, cells, 13)
    assert kept == {'Top': 1, 'Mid': 1}
    assert cuts == {'Leaf': 4}
    assert real == {'buf': 1, 'ram': 2}
    kept, cuts, real = probe.plan_link('Top', children, cells, 43)
    assert kept == {'Top': 1, 'Mid': 1, 'Leaf': 4}
    assert not cuts and real == {'buf': 41, 'ram': 2}
    with pytest.raises(ValueError, match='Local cell count'):
        probe.plan_link('Leaf', children, cells, 9)


def test_only_checked_zero_based_buses_are_modelled(tmp_path):
    module = tmp_path / 'Child'
    module.mkdir()
    path = module / 'partition.rtlil'
    path.write_text('autoidx 1\nmodule \\Child\n  wire width 2 input 1 \\data\n  wire output 2 \\ack\nend\n')
    checked = {'Child': {'partition_sha256': sha(path)}}
    ports = probe.ports_for('Child', tmp_path, checked)
    assert ports == {'data': ('input', 2), 'ack': ('output', 1)}
    probe.write_boundaries(tmp_path, {'Child': ports})
    assert 'bus(data) { bus_type : bits2; direction : input;' in (tmp_path / 'cut.lib').read_text()
    assert 'pin(ack) { direction : output;' in (tmp_path / 'cut.lib').read_text()
    assert 'PIN data[1]\n    DIRECTION INPUT' in (tmp_path / 'cut.lef').read_text()
    path.write_text(path.read_text().replace('width 2', 'width 2 upto'))
    with pytest.raises(ValueError, match='input changed'):
        probe.ports_for('Child', tmp_path, checked)
    checked['Child']['partition_sha256'] = sha(path)
    with pytest.raises(ValueError, match='Unsupported boundary'):
        probe.ports_for('Child', tmp_path, checked)


def test_require_all_pins_directions_masters_and_a_completed_link(tmp_path):
    views = {'Top': {'done': ('output', 1)}, 'Child': {'data': ('input', 2)}}
    expected = Counter(buf=3, Child=1)
    pins = 'Top done OUTPUT\nChild data[0] INPUT\nChild data[1] INPUT\n'
    counts = 'Child 1\nbuf 3\n'
    log = 'LINK_PEAK_BYTES 1234\n'
    good = {'pins.txt': pins, 'counts.txt': counts, 'link.log': log}

    def check(**overrides):
        for name, content in (good | overrides).items():
            (tmp_path / name).write_text(content)
        return probe.check_link(tmp_path, views, expected)

    assert check() == 1234
    for name, contents in {
        'pins.txt': [pins.replace('OUTPUT', 'INPUT'), pins.replace('[1]', '[0]'), pins.split('Child')[0]],
        'counts.txt': [counts.replace('buf 3', 'buf 4'), counts + 'Child 1\n', 'buf 3\n'],
        'link.log': ['', log * 2, 'Creating black box Child\n' + log, 'LINK_PEAK_BYTES 0\n'],
    }.items():
        for invalid in contents:
            with pytest.raises(ValueError):
                check(**{name: invalid})
