#!/usr/bin/env python3
"""Map a complete design or a subtree of a verified hierarchical Yosys checkpoint.

Outputs are temporary inputs for linking. No area, STA, equivalence or
product qualification follows from structural checks alone.
"""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor, as_completed
from contextlib import contextmanager
import fcntl
from graphlib import TopologicalSorter
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
import threading
import time
import uuid

from check_yosys_partition import check as check_partition
from split_yosys_rtlil import prepare
from verify_yosys_checkpoint import require, sha, verify

FLOW = '/OpenROAD-flow-scripts/flow'
# Keep the speed recipe's library mapper, buffering and gate sizing, without
# the structural choice search (&dch and the repeated &synch2 passes).
SPEED_SCRIPT = FLOW + '/scripts/abc_speed.script'
DIRECT_SCRIPT = """\
&get -n
&st
&nf
&put
buffer -c
topo
stime -c
upsize -c
dnsize -c
"""
# Module names enter Make assignments, filesystem paths and Yosys selections.
SAFE = re.compile(r'[a-zA-Z_][a-zA-Z_0-9]*')
BAD_LOG = re.compile(r'skipping unexpected instance type|used but has no driver|unmapped (?:cell|instance)|'
                     r'found and reported [1-9]\d* problems|^\s*error:', re.I)
RESULT = re.compile(r'^1_2_yosys\s+\.v\s+\d+\s+\d+\s+([0-9a-f]{20})\s*$')


def add_mapping_options(parser):
    parser.add_argument('--abc-direct', action='append', default=[], metavar='MODULE',
                        help='Use direct ABC mapping for this exact definition (repeat for each module)')


def direct_modules(names, plans=None):
    require(all(SAFE.fullmatch(name) for name in names) and len(set(names)) == len(names),
            'Invalid or duplicate direct ABC module')
    if plans is not None:
        require(set(names) <= plans.keys(), 'Unknown direct ABC module')
    return sorted(names)


def configuration(config, sdc, top, plan):
    module = plan['module']
    children = plan['direct_dut_children_to_blackbox']
    require(all(SAFE.fullmatch(n) for n in [top, module, *children]), 'Unsupported module name')
    require(module not in children and len(set(children)) == len(children) and
            set(children) <= plan['direct_child_instances'].keys(), 'Invalid partition boundary')
    design, clock = f'export DESIGN_NAME = {top}\n', f'current_design {top}\n'
    require(config.count(design) == sdc.count(clock) == 1, 'Unexpected source design or constraint')
    config = config.replace(design, f'export DESIGN_NAME = {module}\n')
    config += ('\nexport SYNTH_CHECKPOINT = /input/partition.rtlil\n'
               'export SYNTH_SKIP_KEEP = 1\nexport SYNTH_BLACKBOXES = ' + ' '.join(children) + '\n')
    return config, sdc.replace(clock, f'current_design {module}\n')


def validate_run(log, report, mapped, *, direct=False):
    # The Make wrapper can return success even if its hash helper fails.
    signatures, scripts = [], []
    with log.open(errors='replace') as stream:
        for line in stream:
            if BAD_LOG.search(line):
                raise ValueError('Yosys mapping diagnostic: ' + line.strip()[:240])
            if direct and line.startswith('abc -script '):
                scripts.append(line.split()[2])
            match = RESULT.fullmatch(line)
            if match:
                signatures.append(match[1])
    require(signatures == [sha(mapped, 'sha1')[:20]], 'Mapped output differs from the Yosys log')
    if direct:
        require(scripts == [SPEED_SCRIPT], 'Unexpected ABC script selection')
    problems = re.findall(r'(?m)^Found and reported (\d+) problems\.$', report.read_text())
    require(problems == ['0'], 'Missing or failing Yosys check')


