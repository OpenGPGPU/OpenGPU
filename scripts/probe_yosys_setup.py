"""Measure single-clock max paths and cell area on batches of live mapped logic.

Every batch keeps the full combinational fanin across hierarchy and the
off-path receiver pins on each driven net. Only the selected endpoints
count. An optional uncut OpenROAD run compares all reported endpoints.
"""
from collections import Counter
from dataclasses import dataclass
from itertools import chain
import json
import math
import re
import threading

from map_yosys_partitions import SAFE, run_bounded
from probe_yosys_link import pin_bits, ports_for
from qualify_joint_host_ppa import CLOCK, IMAGE, MACROS, TOP, delay_ports
from verify_yosys_checkpoint import require, sha


STA = r"""
foreach path [lsort [glob $platform/lib/NLDM/*_SLVT_TT_nldm*lib*]] { read_liberty $path }
foreach path [lsort [glob -nocomplain /macros/*.lib]] { read_liberty $path }
set stem $::env(STEM)
if {$stem eq "reference"} {
    source /out/reference.tcl
    eliminate_dead_logic
} else {
    read_verilog $stem.v
    link_design Cone
    set clk clock
    set pins [open $stem.pins]
    gets $pins
    while {[gets $pins row] >= 0} {
        set untimed([lindex [split $row] 0]) 1
    }
    close $pins
}
create_clock -name core_clock -period $period [get_ports $clk]
create_clock -name vclk_core_clock -period $period
set ins [all_inputs -no_clocks]
set outs [all_outputs]
if {[llength $ins] != $expected_inputs} { error "Incomplete setup input inventory" }
if {[llength $ins]} { set_input_delay [expr {$period * 0.25}] -clock vclk_core_clock $ins }
if {[llength $outs]} { set_output_delay [expr {$period * 0.25}] -clock vclk_core_clock $outs }
set block [ord::get_db_block]
proc count_cell {cell name} {
    global counts sizes
    if {[incr counts($name)] == 1} {
        if {[$cell isBlock] != [string match srambank_* $name]} { error "Wrong block class at $name" }
        set sizes($name) [expr {[$cell getWidth] * [$cell getHeight]}]
    }
}
if {$stem eq "reference"} {
    if {![check_setup]} { error "Incomplete reference constraints" }
    foreach inst [$block getInsts] {
        set cell [$inst getMaster]
        count_cell $cell [$cell getName]
    }
} else {
    if {![check_setup -no_input_delay -no_output_delay -multiple_clock -no_clock -loops -generated_clocks]} {
        error "Incomplete batch constraints"
    }
    set f [open $stem.boundary]
    while {[gets $f row] >= 0} {
        lassign [split $row] key master
        if {$master eq ""} {
            set omitted($key) 1
        } else {
            set cell [[$block findInst $key] getMaster]
            if {[$cell getName] ne $master} { error "Incorrect cell master at $key" }
            count_cell $cell $master
        }
    }
    close $f
    set copies [array size omitted]
    # Use the same unconstrained-endpoint check as check_setup. Match
    # each pin against the missing inputs on non-owning copies only.
    foreach warning [sta::check_timing_cmd 0 0 0 0 1 0 0] {
        foreach pin [lrange $warning 1 end] {
            if {![info exists omitted($pin)]} { error "Unexpected unconstrained endpoint $pin" }
            unset omitted($pin)
        }
    }
    if {[array size omitted]} { error "Unexpected connectivity on [lindex [array names omitted] 0]" }
    puts "CHECKED_BOUNDARY $copies"
}
foreach name [array names counts] {
    puts "LINKED_MASTER $stem $name $counts($name) $sizes($name)"
}
set f [open $stem.paths w]
puts $f "LINKED [llength [[ord::get_db_block] getInsts]]"
set opts {-path_delay max -group_path_count 2147483647 -endpoint_path_count 1}
if {$stem eq "reference"} {
    foreach path [find_timing_paths {*}$opts] {
        puts $f "[get_full_name [get_property $path endpoint]] [get_property $path slack]"
    }
} else {
    # Launch groups have different slopes when I/O delays scale with the
    # period. Keep both so a path hidden at the mapped period can win.
    foreach launch {core_clock vclk_core_clock} {
        foreach path [find_timing_paths {*}$opts -from [get_clocks $launch]] {
            set pin [get_full_name [get_property $path endpoint]]
            if {[regexp {^(e[0-9]+/|y[0-9]+$)} $pin]} {
                unset -nocomplain untimed($pin)
                puts $f "$pin [get_property $path slack] $launch"
            }
        }
    }
}
foreach pin [array names untimed] {
    # pin_sim_logic_value requires a Pin even for a top-level output.
    # Resolve the exact name, including literal bus indices on SRAM pins.
    set obj [sta::get_port_pin_error endpoint $pin]
    if {[sta::pin_sim_logic_value $obj] ni {0 1}} {
        error "Missing nonconstant max path to $pin"
    }
    puts $f "$pin constant"
}
puts $f END
close $f
"""

