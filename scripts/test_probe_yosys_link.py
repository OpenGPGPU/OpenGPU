"""A structural link may only omit the explicitly modelled child instances."""
from collections import Counter
from types import SimpleNamespace

import pytest

import probe_yosys_link as probe
from verify_yosys_checkpoint import sha


def test_pruning_must_match_the_retained_histogram_and_peak(tmp_path):
    log = 'Removed 4 unused instances and 3 unused nets.\nPRUNE_PEAK_BYTES 120\n'

    def check(text=log, cells='inv 3\nbuf 2\n'):
        (tmp_path / 'link.log').write_text(text)
        (tmp_path / 'retained.txt').write_text(cells)
        return probe.check_pruning(tmp_path, {'inv': 3, 'buf': 2}, 9, 100)

    assert check() == dict(retained_master_types=2, removed_instances=4, cgroup_peak_bytes=120)
    for bad in [log * 2, log.replace('120', '99'), log.replace('4 unused', '0 unused')]:
        with pytest.raises(ValueError):
            check(text=bad)
    with pytest.raises(ValueError, match='master counts'):
        check(cells='inv 2\nbuf 3\n')


def test_whole_root_liveness_is_never_applied_to_a_cut_or_its_children(monkeypatch):
    children = {'Top': {'Leaf': 2}, 'Leaf': {}}
    cells = {'Top': {'buf': 1}, 'Leaf': {'buf': 3}}
    args = SimpleNamespace(link_cell_limit=4, link_descendants=1)
    seen = {}

    def partition(name, plan, *rest):
        seen[name] = rest[-1]
        return dict(real_instances=sum(plan[2].values()), cgroup_peak_bytes=30)

    monkeypatch.setattr(probe, 'link_partition', partition)
    def run():
        probe.probe_link('Top', children, cells, {}, None, args, None, None, '', {'buf': 5})

    run()
    assert seen == {'Top': None, 'Leaf': None}
    seen.clear()
    args.link_cell_limit = 7
    run()
    assert seen == {'Top': {'buf': 5}}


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


def test_recursive_links_expand_repeated_children_and_count_each_worker_once():
    children = {'Top': {'Mid': 3, 'Leaf': 1}, 'Mid': {'Leaf': 2}, 'Leaf': {'ram': 1}}
    cells = {'Top': {'buf': 1}, 'Mid': {'buf': 2}, 'Leaf': {'ram': 1, 'buf': 3}}
    seen = []

    def run(name, plan, cancel):
        assert not cancel.is_set()
        seen.append(name)
        _, cuts, real = plan
        return dict(real_instances=sum(real.values()), boundary_instances=dict(cuts),
                    cgroup_peak_bytes=900 if name == 'Mid' else 20)

    report = probe.link_subtrees('Top', children, cells, 5, 2, run)
    assert sorted(seen) == ['Leaf', 'Mid', 'Top']
    assert report['boundary_instances'] == {'Mid': 3} and report['real_instances'] == 5
    assert report['hierarchy'] == dict(definitions=3, processes=3, expanded_instances=35,
                                       loaded_instances=11, largest_worker='Mid', largest_worker_peak_bytes=900)
    seen.clear()
    report = probe.link_subtrees('Top', children, cells, 35, 1, run)
    assert seen == ['Top'] and report['hierarchy']['expanded_instances'] == report['real_instances'] == 35


def test_recursive_link_requires_every_cut_to_pass():
    children = {'Top': {'Leaf': 3}, 'Leaf': {}}
    cells = {'Top': {'buf': 1}, 'Leaf': {'buf': 4}}

    def broken(name, plan, cancel):
        if name == 'Leaf':
            raise ValueError('Child failed')
        return dict(real_instances=1, cgroup_peak_bytes=20)

    with pytest.raises(ValueError, match='Child failed'):
        probe.link_subtrees('Top', children, cells, 4, 1, broken)
    with pytest.raises(ValueError, match='Local cell count'):
        probe.link_subtrees('Top', children, cells, 3, 1, broken)
    with pytest.raises(ValueError, match='Expanded link count'):
        probe.link_subtrees('Top', children, cells, 4, 1, lambda *args: dict(real_instances=1))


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