def run_bounded(command, log, timeout, cancel):
    """Kill only the container belonging to this worker on timeout or interruption."""
    container = 'opengpu-map-' + uuid.uuid4().hex
    start = time.monotonic()
    with log.open('xb') as stream:
        proc = subprocess.Popen(['docker', 'run', '--rm', '--name', container, '--pull=never',
                                 '--network=none', *command], stdout=stream, stderr=subprocess.STDOUT)
        try:
            while True:
                require(not cancel.is_set(), 'Mapping interrupted')
                left = timeout - (time.monotonic() - start)
                require(left > 0, f'Mapping exceeded {timeout}s')
                try:
                    status = proc.wait(timeout=min(1, left))
                    break
                except subprocess.TimeoutExpired:
                    pass
        except BaseException:
            try:
                subprocess.run(['docker', 'rm', '-f', container], capture_output=True, timeout=30)
            finally:
                proc.kill()
                proc.wait()
            raise
    if status:
        with log.open('rb') as stream:
            stream.seek(max(0, log.stat().st_size - 1500))
            raise ValueError(f'Mapping exited {status}: ' + stream.read().decode(errors='replace'))


def worker_peaks(log):
    peaks, rss = [], []
    with log.open(errors='replace') as stream:
        for line in stream:
            if line.startswith('OPENGPU_WORKER_PEAK_BYTES '):
                peaks.append(int(line.split(maxsplit=1)[1]))
            match = re.search(r'Peak memory: (\d+)KB\.', line)
            if match:
                rss.append(int(match[1]))
    require(len(peaks) == 1 and peaks[0] > 0 and len(rss) == 1 and rss[0] > 0,
            'Expected one cgroup v2 peak and one timed Yosys process')
    return dict(cgroup_peak_bytes=peaks[0], yosys_peak_kib=rss[0])