RUN = r"""
run_sta() {
    STEM="$1" openroad -no_init -no_splash -threads 1 -exit /out/setup.tcl
}
# A single cgroup bounds the entire window. Collect in owner order even
# when a smaller later batch finishes first. Keep log streams separate.
i=0
next=0
while test -f "batch$i.v"; do
    while (( next - i < workers )) && test -f "batch$next.v"; do
        run_sta "batch$next" > "batch$next.log" 2>&1 &
        pids[next]=$!
        next=$((next+1))
    done
    stem="batch$i"
    if ! wait "${pids[i]}"; then
        tail -40 "$stem.log" >&2
        exit 1
    fi
    cat "$stem.log"
    cat "$stem.pins" "$stem.paths" >> /out/paths
    rm "$stem.log" "$stem.v" "$stem.pins" "$stem.paths" "$stem.boundary"
    i=$((i+1))
done
"""


@dataclass(frozen=True)
class Probe:
    root: str
    clock: str
    period: int
    input_bits: int
    outputs: set
    mounts: list


def prepare(args, directory, design, source, checked, slices, root, read_lefs):
    manifest = args.qualification / 'manifest.json'
    require(sha(manifest) == source['source_manifest_sha256'], 'Changed setup profile')
    record = json.loads(manifest.read_text())
    inputs = record['inputs']
    clock = inputs['clock_port'] if root == source['top'] else 'clock'
    ports = ports_for(root, slices, checked)
    period = args.setup_period_ps or inputs['clock_period']
    require(SAFE.fullmatch(clock) and ports.get(clock) == ('input', 1) and
            inputs['cell_vt'] == 'SLVT' and inputs['corner'] == 'TC' and inputs['io_delay_percent'] == .25 and
            0 < period < math.inf and int(period) == period, 'Expected single-clock SLVT TC profile')
    delays = {bit: direction.lower() for bit, direction in pin_bits(ports) if bit != clock}
    if root == source['top']:
        require(delays == delay_ports(args.rtl / (root + '.sv'), clock=clock), 'Top-level delay ports differ')
        if root == TOP:
            require(clock == CLOCK and source['expanded_sram_instances'] == MACROS and
                    record['hierarchy_profile']['base_image_id'] == IMAGE, 'Unexpected joint host setup profile')
    outputs = {key for key, direction in delays.items() if direction == 'output'}
    input_bits = len(delays) - len(outputs)
    settings = f'set period {int(period)}\nset clk {clock}\nset expected_inputs {input_bits}\n'
    (directory / 'setup.tcl').write_text(read_lefs + settings + STA)
    (directory / 'run.sh').write_text(RUN)
    if args.compare_setup:
        with (directory / 'reference.tcl').open('x') as f:
            if getattr(args, 'setup_max_fanout', None) is not None:
                print('read_verilog /out/reference.v\nlink_design Cone\nset clk clock', file=f)
            else:
                for module in sorted(checked):
                    require(SAFE.fullmatch(module), 'Unsafe module')
                    print(f'read_verilog /parts/{module}/mapped.v', file=f)
                print(f'link_design {root}', file=f)
    mounts = ['-v', f'{design}/macros:/macros:ro'] if source['expanded_sram_instances'] else []
    return Probe(root, clock, int(period), input_bits, outputs, mounts)


