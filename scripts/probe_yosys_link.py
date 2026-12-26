"""Bound a structural OpenROAD link by replacing large child definitions with port models.

No delays or geometry are inferred for a boundary. Only the instances
actually loaded by this worker and the cut interfaces are checked here.
"""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor, as_completed
from graphlib import TopologicalSorter
import hashlib
from pathlib import Path
import re
import sys
import tempfile
import threading

from check_yosys_partition import il_block
from map_yosys_partitions import FLOW, SAFE, multiplicities, run_bounded
from split_yosys_rtlil import index_checkpoint
from verify_yosys_checkpoint import require


def plan_link(root, children, cells, limit):
    """Keep each definition either real or abstract everywhere in this link."""
    require(root in cells and limit > 0, 'Expected a checked root and a positive link limit')
    order = list(TopologicalSorter(children).static_order())
    total = {}
    for name in order:
        if name in cells:
            total[name] = sum(cells[name].values()) + sum(
                n * total[k] for k, n in children[name].items() if k in children)
    require(sum(cells[root].values()) <= limit, 'Local cell count exceeds the limit: ' + root)
    budget = total[root]
    cuts = set()
    costs = {k: total[k] * n for k, n in children[root].items() if k in children}
    for name in sorted(costs, key=lambda k: (-costs[k], k)):
        if budget <= limit:
            break
        cuts.add(name)
        budget -= costs[name]

    # A direct cut may also occur below a retained sibling. Stop at each
    # such occurrence so no LEF model shadows a real Verilog definition.
    kept, boundary, masters = Counter({root: 1}), Counter(), Counter()
    for name in reversed(order):
        if not kept[name]:
            continue
        masters.update({k: n * kept[name] for k, n in cells[name].items()})
        for child, n in children[name].items():
            if child in children:
                dest = boundary if child in cuts else kept
                dest[child] += n * kept[name]
    count = sum(masters.values())
    require(count <= limit and count + sum(total[k] * n for k, n in boundary.items()) == total[root],
            'Inconsistent link partition')
    return kept, boundary, masters


def ports_for(name, slices, checked):
    require(SAFE.fullmatch(name), 'Unsafe boundary name')
    checkpoint = index_checkpoint(slices / name / 'partition.rtlil')
    require(checkpoint.sha256 == checked[name]['partition_sha256'], 'Boundary input changed')
    ports, _ = il_block(checkpoint, name)
    result = {}
    for port, ((direction, _, msb, lsb), _) in ports.items():
        require(SAFE.fullmatch(port) and direction in ('input', 'output') and msb >= lsb == 0,
                'Unsupported boundary port: ' + port)
        result[port] = (direction, msb + 1)
    return result


def pin_bits(ports):
    for name, (direction, width) in ports.items():
        for bit in reversed(range(width)):
            yield (name if width == 1 else f'{name}[{bit}]'), direction.upper()


def write_boundaries(directory, interfaces):
    """Emit only pin names, bus shapes and directions. Dummy size is never used for area."""
    with (directory / 'cut.lef').open('x') as lef, (directory / 'cut.lib').open('x') as lib:
        lef.write('VERSION 5.8 ;\nBUSBITCHARS "[]" ;\nDIVIDERCHAR "/" ;\n')
        lib.write('library(boundaries) {\ntime_unit : "1ps";\ncapacitive_load_unit (1,ff);\n')
        widths = {w for ports in interfaces.values() for _, w in ports.values() if w > 1}
        for width in sorted(widths):
            lib.write(f'type (bits{width}) {{ base_type : array; data_type : bit; bit_width : {width}; '
                      f'bit_from : {width-1}; bit_to : 0; downto : true; }}\n')
        for name, ports in interfaces.items():
            lef.write(f'MACRO {name}\n  CLASS BLOCK ;\n  ORIGIN 0 0 ;\n  SIZE 1 BY 1 ;\n')
            lib.write(f'cell ({name}) {{\n')
            for port, (direction, width) in ports.items():
                kind = f'bus({port}) {{ bus_type : bits{width};' if width > 1 else f'pin({port}) {{'
                lib.write(f'{kind} direction : {direction}; }}\n')
            for bit, direction in pin_bits(ports):
                lef.write(f'  PIN {bit}\n    DIRECTION {direction} ;\n    USE SIGNAL ;\n  END {bit}\n')
            lef.write(f'END {name}\n')
            lib.write('}\n')
        lef.write('END LIBRARY\n')
        lib.write('}\n')