def map_module(origin, source, part, output, plan, config, sdc, image, args, cancel, *,
               inventory_only=False, direct=False, probe=False):
    module = plan['module']
    target = output / module
    run_config, run_sdc = configuration(config, sdc, origin.name, plan)
    rtlil = part / 'partition.rtlil'
    require(sha(rtlil) == plan['partition_sha256'], 'Partition input changed')
    script = (f'source /OpenROAD-flow-scripts/env.sh >/dev/null && '
              f'make DESIGN_CONFIG=./designs/asap7/{module}/config.mk do-yosys && '
              f'cp results/asap7/{module}/base/1_2_yosys.v /out/mapped.v && '
              f'cp reports/asap7/{module}/base/synth_check.txt /out/check.txt')
    inputs = dict(image=image, recipe=script, config=run_config, sdc=run_sdc, partition=plan['partition_sha256'])
    if direct:
        inputs['abc_script'] = DIRECT_SCRIPT
    if probe:
        require(not inventory_only and not target.exists(), 'A probe requires a fresh mapping')
        # Measure this container only. Preserve the Make recipe's exit status.
        script += '; rc=$?; echo "OPENGPU_WORKER_PEAK_BYTES $(cat /sys/fs/cgroup/memory.peak)"; exit "$rc"'
    if not inventory_only and not target.exists():
        with tempfile.TemporaryDirectory(dir=output.parent, prefix=module + '-') as temporary:
            tmp = Path(temporary)
            result = tmp / 'out'
            result.mkdir()
            (tmp / 'config.mk').write_text(run_config)
            (tmp / 'constraint.sdc').write_text(run_sdc)
            design = f'{FLOW}/designs/asap7/{module}'
            # do-yosys reads the canonical partition. Provide the original,
            # verified source directory for Make's dependencies, without
            # copying the entire host into every worker.
            mounts = [(source, f'{FLOW}/designs/src/{module}'), (rtlil, '/input/partition.rtlil'),
                      (tmp / 'config.mk', design + '/config.mk'), (tmp / 'constraint.sdc', design + '/constraint.sdc')]
            if (origin / 'macros').is_dir():
                mounts += [(origin / name, design + '/' + name) for name in ('macros', 'macro_placement.tcl')]
            if direct:
                # Override just this worker's script. The pinned image and
                # all original ORFS constraints and library options remain intact.
                (tmp / 'direct.script').write_text(DIRECT_SCRIPT)
                mounts.append((tmp / 'direct.script', SPEED_SCRIPT))
            command = ['--cpus=1', f'--memory={args.memory_gib}g', f'--memory-swap={args.memory_gib}g',
                       *[a for host, dest in mounts for a in ('-v', f'{host}:{dest}:ro')],
                       '-v', f'{result}:/out', '-w', FLOW, image, 'bash', '-lc', script]
            start = time.monotonic()
            run_bounded(command, tmp / 'run.log', args.timeout, cancel)
            if probe:
                stats = dict(worker_seconds=round(time.monotonic() - start, 2), **worker_peaks(tmp / 'run.log'))
            validate_run(tmp / 'run.log', result / 'check.txt', result / 'mapped.v', direct=direct)
            if direct:
                require((tmp / 'direct.script').read_text() == DIRECT_SCRIPT, 'ABC script changed')
            (result / 'check.txt').unlink()
            (result / 'receipt.json').write_text(json.dumps(dict(inputs=inputs, mapped=sha(result / 'mapped.v'))))
            result.rename(target)
    # Recheck every interface even when continuing an interrupted run.
    receipt = json.loads((target / 'receipt.json').read_text())
    require(receipt['inputs'] == inputs, 'Changed mapping inputs')
    require(json.loads((part / 'manifest.json').read_text()) == dict(
        plan, top=origin.name, checkpoint_sha256=args.checkpoint, physical_qualified=False),
        'Partition plan changed')
    inventory = Counter() if inventory_only or probe else None
    checked = check_partition(rtlil, part / 'manifest.json', target / 'mapped.v', rtl=args.rtl, inventory=inventory)
    if inventory_only:
        checked['instance_types'] = dict(inventory)
    if probe:
        cells = {k: n for k, n in inventory.items() if k not in plan['direct_child_instances']}
        checked['probe'] = dict(stats, local_cells=sum(cells.values()),
                                local_dffs=sum(n for k, n in cells.items() if k.startswith('DFF')))
    require(checked['module'] == module and checked['mapped_sha256'] == receipt['mapped'],
            'Mapped partition changed')
    return checked


def validate_batch(batch, provenance):
    for key in ('top', 'checkpoint_sha256', 'filelist_sha256', 'reachable_definitions',
                'library_definitions', 'synthesis_empty_monitors', 'expanded_sram_instances'):
        require(batch[key] == provenance[key], 'Changed partition inventory: ' + key)
    require(batch['emitted_sha256'] == provenance['rtl_sha256'], 'Changed partition emission')
    plans = batch['partitions']
    monitors = set(batch['synthesis_empty_monitors'])
    require(batch['top'] in plans and not monitors.intersection(plans) and
            len(plans) + len(monitors) == batch['reachable_definitions'], 'Incomplete partition set')
    for name, plan in plans.items():
        children = set(plan['direct_child_instances']) - batch['expanded_sram_instances'].keys()
        require(name == plan['module'] and children == set(plan['direct_dut_children_to_blackbox'])
                and children <= plans.keys() | monitors, 'Unexpected child boundary: ' + name)


def definitions(batch):
    """Remove only the synthesis-empty monitors identified by checkpoint validation."""
    monitors = set(batch['synthesis_empty_monitors'])
    return {name: {k: v for k, v in plan['direct_child_instances'].items() if k not in monitors}
            for name, plan in batch['partitions'].items()}


def multiplicities(children, root):
    """Expand aggregate counts, never a flat list of cell instances."""
    require(root in children, 'Expected a mapped hardware root: ' + root)
    counts = Counter({root: 1})
    for name in reversed(list(TopologicalSorter(children).static_order())):
        if name in children and counts[name]:
            for child, amount in children[name].items():
                counts[child] += counts[name] * amount
    return counts


