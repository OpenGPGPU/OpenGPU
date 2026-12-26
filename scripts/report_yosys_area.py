#!/usr/bin/env python3
"""Measure pre-link mapped area one hardware definition at a time.

The requested roots must be completely mapped. Optional setup probes cover
single-clock max paths. Full physical qualification is separate.
"""

import argparse
from collections import Counter
from copy import copy
import hashlib
import json
from pathlib import Path
import shutil
import tempfile
import threading

import estimate_yosys_live
import probe_yosys_setup
from link_yosys_partitions import assembled
from map_yosys_partitions import (FLOW, add_mapping_options, assembly_bytes, definitions, direct_modules, map_all,
                                  multiplicities, run_bounded, validate_batch)
from probe_yosys_link import probe_link
from split_yosys_rtlil import prepare
from verify_yosys_checkpoint import require, sha, verify


# Use the same ASAP7 1x SLVT masters as the hierarchy-preserving mapping.
# Integer nm avoid rounding at each level of a heavily reused hierarchy.
READ_LEFS = """\
set platform /OpenROAD-flow-scripts/flow/platforms/asap7
read_lef $platform/lef/asap7_tech_1x_201209.lef
read_lef $platform/lef/asap7sc7p5t_28_SL_1x_220121a.lef
foreach path [glob -nocomplain /macros/*.lef] { read_lef $path }
if {[[ord::get_db_tech] getDbUnitsPerMicron] != 1000} { error "Expected nm database units" }
"""
MASTERS = READ_LEFS + """\
set f [open /out/masters.txt w]
foreach lib [[ord::get_db] getLibs] {
    foreach cell [$lib getMasters] {
        puts $f "[$cell getName] [$cell getWidth] [$cell getHeight] [$cell isBlock]"
    }
}
close $f
"""


def read_masters(lines, macros):
    sizes, blocks = {}, set()
    for line in lines:
        name, width, height, block = line.split()
        w, h = int(width), int(height)
        require(w > 0 and h > 0 and name not in sizes and block in ('0', '1'), 'Invalid LEF master: ' + name)
        if block == '1':
            blocks.add(name)
        sizes[name] = w * h
    require(blocks == set(macros), 'LEF macros differ from the checkpoint')
    return sizes


def cell_counts(cells, name, children, sizes, macros):
    external = {k: v for k, v in cells.items() if k not in sizes or k in macros}
    require(external == children, 'Unknown master or changed child instances: ' + name)
    return {k: v for k, v in cells.items() if k in sizes}


def measure(args, directory, design, provenance, checked, children):
    macros = provenance['expanded_sram_instances']
    pins = estimate_yosys_live.PINS if getattr(args, 'estimate_live', False) else ''
    (directory / 'masters.tcl').write_text(MASTERS + pins)
    mounts = ['-v', f'{directory}:/out']
    if macros:
        mounts += ['-v', f'{design}/macros:/macros:ro']
    command = ['--cpus=1', f'--memory={args.memory_gib}g', f'--memory-swap={args.memory_gib}g',
               *mounts, '-w', FLOW, '--entrypoint', 'openroad', provenance['tool_image'],
               '-no_init', '-no_splash', '-threads', '1', '-exit', '/out/masters.tcl']
    run_bounded(command, directory / 'measure.log', args.timeout, threading.Event())
    sizes = read_masters((directory / 'masters.txt').read_text().splitlines(), macros)
    require(not sizes.keys() & children.keys(), 'Hardware definition shadows a physical master')
    cells = {name: cell_counts(record['instance_types'], name, children[name], sizes, macros)
             for name, record in checked.items()}
    return sizes, cells


def summarize(root, counts, sizes, cells, macros, *, totals=None):
    if totals is None:
        totals = Counter()
    local = {}
    for name, count in counts.items():
        if name in macros:
            continue
        require(name in cells, 'Incomplete subtree: ' + name)
        local[name] = sum(n * sizes[k] for k, n in cells[name].items()) * count
        for master, n in cells[name].items():
            totals[master] += n * count
    memory = {k: n for k, n in totals.items() if k in macros}
    require(memory == {k: counts[k] for k in macros if counts[k]}, 'Expanded SRAM instances differ')
    mem_nm2 = sum(sizes[k] * n for k, n in memory.items())
    area = sum(local.values())
    biggest = sorted(local, key=lambda k: (-local[k], k))[:10]
    return dict(module=root, definitions=len(local), standard_cells=sum(totals.values()) - sum(memory.values()),
                sram_instances=memory, standard_cell_um2=(area - mem_nm2) / 1e6, sram_um2=mem_nm2 / 1e6,
                prelink_um2=area / 1e6, largest_direct_contributions=[
                    dict(module=k, instances=counts[k], um2=local[k] / 1e6) for k in biggest if local[k]])