LINK = r"""
foreach p [glob $platform/lib/NLDM/*_SLVT_TT_nldm*lib*] {read_liberty $p}
foreach p [glob -nocomplain /macros/*.lib] {read_liberty $p}
if {[llength $cuts]} {
    read_lef /out/cut.lef
    read_liberty /out/cut.lib
}
read_verilog /out/root.v
link_design $root
set block [ord::get_db_block]
set f [open /out/pins.txt w]
foreach term [$block getBTerms] {
    puts $f "$root [$term getName] [$term getIoType]"
}
array set counts {}
foreach inst [$block getInsts] {
    set master [$inst getMaster]
    set name [$master getName]
    if {[incr counts($name)] == 1 && $name in $cuts} {
        foreach term [$master getMTerms] {
            puts $f "$name [$term getName] [$term getIoType]"
        }
    }
}
close $f
set f [open /out/counts.txt w]
foreach name [array names counts] {puts $f "$name $counts($name)"}
close $f
set f [open /sys/fs/cgroup/memory.peak r]
puts "LINK_PEAK_BYTES [string trim [read $f]]"
close $f
"""


PRUNE = r"""
eliminate_dead_logic
array set live {}
foreach inst [$block getInsts] { incr live([[$inst getMaster] getName]) }
set f [open /out/retained.txt w]
foreach name [array names live] {puts $f "$name $live($name)"}
close $f
set f [open /sys/fs/cgroup/memory.peak r]
puts "PRUNE_PEAK_BYTES [string trim [read $f]]"
close $f
"""


def check_counts(path, expected):
    observed = {}
    for line in path.read_text().splitlines():
        name, count = line.split()
        require(name not in observed, 'Duplicate master')
        observed[name] = int(count)
    require(observed == dict(expected), 'Linked master counts differ in ' + path.name)


def check_link(directory, interfaces, expected):
    log = (directory / 'link.log').read_text()
    require(not re.search(r'creating black box|module .* not found|unresolved reference|skipping unexpected '
                          r'instance type|used but has no driver|\[ERROR\b|^ERROR:', log, re.I | re.M),
            'Unresolved instance or failed bounded link')
    peaks = re.findall(r'(?m)^LINK_PEAK_BYTES (\d+)$', log)
    require(len(peaks) == 1 and int(peaks[0]) > 0, 'Missing link completion or cgroup memory peak')
    check_counts(directory / 'counts.txt', expected)
    remaining = {name: dict(pin_bits(p)) for name, p in interfaces.items()}
    with (directory / 'pins.txt').open() as stream:
        for line in stream:
            name, pin, direction = line.split()
            require(name in remaining and remaining[name].pop(pin, None) == direction, 'Linked port differs')
    require(not any(remaining.values()), 'Missing linked ports')
    return int(peaks[0])


def check_pruning(directory, retained, original, peak):
    log = (directory / 'link.log').read_text()
    removed = re.findall(r'(?m)^Removed (\d+) unused instances and \d+ unused nets\.$', log)
    require(removed == [str(original - sum(retained.values()))], 'Unexpected removal count')
    peaks = re.findall(r'(?m)^PRUNE_PEAK_BYTES (\d+)$', log)
    require(len(peaks) == 1 and int(peaks[0]) >= peak, 'Missing or inconsistent pruning peak')
    check_counts(directory / 'retained.txt', retained)
    return dict(retained_master_types=len(retained), removed_instances=int(removed[0]),
                cgroup_peak_bytes=int(peaks[0]))