def assembly_bytes(parts, checked, expected):
    """Stream the exact checked netlist in the order used by the full linker."""
    require(set(checked) == set(expected) == {p.name for p in parts.iterdir()}, 'Missing or extra implementation')
    for name in sorted(expected):
        digest = hashlib.sha256()
        with (parts / name / 'mapped.v').open('rb') as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b''):
                digest.update(chunk)
                yield chunk
        require(checked[name]['module'] == name and digest.hexdigest() == checked[name]['mapped_sha256'],
                'Mapped module changed during assembly: ' + name)
        yield b'\n'


def assemble(parts, checked, expected, netlist):
    with netlist.open('xb') as out:
        for chunk in assembly_bytes(parts, checked, expected):
            out.write(chunk)


def map_all(args, batch, work, slices, provenance, *, inventory_only=False, abc_direct=(), probe=False):
    top = batch['top']
    origin = work / 'designs/asap7' / top
    config = (origin / 'config.mk').read_text()
    sdc = (origin / 'constraint.sdc').read_text()
    require(hashlib.sha256(config.encode()).hexdigest() == provenance['config_sha256'] and
            hashlib.sha256(sdc.encode()).hexdigest() == provenance['sdc_sha256'], 'Design changed')
    parts = args.output / 'parts'
    if inventory_only:
        require(parts.is_dir() and not parts.is_symlink(), 'Missing mapping directory')
        # Fail before scanning any large netlists if the requested subtree is incomplete.
        for name in batch['partitions']:
            target = parts / name
            require(target.is_dir() and not target.is_symlink() and
                    all((target / f).is_file() and not (target / f).is_symlink() for f in ('receipt.json', 'mapped.v')),
                    'Missing mapped implementation: ' + name)
    else:
        parts.mkdir(exist_ok=True)
    checked, failed = {}, []
    plans = batch['partitions']
    direct = set(direct_modules(abc_direct, plans))
    cancel = threading.Event()

    def worker(name):
        return map_module(origin, work / 'src' / top, slices / name, parts, plans[name], config, sdc,
                          provenance['tool_image'], args, cancel, inventory_only=inventory_only, direct=name in direct,
                          probe=probe)

    # Start large partitions early to reduce idle time at the end.
    order = sorted(plans, key=lambda name: (slices / name / 'partition.rtlil').stat().st_size, reverse=True)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        try:
            pending = {pool.submit(worker, name): name for name in order}
            for future in as_completed(pending):
                name = pending[future]
                try:
                    checked[name] = future.result()
                    if not inventory_only and not probe:
                        print(f'Checked {len(checked)}/{len(plans)} {name}', flush=True)
                except Exception as error:
                    failed.append(name)
                    print(f'Failed {name}: {error}', flush=True)
        except BaseException:
            cancel.set()
            pool.shutdown(wait=False, cancel_futures=True)
            raise
    require(not failed, f'{len(failed)} partitions failed: ' + ', '.join(failed[:10]))
    return checked


