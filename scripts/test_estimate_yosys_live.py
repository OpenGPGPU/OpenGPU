"""Check the compact driver graph, including separate marks per occurrence."""
from collections import Counter
from pathlib import Path
import re
import subprocess

import pytest

import estimate_yosys_live as live


@pytest.fixture(scope='module')
def binary(tmp_path_factory):
    program = tmp_path_factory.mktemp('reach') / 'trace'
    source = Path(live.__file__).with_name('yosys_reachability.cpp')
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', str(source), '-o', str(program)], check=True)
    return program


PINS = """buf CORE A INPUT
buf CORE Y OUTPUT
inv CORE A INPUT
inv CORE Y OUTPUT
tie CORE_TIEHI Z OUTPUT
mem BLOCK D[1] INPUT
mem BLOCK D[0] INPUT
mem BLOCK Q OUTPUT
""".splitlines()

LEAF = """module Leaf(d, q);
  input [1:0] d;
  wire [1:0] d;
  output [1:0] q;
  buf b (
    .A(d[1]),
    .Y(q[1])
  );
  inv i (
    .A(d[0]),
    .Y(q[0])
  );
endmodule
"""
TOP = r"""module Top(x, out);
  input x;
  output out;
  wire [1:0] first;
  wire [1:0] second;
  wire \source[0] ;
  wire unused;
  wire dead;
  wire loose;
  buf inputDriver (
    .A(x),
    .Y(\source[0] )
  );
  Leaf a (
    .d({ \source[0] , x }),
    .q(first)
  );
  Leaf b (
    .d(first[1:0]),
    .q(second)
  );
  inv last (
    .A(second[0]),
    .Y(out)
  );
  mem ram (
    .D({ first[0], x }),
    .Q()
  );
  tie unusedTie (
    .Z(unused)
  );
  buf feedback (
    .A(dead),
    .Y(dead)
  );
endmodule
"""
CHECKED = dict(Top=dict(instance_types=dict(Leaf=2, buf=2, inv=1, mem=1, tie=1)),
               Leaf=dict(instance_types=dict(buf=1, inv=1)))


def trace(binary, tmp_path, top=TOP):
    for name, text in [('Leaf', LEAF), ('Top', top)]:
        (tmp_path / name).mkdir()
        (tmp_path / name / 'mapped.v').write_text(text)
    commands = '\n'.join(live.plan(PINS, CHECKED, ['Top', 'Leaf'])) + '\n'
    return subprocess.run([str(binary), str(tmp_path)], input=commands, capture_output=True, text=True)


def test_cross_boundary_bit_order_and_live_storage(binary, tmp_path):
    # Only bit 0 from each child is live. The unobserved feedback loop is dead.
    result = trace(binary, tmp_path)
    assert result.returncode == 0, result.stderr
    assert result.stdout.splitlines() == [
        'Top inv 3', 'Top mem 1', 'Top tie 1', 'Top END 0', 'Leaf buf 1', 'Leaf inv 1', 'Leaf END 0']


def test_two_occurrences_need_different_output_bits(binary, tmp_path):
    # b[1] needs a[1] and the escaped input driver. Only the RAM needs a[0].
    result = trace(binary, tmp_path, TOP.replace('.A(second[0])', '.A(second[1])'))
    assert result.returncode == 0, result.stderr
    assert result.stdout.splitlines()[:5] == ['Top buf 3', 'Top inv 2', 'Top mem 1', 'Top tie 1', 'Top END 0']


@pytest.mark.parametrize('change,reason', [
    (('first[1:0]', 'first[2:1]'), 'out-of-range'),
    (('first[1:0]', 'first[0]'), 'width mismatch'),
    (('.Q()', '.Q(out)'), 'multiple drivers'),
    (('.Q()', '.NotAPin()'), 'unknown pin'),
    (('.Q()', '.Q(),\n    .Q()'), 'duplicate pin'),
    (('inv last', 'buf last'), 'inventory differs'),
    (('wire unused;', '(* dont_touch = 1 *)\n  wire unused;'), 'preservation constraint'),
    (('second[0]', 'missing'), 'undeclared net'),
    (('second[0]', 'loose'), 'undriven net'),
])
def test_bad_graph_is_rejected(binary, tmp_path, change, reason):
    result = trace(binary, tmp_path, TOP.replace(*change))
    assert result.returncode and reason in result.stderr and not result.stdout