def check_assembly(mapping, source, checked, direct):
    """Bind the partition readers to the same bytes used by an uncut top-level link."""
    path, digest = assembled(mapping, source, direct)
    with path.open('rb') as stream:
        for chunk in assembly_bytes(mapping / 'parts', checked, checked):
            require(stream.read(len(chunk)) == chunk, 'Assembly differs from checked partitions')
        require(not stream.read(1), 'Trailing bytes in assembly')
    return path, digest


def report(args, scratch):
    def verified():
        return verify(args.qualification, args.rtl, args.source_worktree, args.chipagent_dir)

    source = verified()
    args.checkpoint = source['checkpoint_sha256']
    top = source['top']
    marker = args.output / 'source.json'
    require(json.loads(marker.read_text()) == source, 'Mapping source differs')
    work = args.qualification / 'flow/orfs-work'
    design = work / 'designs/asap7' / top
    config = (design / 'config.mk').read_bytes()
    require(hashlib.sha256(config).hexdigest() == source['config_sha256'] and
            b'export ASAP7_USE_VT = SLVT' in config.splitlines(), 'Expected the verified SLVT configuration')
    slices = scratch / 'slices'
    batch = prepare(args.rtl, work / 'results/base/1_1_yosys_canonicalize.rtlil', top, None, slices)
    validate_batch(batch, source)
    direct = direct_modules(args.abc_direct, batch['partitions'])
    children = definitions(batch)
    roots = args.module or [top]
    require(len(roots) == len(set(roots)), 'Repeated root')
    expansion = {root: multiplicities(children, root) for root in roots}
    selected = set().union(*expansion.values()) & children.keys()
    plans = {k: batch['partitions'][k] for k in sorted(selected)}
    selected_direct = [name for name in direct if name in plans]
    checked = map_all(args, dict(batch, partitions=plans), work, slices, source,
                      inventory_only=True, abc_direct=selected_direct)
    require(checked.keys() == selected, 'Missing checked partition')
    sizes, cells = measure(args, scratch, design, source, checked, children)
    macros = source['expanded_sram_instances']
    inventories = {root: Counter() for root in roots}
    results = [summarize(root, counts, sizes, cells, macros, totals=inventories[root])
               for root, counts in expansion.items()]
    live = {}
    assembly = None
    if getattr(args, 'setup_cell_limit', None):
        if roots == [top]:
            assembly = check_assembly(args.output, source, checked, selected_direct)
        image = source['tool_image']
        result = results[0]

        def measure_setup(options, directory, current):
            probe = probe_yosys_setup.prepare(options, directory, design, source, checked, slices, roots[0], READ_LEFS)
            counts = estimate_yosys_live.analyze(options, directory, [current], sizes, checked, inventories,
                                                 image, setup=probe)
            if options.compare_setup:
                probe_yosys_setup.compare(options, directory, probe, image)
            coverage = hashlib.sha256() if options.confirm_setup else None
            setup = probe_yosys_setup.summarize(options, directory, probe, counts[probe.root], sizes,
                                                coverage=coverage)
            return counts, setup, coverage.digest() if coverage is not None else None

        live, first, endpoints = measure_setup(args, scratch, result)
        result['setup_probe'] = first
        if args.confirm_setup:
            require(assembly is not None, 'Boundary confirmation needs the assembled top')

            def rerun(period):
                options = copy(args)
                options.setup_period_ps = period
                with tempfile.TemporaryDirectory(dir=scratch) as temporary:
                    directory = Path(temporary)
                    shutil.copyfile(scratch / 'pins.txt', directory / 'pins.txt')
                    counts, trial, observed = measure_setup(options, directory, result.copy())
                    require(counts == live and observed == endpoints, 'Changed trial cells or endpoints')
                    return trial

            boundary = probe_yosys_setup.confirm(first, rerun)
            if top == probe_yosys_setup.TOP:
                boundary['service_cycles_per_frame_at_60_hz'] = boundary['synthesis_clock_hz'] // 60
            result['setup_boundary'] = boundary
    elif getattr(args, 'estimate_live', False):
        live = estimate_yosys_live.analyze(args, scratch, results, sizes, checked, inventories, source['tool_image'])
    for result in results:
        if result['module'] == top:
            require(result['sram_instances'] == macros and result['definitions'] == len(children),
                    'Incomplete whole-host inventory')
        if getattr(args, 'link_cell_limit', None) is not None:
            result['link_probe'] = probe_link(result['module'], children, cells, checked, slices, args,
                                              design, source, READ_LEFS, live.get(result['module']))
    require(json.loads(marker.read_text()) == verified() == source, 'Mapping source changed')
    if assembly is not None:
        require(assembled(args.output, source, selected_direct) == assembly, 'Assembly changed during setup')
        results[0]['setup_probe']['assembly_checked'] = True
    for name, record in checked.items():
        require(sha(args.output / 'parts' / name / 'mapped.v') == record['mapped_sha256'],
                'Mapped module changed: ' + name)
    return dict(top=top, source_commit=source['source_commit'], roots=results, abc_direct=selected_direct,
                scope='Separate pre-link areas. Roots can overlap. No physical signoff.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('qualification', type=Path)
    parser.add_argument('rtl', type=Path)
    parser.add_argument('--source-worktree', type=Path, required=True)
    parser.add_argument('--chipagent-dir', type=Path, required=True)
    parser.add_argument('--mapping', type=Path, required=True, dest='output')
    add_mapping_options(parser)
    parser.add_argument('--module', action='append', help='Complete subtree to count once (default: entire host)')
    parser.add_argument('--link-cell-limit', type=int,
                        help='Also probe the structural link of each root, cutting large children to fit this many cells')
    parser.add_argument('--link-descendants', type=int, metavar='WORKERS',
                        help='Recursively link every cut definition, with at most WORKERS concurrent containers')
    parser.add_argument('--estimate-live', action='store_true',
                        help='Trace drivers to estimate retained area. Uncut link probes also check the retained cells.')
    parser.add_argument('--setup-cell-limit', type=int,
                        help='Run setup cones on one root with at most this many cells, including pin loads')
    parser.add_argument('--setup-max-fanout', type=int, metavar='PINS',
                        help='Insert balanced BUFx2 trees on cell outputs before linking setup cones')
    parser.add_argument('--setup-period-ps', type=int, help='Trial period for setup cones (default: mapping period)')
    parser.add_argument('--setup-workers', type=int, help='Concurrent setup links sharing one memory limit (default: 1)')
    parser.add_argument('--confirm-setup', action='store_true',
                        help='Recheck the assembled top at the suggested setup period and one ps below')
    parser.add_argument('--compare-setup', action='store_true',
                        help='Also compare every timed endpoint against an uncut OpenROAD link of this root')
    parser.add_argument('--jobs', type=int, default=1, help='Parallel structural checks')
    parser.add_argument('--memory-gib', type=int, default=6)
    parser.add_argument('--timeout', type=int, default=7200)
    args = parser.parse_args()
    if args.setup_cell_limit is not None:
        if args.confirm_setup and args.module:
            parser.error('Confirm setup at the assembled top without --module')
        if args.setup_max_fanout is not None and not 2 <= args.setup_max_fanout < 2**32 - 2:
            parser.error('Expected a fanout bound of at least two within the setup graph range')
        if args.setup_workers is None:
            args.setup_workers = 1
        if args.setup_workers < 1:
            parser.error('Expected a positive setup worker count')
        if args.setup_cell_limit < 1 or len(args.module or []) > 1:
            parser.error('Expected a positive setup cell limit and one root')
        if args.setup_period_ps is not None and args.setup_period_ps < 1:
            parser.error('Expected a positive setup period')
        args.estimate_live = True
    elif (args.compare_setup or args.confirm_setup or args.setup_period_ps is not None or
          args.setup_workers is not None or args.setup_max_fanout is not None):
        parser.error('Setup options require --setup-cell-limit')
    if args.link_cell_limit is not None and args.link_cell_limit < 1:
        parser.error('Link cell limit must be positive')
    if args.link_descendants is not None and (args.link_cell_limit is None or args.link_descendants < 1):
        parser.error('--link-descendants requires a positive worker count and --link-cell-limit')
    if min(args.jobs, args.memory_gib, args.timeout) < 1:
        parser.error('Resource limits must be positive')
    args.qualification, args.rtl, args.output = args.qualification.resolve(), args.rtl.resolve(), args.output.resolve()
    parent = Path(__file__).resolve().parents[1] / '.artifacts'
    parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=parent, prefix='area-') as directory:
        print(json.dumps(report(args, Path(directory)), indent=2))


if __name__ == '__main__':
    main()