@contextmanager
def workspace(output, provenance, resume):
    marker = output / 'source.json'
    if resume:
        require(marker.is_file(), 'No mapping to resume')
    else:
        output.mkdir(parents=True, exist_ok=False)
    with (output / 'map.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        require(not (output / 'assembled').exists(), 'Mapping already complete')
        if resume:
            require(json.loads(marker.read_text()) == provenance, 'Cannot resume against different source inputs')
        else:
            marker.write_text(json.dumps(provenance))
        with tempfile.TemporaryDirectory(dir=output) as tmp:
            yield Path(tmp)


def run(args):
    def verified():
        return verify(args.qualification, args.rtl, args.source_worktree, args.chipagent_dir)

    provenance = verified()
    args.checkpoint = provenance['checkpoint_sha256']
    work = args.qualification / 'flow/orfs-work'
    canonical = work / 'results/base/1_1_yosys_canonicalize.rtlil'
    with workspace(args.output, provenance, args.resume) as scratch:
        slices = scratch / 'slices'
        batch = prepare(args.rtl, canonical, provenance['top'], None, slices)
        validate_batch(batch, provenance)
        name = getattr(args, 'probe', None)
        if name is not None:
            require(name in batch['partitions'] and SAFE.fullmatch(name), 'Unknown hardware definition')
            selected = dict(batch, partitions={name: batch['partitions'][name]})
            checked = map_all(args, selected, work, slices, provenance, abc_direct=args.abc_direct, probe=True)
            require(verified() == provenance, 'Source inputs changed during probe')
            return dict(module=name, abc_direct=bool(args.abc_direct), physical_qualified=False, **checked[name]['probe'])
        subtree = getattr(args, 'subtree', None)
        if subtree is not None:
            children = definitions(batch)
            selected = multiplicities(children, subtree).keys() & children.keys()
            batch = dict(batch, partitions={k: batch['partitions'][k] for k in sorted(selected)})
        print(f"Mapping {len(batch['partitions'])} definitions of {subtree or batch['top']}", flush=True)
        direct = direct_modules(args.abc_direct, batch['partitions'])
        checked = map_all(args, batch, work, slices, provenance, abc_direct=direct)
        if subtree is not None:
            require(checked.keys() == batch['partitions'].keys(), 'Missing checked partition')
            require(verified() == provenance, 'Source inputs changed during subtree mapping')
            print(json.dumps(dict(subtree=subtree, modules=len(checked), abc_direct=direct,
                                  assembled=False, physical_qualified=False)), flush=True)
            return
        staged = scratch / 'assembled'
        staged.mkdir()
        mapped = staged / 'mapped.v'
        assemble(args.output / 'parts', checked, batch['partitions'], mapped)
        require(verified() == provenance, 'Source inputs changed during mapping')
        result = dict(top=batch['top'], mapped_sha256=sha(mapped), checkpoint_sha256=args.checkpoint,
                      modules=len(checked), abc_direct=direct, physical_qualified=False)
        (staged / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
        staged.rename(args.output / 'assembled')
        print(json.dumps(result), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('qualification', type=Path)
    parser.add_argument('rtl', type=Path)
    parser.add_argument('--source-worktree', type=Path, required=True)
    parser.add_argument('--chipagent-dir', type=Path, required=True)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument('--output', type=Path)
    action.add_argument('--probe', metavar='MODULE', help='Time and measure one fresh worker, then discard its outputs')
    parser.add_argument('--subtree', metavar='MODULE',
                        help='Map this module and all dependencies without assembling a whole-host netlist')
    parser.add_argument('--jobs', type=int, default=2)
    parser.add_argument('--memory-gib', type=int, default=4, help='Hard memory limit per job')
    parser.add_argument('--timeout', type=int, default=7200, help='Timeout per partition in seconds')
    parser.add_argument('--resume', action='store_true', help='Recheck and reuse completed work for the same inputs')
    add_mapping_options(parser)
    args = parser.parse_args()
    if min(args.jobs, args.memory_gib, args.timeout) < 1:
        parser.error('Job count, memory and timeout must be positive')
    args.qualification, args.rtl = args.qualification.resolve(), args.rtl.resolve()
    if args.probe is not None:
        if args.subtree is not None:
            parser.error('--subtree requires --output')
        if args.resume:
            parser.error('--probe cannot reuse a prior mapping')
        parent = Path(__file__).resolve().parents[1] / '.artifacts'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=parent) as scratch:
            args.output = Path(scratch) / 'probe'
            print(json.dumps(run(args)))
    else:
        args.output = args.output.resolve()
        run(args)


if __name__ == '__main__':
    main()