def test_check_counts_area_and_sram_retention():
    roots = {'Top': dict(module='Top', sram_instances={'mem': 1})}
    sizes = dict(buf=1500, mem=25000)
    totals = dict(Top=dict(buf=6, mem=1))
    lines = ['Top buf 4', 'Top mem 1', 'Top END 0']
    live.summarize(lines, roots, sizes, totals)
    report = roots['Top']['reachability']
    assert report['retained_instances'] == 5 and report['removed_instances'] == 2
    assert report['retained_um2'] == .031
    for invalid in [lines[:-1], lines[::2], lines + lines, ['Top buf 7', *lines[1:]], ['Top bad 1', *lines]]:
        with pytest.raises(ValueError):
            live.summarize(invalid, roots, sizes, totals)


def test_unsupported_lef_pin_lists_are_rejected():
    for invalid in [PINS + [PINS[0]], PINS + ['buf CORE Z INOUT'], PINS + ['mem BLOCK D[3] INPUT']]:
        with pytest.raises(ValueError):
            list(live.inventory(invalid))


FF = 'DFFHQNx1_ASAP7_75t_SL'
FANOUT = f"""module Top(clock, x, y);
  input clock;
  input x;
  output [1:0] y;
  wire launch;
  wire a;
  wire b;
  {FF} src (
    .CLK(clock),
    .D(x),
    .QN(launch)
  );
  Child left (
    .d(launch),
    .q(a)
  );
  Child right (
    .d(launch),
    .q(b)
  );
  {FF} dst0 (
    .CLK(clock),
    .D(a),
    .QN(y[0])
  );
  {FF} dst1 (
    .CLK(clock),
    .D(b),
    .QN(y[1])
  );
endmodule
"""
CHILD = """module Child(d, q);
  input d;
  output q;
  buf load (
    .A(d),
    .Y(q)
  );
endmodule
"""


def setup_cones(binary, directory, limit=4, top=FANOUT, *, ties=0):
    for name, text in [('Child', CHILD), ('Top', top)]:
        (directory / name).mkdir()
        (directory / name / 'mapped.v').write_text(text)
    pins = PINS + [f'{FF} CORE CLK INPUT', f'{FF} CORE D INPUT', f'{FF} CORE QN OUTPUT']
    checked = {'Child': dict(instance_types={'buf': 1}), 'Top': dict(instance_types={FF: 3, 'Child': 2})}
    if ties:
        checked['Top']['instance_types']['tie'] = ties
    plan = '\n'.join(live.plan(pins, checked, ['Top'])) + f' clock {limit}\n'
    return subprocess.run([str(binary), '.', '--setup'], cwd=directory, input=plan, text=True, capture_output=True)


def test_cones_keep_loads_on_both_sides_of_cut(binary, tmp_path):
    result = setup_cones(binary, tmp_path)
    assert result.returncode == 0, result.stderr
    owners = []
    counted = {}
    for path in tmp_path.glob('batch*.pins'):
        header, *rows = path.read_text().splitlines()
        assert int(header.split()[1]) <= 4
        names = [row.split()[1] for row in rows]
        owners.extend(names)
        for row in path.with_suffix('.boundary').read_text().splitlines():
            if ' ' in row:
                key, master = row.split()
                assert key not in counted
                counted[key] = master
        if any(name.startswith('dst') for name in names):
            # One capture cell, one launch cell, both loads on the launch pin.
            netlist = path.with_suffix('.v').read_text()
            assert netlist.count(FF) == 2 and netlist.count('buf ') == 2
            assert netlist.count('.A(n2)') == 2
    assert sorted(owners) == ['dst0/D', 'dst1/D', 'src/D', 'y[0]', 'y[1]']
    assert sorted(counted.values()) == sorted([FF] * 3 + ['buf'] * 2)


def test_cannot_cut_a_single_cone_to_fit(binary, tmp_path):
    result = setup_cones(binary, tmp_path, limit=3)
    assert result.returncode and 'single setup cone exceeds' in result.stderr


def test_preserved_tie_must_be_in_a_link_even_without_a_live_sink(binary, tmp_path):
    top = FANOUT.replace('endmodule', '  tie unused (\n    .Z()\n  );\nendmodule')
    result = setup_cones(binary, tmp_path, top=top, limit=6, ties=1)
    assert result.returncode == 0, result.stderr
    records = [line for f in tmp_path.glob('batch*.boundary') for line in f.read_text().splitlines()]
    assert len([line for line in records if line.endswith(' tie')]) == 1
    assert sum(f.read_text().count('tie g') for f in tmp_path.glob('batch*.v')) == 1
    assert 'Top tie 1' in result.stdout