def compare(args, directory, probe, image):
    """Independently budget the uncut reference in a fresh cgroup."""
    run_bounded(['--cpus=1', f'--memory={args.memory_gib}g', f'--memory-swap={args.memory_gib}g',
                 '-v', f'{directory}:/out', *probe.mounts, '-v', f'{args.output}/parts:/parts:ro',
                 '-w', '/tmp', '--entrypoint', 'bash', image, '-ec',
                 'STEM=reference openroad -no_init -no_splash -threads 1 -exit /out/setup.tcl; '
                 'cp reference.paths /out/reference; cat /sys/fs/cgroup/memory.peak >/out/reference_peak'],
                directory / 'reference.log', args.timeout, threading.Event())


def paths(stream, cells, *, by_launch=False):
    result = {}
    header = next(stream, '').split()
    require(header == ['LINKED', str(cells)], 'Linked setup cell count differs')
    for row in stream:
        if row.strip() == 'END':
            return result
        pin, value, *launch = row.split()
        slack = None if value == 'constant' else float(value)
        if not by_launch:
            require(not launch and slack is not None and math.isfinite(slack) and pin not in result,
                    'Bad reference endpoint')
            result[pin] = slack
        elif slack is None:
            require(not launch and pin not in result, 'Invalid constant endpoint')
            result[pin] = {}
        else:
            require(math.isfinite(slack) and launch in (['core_clock'], ['vclk_core_clock']), 'Invalid launch clock')
            require(pin not in result or (result[pin] and launch[0] not in result[pin]), 'Repeated path')
            result.setdefault(pin, {})[launch[0]] = slack
    raise ValueError('Missing setup report terminator')


def batches(stream, limit):
    previous = -1
    for row in stream:
        tag, count, owners = row.split()
        count, owners = int(count), int(owners)
        require(tag == 'COUNT' and 0 < count <= limit and owners > 0, 'Invalid batch size')
        mapping = {}
        for row in stream:
            if row.startswith('LINKED '):
                break
            pin, label = row.split()
            require(pin not in mapping and re.fullmatch(r'e\d+/\S+|y\d+', pin), 'Invalid target')
            mapping[pin] = label
        # The graph enumerates sequential owners in increasing physical
        # instance order. Check this across batches without a global pin set.
        instances = dict.fromkeys(pin.partition('/')[0] for pin in mapping)
        require(len(instances) == owners, 'Wrong endpoint inventory')
        for instance in instances:
            if instance.startswith('e'):
                require(int(instance[1:]) > previous, 'Repeated or out-of-order sequential owner')
                previous = int(instance[1:])
        slacks = paths(chain([row], stream), count, by_launch=True)
        require(slacks.keys() == mapping.keys(), 'Missing or unexpected setup endpoint')
        yield count, owners, mapping, slacks


def linked_inventory(directory, retained, sizes, compare):
    """Collect area from the linked owners, alongside the endpoint boundary checks."""
    copies, owners, captures = [], Counter(), Counter()
    linked_area = 0
    for name in (['reach', 'reference'] if compare else ['reach']):
        inventory = Counter()
        seen = set()
        with (directory / (name + '.log')).open() as stream:
            for line in stream:
                if line.startswith('LINKED_MASTER '):
                    _, stem, cell, count, nm2 = line.split()
                    count, nm2 = int(count), int(nm2)
                    require(stem == 'reference' if name == 'reference' else re.fullmatch(r'batch\d+', stem),
                            'Bad setup link name')
                    require((stem, cell) not in seen and count > 0 and sizes.get(cell) == nm2,
                            'Unexpected linked master or dimensions')
                    seen.add((stem, cell))
                    inventory[cell] += count
                    if name == 'reach':
                        owners[stem] += count
                        if cell.startswith(('DFF', 'srambank_')):
                            captures[stem] += count
                        linked_area += count * nm2
                if line.startswith('CHECKED_BOUNDARY '):
                    require(name == 'reach', 'Unexpected reference boundary')
                    copies.append(int(line.split()[1]))
                require(not re.search(r'creating black box|module .* not found|unresolved reference|'
                                      r'skipping unexpected instance type|\[ERROR\b|^ERROR:|combinational loop',
                                      line, re.I), 'Setup link diagnostic: ' + line[:180])
        require(inventory == retained, 'Linked master inventory differs in ' + name)
    return linked_area, copies, owners, captures


