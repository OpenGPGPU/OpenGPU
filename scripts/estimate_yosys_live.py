"""Follow drivers through a structural Yosys mapping without a flat OpenDB."""
from collections import defaultdict
from graphlib import TopologicalSorter
from pathlib import Path
import re
import threading
import time

from map_yosys_partitions import SAFE, run_bounded
from verify_yosys_checkpoint import require


PINS = """\
set f [open /out/pins.txt w]
foreach lib [[ord::get_db] getLibs] {
    foreach cell [$lib getMasters] {
        foreach pin [$cell getMTerms] {
            if {[$pin getSigType] ni {POWER GROUND}} {
                puts $f "[$cell getName] [$cell getType] [$pin getName] [$pin getIoType]"
            }
        }
    }
}
close $f
"""


def inventory(lines):
    masters = {}
    for line in lines:
        name, kind, pin, direction = line.split()
        previous, pins = masters.setdefault(name, (kind, {}))
        require(previous == kind and direction in ('INPUT', 'OUTPUT'), 'Unsupported master or direction')
        match = re.fullmatch(r'([a-zA-Z_][a-zA-Z0-9_]*)(?:\[(\d+)\])?', pin)
        require(match and SAFE.fullmatch(name), 'Unsupported pin name')
        base, index = match.groups()
        side, indices = pins.setdefault(base, (direction, set()))
        require(side == direction and index not in indices, 'Inconsistent pin')
        indices.add(index)
    for name, (kind, pins) in sorted(masters.items()):
        yield f'MASTER {name} {kind} {len(pins)}'
        for base, (direction, indices) in sorted(pins.items()):
            require(indices == {None} or indices == set(map(str, range(len(indices)))), 'Invalid bus')
            yield f'{base} {direction} {len(indices)}'


def plan(pins, checked, roots):
    yield from inventory(pins)
    children = {name: sorted(checked.keys() & checked[name]['instance_types'].keys()) for name in sorted(checked)}
    for name in TopologicalSorter(children).static_order():
        require(SAFE.fullmatch(name), 'Unsafe module name')
        masters = checked[name]['instance_types']
        yield f'MODULE {name} {len(masters)}'
        for kind, count in sorted(masters.items()):
            require(SAFE.fullmatch(kind) and count > 0, 'Unsupported instance')
            yield f'{kind} {count}'
    for root in roots:
        require(root in checked, 'Missing hardware root')
        yield 'ROOT ' + root


def summarize(lines, roots, sizes, totals):
    by_root = defaultdict(dict)
    done = set()
    for line in lines:
        root, kind, count = line.split()
        count = int(count)
        require(root in roots and root not in done, 'Unexpected or completed root')
        if kind == 'END':
            require(count == 0, 'Invalid end marker')
            done.add(root)
        else:
            require(kind not in by_root[root] and 0 < count <= totals[root].get(kind, 0), 'Bad live count')
            by_root[root][kind] = count
    require(done == set(roots), 'Incomplete traversal')
    for result in roots.values():
        live = by_root[result['module']]
        for kind, n in result['sram_instances'].items():
            require(live.get(kind) == n, 'SRAM reachability differs')
        result['reachability'] = dict(
            retained_instances=sum(live.values()),
            removed_instances=sum(totals[result['module']].values()) - sum(live.values()),
            retained_um2=sum(n * sizes[k] for k, n in live.items()) / 1e6,
            scope='Driver traversal estimate with non-CORE masters retained. No timing or OpenDB signoff.')
    return dict(by_root)


def analyze(args, directory, results, sizes, checked, totals, image, *, setup=None):
    roots = {r['module']: r for r in results}
    fanout = getattr(args, 'setup_max_fanout', None)
    with (directory / 'pins.txt').open() as pins, (directory / 'plan').open('x') as stream:
        for line in plan(pins, checked, roots):
            print(line, file=stream)
        if setup:
            require(list(roots) == [setup.root], 'Expected a single timing root')
            print(setup.clock, args.setup_cell_limit, file=stream)
            if fanout is not None:
                print(fanout, int(args.compare_setup), file=stream)
    source = Path(__file__).with_name('yosys_reachability.cpp').resolve()
    header = source.with_name('yosys_setup.h')
    option = ' --setup' if setup else ''
    if fanout is not None:
        require(setup is not None, 'Buffer trees require timing')
        option = ' --buffered-setup'
    run = ('cd /tmp; c++ -std=c++17 -O2 /reach.cpp -o /tmp/reach; '
           f'/tmp/reach /parts{option} </out/plan >/out/live; ')
    if fanout is not None:
        run += 'mv buffering /out/; '
        if args.compare_setup:
            run += 'mv reference.v /out/; '
    workers = args.setup_workers if setup else 1
    if setup:
        run += f'workers={workers}; source /out/run.sh; '
    start = time.monotonic()
    run_bounded([f'--cpus={workers}', f'--memory={args.memory_gib}g', f'--memory-swap={args.memory_gib}g',
                 '-v', f'{directory}:/out', '-v', f'{source}:/reach.cpp:ro',
                 '-v', f'{header}:/yosys_setup.h:ro', *(setup.mounts if setup else []),
                 '-v', f'{args.output}/parts:/parts:ro', '--entrypoint', 'bash', image, '-ec',
                 run + 'cat /sys/fs/cgroup/memory.peak >/out/peak'],
                directory / 'reach.log', args.timeout, threading.Event())
    elapsed = round(time.monotonic() - start, 2)
    counts = summarize((directory / 'live').read_text().splitlines(), roots, sizes, totals)
    peak = int((directory / 'peak').read_text())
    require(peak > 0, 'Invalid reachability worker peak')
    for result in results:
        result['reachability'].update(worker_peak_bytes=peak, worker_seconds=elapsed)
    return counts