def link_partition(root, plan, cancel, checked, slices, args, design, source, read_lefs, retained):
    kept, cuts, masters = plan
    interfaces = {n: ports_for(n, slices, checked) for n in sorted(cuts)}
    with tempfile.TemporaryDirectory(dir=slices.parent) as scratch:
        directory = Path(scratch)
        write_boundaries(directory, interfaces)
        interfaces[root] = ports_for(root, slices, checked)
        with (directory / 'root.v').open('xb') as out:
            for name in sorted(kept):
                path = args.output / 'parts' / name / 'mapped.v'
                digest = hashlib.sha256()
                with path.open('rb') as stream:
                    while chunk := stream.read(1024 * 1024):
                        digest.update(chunk)
                        out.write(chunk)
                require(digest.hexdigest() == checked[name]['mapped_sha256'], 'Changed module: ' + name)
                out.write(b'\n')
        script = f"set root {root}\nset cuts {{{' '.join(sorted(cuts))}}}\n" + read_lefs + LINK
        if retained is not None:
            require(not cuts, 'Cannot check global liveness across a cut')
            script += PRUNE
        (directory / 'link.tcl').write_text(script)
        mounts = ['-v', f'{directory}:/out']
        if source['expanded_sram_instances']:
            mounts += ['-v', f'{design}/macros:/macros:ro']
        run_bounded(['--cpus=1', f'--memory={args.memory_gib}g', f'--memory-swap={args.memory_gib}g',
                     *mounts, '-w', FLOW, '--entrypoint', 'openroad', source['tool_image'],
                     '-no_init', '-no_splash', '-threads', '1', '-exit', '/out/link.tcl'],
                    directory / 'link.log', args.timeout, cancel)
        peak = check_link(directory, interfaces, masters + cuts)
        comparison = {} if retained is None else dict(
            pruning=check_pruning(directory, retained, sum(masters.values()), peak))
    bits = {n: sum(w for _, w in p.values()) for n, p in interfaces.items()}
    return dict(real_instances=sum(masters.values()), boundary_instances=dict(cuts),
                root_bits=bits[root], boundary_bits=sum(bits[k] * n for k, n in cuts.items()),
                cgroup_peak_bytes=peak, physical_qualified=False,
                scope='Structural link. Counts precede any pruning check. No STA.', **comparison)


def link_subtrees(root, children, cells, limit, workers, run):
    """Link each cut definition once. Recount every occurrence through the cuts."""
    plans = {}
    pending = [root]
    while pending:
        name = pending.pop()
        if name not in plans:
            plans[name] = plan_link(name, children, cells, limit)
            pending.extend(plans[name][1])
    weights = multiplicities({k: cuts for k, (_, cuts, _) in plans.items()}, root)
    covered = Counter()
    for name, (kept, _, _) in plans.items():
        covered.update({k: n * weights[name] for k, n in kept.items()})
    expected = multiplicities(children, root)
    require(covered == {k: n for k, n in expected.items() if k in children}, 'Incomplete hierarchy coverage')

    # Each worker checks the master histogram and both sides of every cut
    # independently against the same verified RTLIL port definitions.
    reports = {}
    cancel = threading.Event()
    order = sorted(plans, key=lambda k: -sum(plans[k][2].values()))
    with ThreadPoolExecutor(max_workers=workers) as pool:
        try:
            futures = {pool.submit(run, k, plans[k], cancel): k for k in order}
            for future in as_completed(futures):
                name = futures[future]
                reports[name] = future.result()
                print(f'Linked {len(reports)}/{len(plans)} {name}', file=sys.stderr, flush=True)
        except BaseException:
            cancel.set()
            pool.shutdown(wait=False, cancel_futures=True)
            raise
    expanded = sum(weights[k] * p['real_instances'] for k, p in reports.items())
    require(expanded == sum(n * sum(cells[k].values()) for k, n in covered.items()),
            'Expanded link count differs')
    peak = max(order, key=lambda k: reports[k]['cgroup_peak_bytes'])
    return dict(reports[root], hierarchy=dict(
        definitions=len(covered), processes=len(reports), expanded_instances=expanded,
        loaded_instances=sum(p['real_instances'] for p in reports.values()),
        largest_worker=peak, largest_worker_peak_bytes=reports[peak]['cgroup_peak_bytes']))


def probe_link(root, children, cells, checked, slices, args, design, source, read_lefs, retained=None):
    def run(name, plan, cancel):
        # A child observed as a root has different live outputs from an
        # occurrence inside a larger hierarchy. Compare only the uncut root.
        compare = retained if name == root and not plan[1] else None
        return link_partition(name, plan, cancel, checked, slices, args, design, source, read_lefs, compare)

    workers = getattr(args, 'link_descendants', None)
    if workers is not None:
        return link_subtrees(root, children, cells, args.link_cell_limit, workers, run)
    return run(root, plan_link(root, children, cells, args.link_cell_limit), threading.Event())