def buffered_inventory(path, limit, retained, sizes):
    """Extend the setup inventory without changing the original reachability estimate."""
    master, *data = path.read_text().split()
    bound, trees, added, before, after = map(int, data)
    require(master == 'BUFx2_ASAP7_75t_SL' and master in sizes and bound == limit and limit >= 2,
            'Invalid setup buffer master or limit')
    require(0 <= after <= limit and
            ((0 <= before <= limit and before == after and trees == added == 0) or
             (before > limit and after >= 2 and trees > 0 and added >= 2 * trees)),
            'Inconsistent fanout repair counts')
    cells = Counter(retained)
    if added:
        cells[master] += added
    return cells, dict(master=master, pin_limit=limit, trees=trees, added_instances=added,
                       added_um2=added * sizes[master] / 1e6, max_before=before, max_after=after)


def summarize(args, directory, probe, retained, sizes, *, coverage=None):
    limit = getattr(args, 'setup_max_fanout', None)
    buffering = None
    if limit is not None:
        retained, buffering = buffered_inventory(directory / 'buffering', limit, retained, sizes)
    linked_area, copies, cells, captures = linked_inventory(directory, retained, sizes, args.compare_setup)
    srams = {k: v for k, v in retained.items() if k.startswith('srambank_')}
    linked_instances = sum(cells.values())
    reference = None
    reference_peak = None
    if args.compare_setup:
        reference_peak = int((directory / 'reference_peak').read_text())
        require(reference_peak > 0, 'Invalid uncut worker peak')
        with (directory / 'reference').open() as stream:
            reference = paths(stream, sum(retained.values()))
            require(not stream.read(), 'Trailing reference output')
    groups, outputs, budgets = {}, set(), {}
    maximum_error = 0.0
    jobs = largest = loaded = owners = planned = timed = 0
    with (directory / 'paths').open() as stream:
        for count, n, mapping, slacks in batches(stream, args.setup_cell_limit):
            stem = f'batch{jobs}'
            require(cells.pop(stem, 0) <= count, 'Too many area owners in batch')
            initial_outputs = len(outputs)
            jobs += 1
            largest = max(largest, count)
            loaded += count
            owners += n
            planned += len(mapping)
            for pin, label in mapping.items():
                if coverage is not None:
                    # The record order is fixed by the checked hierarchy,
                    # independent of when parallel workers finish.
                    coverage.update(f'{pin} {label} {int(bool(slacks[pin]))}\n'.encode())
                external = pin.startswith('y')
                if external:
                    require(label not in outputs, 'Repeated primary output')
                    outputs.add(label)
                if not slacks[pin]:
                    continue
                slack = min(slacks[pin].values())
                timed += 1
                if reference is not None:
                    # The uncut buffered link uses the flat gate and net IDs
                    # from the same circuit. The raw reference is hierarchical.
                    key = pin if buffering else label
                    require(key in reference, 'Unexpected or repeated endpoint: ' + label)
                    expected = reference.pop(key)
                    error = abs(expected - slack)
                    require(error <= .01 and (expected < 0) == (slack < 0),
                            f'Setup differs at {label}: {slack} vs {expected} ps')
                    maximum_error = max(maximum_error, error)
                group = 'vclk_core_clock' if external else 'core_clock'
                for launch, value in slacks[pin].items():
                    # With zero wire delay and ideal clocks, each virtual
                    # boundary consumes one quarter of every trial period.
                    slope = 1 - .25 * (int(external) + int(launch == 'vclk_core_clock'))
                    key = (launch, group)
                    budgets[key] = max(budgets.get(key, 0.), probe.period - value / slope)
                result = groups.setdefault(group, dict(worst_slack_ps=slack, worst_endpoint=label,
                                                       endpoints=0, violations=0, total_negative_slack_ps=0.))
                result['endpoints'] += 1
                if slack < 0:
                    result['violations'] += 1
                    result['total_negative_slack_ps'] += slack
                if slack < result['worst_slack_ps']:
                    result.update(worst_slack_ps=slack, worst_endpoint=label)
            require(captures.pop(stem, 0) + len(outputs) - initial_outputs == n,
                    'Linked sequential owner count differs in ' + stem)
    require(not cells and not captures, 'Unexpected linked batch')
    sequential = sum(n for name, n in retained.items() if name.startswith(('DFF', 'srambank_')))
    require(len(copies) == jobs and all(n >= 0 for n in copies), 'Incomplete setup boundary checks')
    require(outputs == probe.outputs and owners == sequential + len(outputs), 'Setup targets differ')
    # A flop has one data pin. Each SRAM has ADDRESS[7:0], banksel, read,
    # write and its write bus, all checked against the rising clock.
    extra = sum((width + 10) * retained.get(f'srambank_64x4x{width}_6t122', 0) for width in (32, 64))
    require(planned == owners + extra, 'Sequential input pin count differs')
    require(not reference, 'Missing reference endpoints: ' + str(len(reference or {})))
    require(jobs and timed, 'No timed paths')
    extra_fields = {'buffering': buffering} if buffering else {}
    scope = 'Ideal-clock max paths with 25% I/O delays. No hold or physical signoff.'
    if buffering:
        scope = 'After synthetic BUFx2 insertion. ' + scope
    return dict(period_ps=probe.period, batches=jobs, largest_batch=largest, loaded_cells=loaded,
                linked_instances=linked_instances, linked_area_um2=linked_area / 1e6,
                sequential_instances=sequential, input_bits=probe.input_bits, output_bits=len(outputs),
                target_pins=planned,
                constant_pins=planned - timed, groups=groups, sram_instances=srams,
                disconnected_copy_pins=sum(copies),
                suggested_trial_ps=max(1, math.ceil(max(budgets.values()))),
                estimated_period_ps={f'{a} to {b}': v for (a, b), v in sorted(budgets.items())},
                reference_peak_bytes=reference_peak,
                reference_max_error_ps=maximum_error if reference is not None else None,
                scope=scope, **extra_fields)