def test_data_as_clock_fails_closed(binary, tmp_path):
    result = setup_cones(binary, tmp_path, top=FANOUT.replace('.CLK(clock)', '.CLK(x)', 1))
    assert result.returncode and 'expected direct clock' in result.stderr


BUF = 'BUFx2_ASAP7_75t_SL'


def buffered_cones(binary, directory, count, limit=4, *, port='Y', compare=True):
    # Two independent launched nets, plus high-fanout ideal clock and x.
    cells = [('src0', 'x', 'a'), ('src1', 'x', 'b')]
    for i, net in enumerate(['a'] * count + ['b'] * 5 + ['x'] * 6):
        cells.append((f'dst{i}', net, f'y[{i}]'))
    text = f"""module Top(clock, x, y);
  input clock;
  input x;
  output [{len(cells) - 3}:0] y;
  wire a;
  wire b;
"""
    for name, d, q in cells:
        text += f"""  {FF} {name} (
    .CLK(clock),
    .D({d}),
    .QN({q})
  );
"""
    (directory / 'Top').mkdir()
    (directory / 'Top/mapped.v').write_text(text + 'endmodule\n')
    pins = [f'{FF} CORE CLK INPUT', f'{FF} CORE D INPUT', f'{FF} CORE QN OUTPUT',
            f'{BUF} CORE A INPUT', f'{BUF} CORE {port} OUTPUT']
    checked = {'Top': dict(instance_types={FF: len(cells)})}
    commands = '\n'.join(live.plan(pins, checked, ['Top'])) + f' clock 16\n{limit} {int(compare)}\n'
    return subprocess.run([str(binary), '.', '--buffered-setup'], cwd=directory, input=commands,
                          text=True, capture_output=True)


@pytest.mark.parametrize('count,added,depth', [(4, 0, 0), (5, 2, 1), (17, 7, 2), (65, 24, 3)])
def test_buffer_tree_preserves_all_drivers_and_balances_depth(binary, tmp_path, count, added, depth):
    result = buffered_cones(binary, tmp_path, count)
    assert result.returncode == 0, result.stderr
    assert result.stdout.splitlines() == [f'Top {FF} {count + 13}', 'Top END 0']
    master, bound, trees, extra, before, after = (tmp_path / 'buffering').read_text().split()
    assert (master, int(bound), int(trees), int(extra)) == (BUF, 4, 1 + (count > 4), added + 2)
    assert int(before) == max(5, count)
    reference = (tmp_path / 'reference.v').read_text()
    cells = {name: dict(re.findall(r'\.(\w+)\((\w+)\)', ports))
             for name, ports in re.findall(r' ([eg]\d+)\((.*)\);', reference)}
    parents = {pins['Y']: pins['A'] for pins in cells.values() if 'Y' in pins}
    assert len(parents) == added + 2
    loads = Counter(parents.values())
    x = cells['e0']['D']
    for i, (root, levels) in enumerate([(x, 0)] * 2 + [(cells['e0']['QN'], depth)] * count +
                                       [(cells['e1']['QN'], 1)] * 5 + [(x, 0)] * 6):
        assert cells[f'e{i}']['CLK'] == 'clock'
        net = cells[f'e{i}']['D']
        if net != x:
            loads[net] += 1
        for _ in range(levels):
            net = parents[net]
        assert net == root
    assert max(loads.values()) == int(after) <= 4
    owners = [row.split() for f in tmp_path.glob('batch*.boundary')
              for row in f.read_text().splitlines() if ' ' in row]
    assert len(owners) == len(cells) and dict(owners) == {
        name: BUF if 'Y' in pins else FF for name, pins in cells.items()}


def test_preserve_nets_at_limit_and_skip_optional_reference(binary, tmp_path):
    result = buffered_cones(binary, tmp_path, 5, limit=5, compare=False)
    assert result.returncode == 0, result.stderr
    assert (tmp_path / 'buffering').read_text().strip() == f'{BUF} 5 0 0 5 5'
    assert not (tmp_path / 'reference.v').exists()


@pytest.mark.parametrize('options', [{'limit': 1}, {'port': 'Z'}])
def test_invalid_buffer_plan_is_rejected(binary, tmp_path, options):
    result = buffered_cones(binary, tmp_path, 6, **options)
    assert result.returncode and not result.stdout and not (tmp_path / 'buffering').exists()