def confirm(first, measure):
    """Confirm the suggested period using actual setup runs on the same assembly."""
    clocks = {'core_clock', 'vclk_core_clock'}
    same = ('linked_instances', 'linked_area_um2', 'sequential_instances', 'input_bits',
            'output_bits', 'target_pins', 'constant_pins', 'sram_instances')

    def trial(period):
        result = first if period == first['period_ps'] else measure(period)
        require(result['period_ps'] == period and all(result[k] == first[k] for k in same) and
                result.get('buffering') == first.get('buffering'),
                'Changed setup trial period or inventory')
        groups = result['groups']
        require(groups.keys() == clocks and all(g['endpoints'] > 0 and math.isfinite(g['worst_slack_ps']) and
                (g['violations'] > 0) == (g['worst_slack_ps'] < 0) for g in groups.values()),
                'Expected both setup groups with consistent slacks')
        return groups

    def passes(groups):
        return all(g['violations'] == 0 and g['worst_slack_ps'] >= 0 for g in groups.values())

    period = first['suggested_trial_ps']
    groups = trial(period)
    # Only a measured pass and an adjacent measured failure establish
    # the integer boundary. Allow a one-ps correction for rounding.
    if not passes(groups):
        shorter = groups
        period += 1
        groups = trial(period)
    else:
        shorter = trial(period - 1) if period > 1 else None
        if shorter and passes(shorter):
            period -= 1
            groups = shorter
            shorter = trial(period - 1) if period > 1 else None
    require(passes(groups) and (shorter is None or not passes(shorter)), 'Unconfirmed setup boundary')
    scope = 'Measured ideal-clock setup of this assembled top. No hold, routing or frame execution.'
    extra_fields = {}
    if first.get('buffering'):
        scope = 'After synthetic BUFx2 insertion. ' + scope
        extra_fields['buffering'] = first['buffering']
    return dict(period_ps=period, groups=groups, adjacent_failed_period_ps=period - 1 if shorter else None,
                adjacent_groups=shorter, synthesis_clock_hz=10**12 // period,
                scope=scope, **extra_fields)
