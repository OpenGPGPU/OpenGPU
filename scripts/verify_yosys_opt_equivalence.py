#!/usr/bin/env python3
"""Compare Yosys OPT schedules or two emitted implementations of a component.

This diagnoses optimization strategy, not mapped timing or whole-host synthesis.
All temporary RTLIL and logs are removed on success and failure.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
import time
import uuid

from extract_emitted_rtl import children, code_only, expanded_counts, MACRO
from joint_emitted_components import ports

COARSE = ('proc; check; flatten; opt_expr; opt_clean; check; '
          'opt -nodffe -nosdff; fsm; opt')
FULL_COARSE = 'synth -noshare -flatten -noabc -run :fine'
YOSYS = '/OpenROAD-flow-scripts/tools/install/yosys/bin/yosys'
IDENT = re.compile(r'[A-Za-z_][A-Za-z0-9_$]*\Z')


def gpu_temporary_root():
    root = Path(subprocess.check_output(
        ['git', 'rev-parse', '--path-format=absolute', '--git-common-dir'],
        cwd=Path(__file__).resolve().parents[1], text=True).strip()).parent
    return root / '.artifacts'


def snapshot(rtl):
    return {str(p.relative_to(rtl)): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in sorted(rtl.rglob('*.sv'))}


def component_closure(rtl, top):
    """Inspect every reachable definition, without loading unrelated SRAM models."""
    modules = {}

    def visit(name):
        if name in modules:
            return
        if not IDENT.fullmatch(name) or MACRO.fullmatch(name):
            raise ValueError('External macros cannot be abstracted in this equivalence check')
        path = rtl / (name + '.sv')
        code = code_only(path.read_text())
        definitions = re.findall(r'\bmodule\s+([A-Za-z_][A-Za-z0-9_$]*)\s*([(#])', code)
        if definitions != [(name, '(')] or len(re.findall(r'\bendmodule\b', code)) != 1:
            raise ValueError('Expected one unparameterized emitted definition: ' + name)
        modules[name] = (path, children(code), '')
        for child in modules[name][1]:
            visit(child)

    visit(top)
    return modules, expanded_counts(modules, top)


def run_yosys(image, rtl, work, commands, timeout):
    """Own one resource-bounded container and remove it even on client timeout."""
    name = 'opengpu-opt-' + uuid.uuid4().hex
    command = ['docker', 'run', '--rm', '--name', name, '--network', 'none',
               '--cpus', '1', '--memory', '1g', '--memory-swap', '1g',
               '--mount', f'type=bind,source={rtl},target=/src,readonly',
               '--mount', f'type=bind,source={work},target=/work',
               '-e', 'TMPDIR=/work/tmp', '-e', 'HOME=/work/home', '-w', '/work',
               '--entrypoint', YOSYS, image, '-Q', '-T', '-t', '-d', '-p', commands]
    started = time.monotonic()
    try:
        result = subprocess.run(command, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=timeout)
        if result.returncode:
            raise RuntimeError('Yosys failed:\n' + result.stdout[-6000:])
        return time.monotonic() - started, result.stdout
    finally:
        subprocess.run(['docker', 'rm', '--force', name], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, timeout=30)


def equivalence_commands():
    return ('read_rtlil /work/ordinary.il; rename -top gold; design -stash gold; '
            'read_rtlil /work/fast.il; rename -top gate; design -stash gate; '
            'design -copy-from gold -as gold gold; design -copy-from gate -as gate gate; '
            'equiv_make -inames gold gate equiv; hierarchy -check -top equiv; '
            'equiv_simple; equiv_induct -seq 4; equiv_status -assert')


def scoped_equivalence_commands(*, different_rtl=False, module_ports=None):
    # Keep the hierarchy for the timed runs. Remove the markers on both
    # results and expand the complete designs before comparing their logic.
    # An internal name reused by a different implementation can force an
    # incorrect correspondence. Preserve all ports and the logic behind them.
    prepare = 'setattr -mod -unset keep_hierarchy; '
    if module_ports is not None:
        if not different_rtl or not IDENT.fullmatch(module_ports):
            raise ValueError('Expected one exact module name for RTL comparison')
        prepare += f'select -assert-any {module_ports}; rename -hide {module_ports}/w:*; '
    prepare += 'flatten; memory_map; opt_clean; check -assert; '
    left, right = ('reference', 'candidate') if different_rtl else ('ordinary', 'scoped')
    # A vector enabled FF with synchronous reset can also be emitted as
    # separate bits with constant data folded into their reset muxes.
    normalize = ('dffunmap -srst-only; simplemap t:$mux t:$dffe; opt_expr t:$_MUX_; opt_merge; opt_clean; '
                 if different_rtl else '')
    return (f'read_rtlil /work/{left}.il; ' + prepare + 'rename -top gold; design -stash A; '
            f'read_rtlil /work/{right}.il; ' + prepare + 'rename -top gate; design -copy-from A gold; '
            'equiv_make gold gate equiv; hierarchy -check -top equiv; '
            'opt_merge; opt_clean; ' + normalize + 'equiv_status -assert')


def post_fsm_rounds(log):
    parts = log.split('Executing FSM pass')
    if len(parts) != 2:
        raise RuntimeError('Expected a single FSM pass')
    rounds = parts[1].count('Executing OPT_DFF pass')
    if not rounds:
        raise RuntimeError('Missing post-FSM optimization')
    return rounds


def coarse_rounds(log):
    """Count each global OPT separately, excluding earlier passes and memory lowering."""
    parts = re.split(r'Executing (FSM|WREDUCE|ALUMACC|MEMORY) pass', log)
    if parts[1::2] != ['FSM', 'WREDUCE', 'ALUMACC', 'MEMORY']:
        raise RuntimeError('Unexpected coarse synthesis pass order')
    counts = [part.count('Executing OPT_DFF pass') for part in (parts[2], parts[6])]
    if not all(counts):
        raise RuntimeError('Missing coarse optimization')
    return dict(post_fsm_rounds=counts[0], post_alumacc_rounds=counts[1])


def proven_points(log):
    counts = re.findall(r'Found (\d+) \$equiv cells in equiv:', log)
    if (len(counts) != 1 or int(counts[0]) == 0 or
            f'Of those cells {counts[0]} are proven and 0 are unproven.' not in log):
        raise RuntimeError('Incomplete scoped equivalence proof')
    return int(counts[0])


def pin_image(image):
    image_id = subprocess.check_output(['docker', 'image', 'inspect', '--format',
        '{{.Id}}', image], text=True).strip()
    if not re.fullmatch(r'sha256:[0-9a-f]{64}', image_id):
        raise ValueError('Docker image is not pinned')
    return image_id


def compare(rtl, top, image, temporary_root, timeout, *, pre_opt=None):
    if not IDENT.fullmatch(top):
        raise ValueError('Invalid module identifier')
    rtl = Path(rtl).resolve()
    before = snapshot(rtl)
    modules, closure = component_closure(rtl, top)
    if pre_opt is not None and (not IDENT.fullmatch(pre_opt) or pre_opt not in closure):
        raise ValueError('Select an exact module name in the requested component')
    files = sorted(modules[k][0].name for k in closure)
    if any(not IDENT.fullmatch(Path(f).stem) for f in files):
        raise ValueError('Unsupported emitted filename')
    image_id = pin_image(image)
    temporary_root.mkdir(parents=True, exist_ok=True)
    try:
        with tempfile.TemporaryDirectory(prefix='opt-', dir=temporary_root) as name:
            work = Path(name)
            (work / 'tmp').mkdir(); (work / 'home').mkdir()
            sources = ' '.join('/src/' + f for f in files)
            if pre_opt is None:
                # The ordinary and fast runs share the lowered, flat FSM
                # checkpoint. Mapping inferred memories permits SAT.
                prefix = (f'read_verilog -sv -formal {sources}; hierarchy -check -top {top}; '
                          'proc; flatten; opt_expr; opt_clean; check; opt -nodffe -nosdff; '
                          'fsm; memory_map; write_rtlil /work/base.il')
                variants = {'ordinary': 'opt', 'fast': 'opt -fast'}
                prove = equivalence_commands()
            else:
                prefix = (f'read_verilog -sv -DSYNTHESIS {sources}; hierarchy -check -top {top}; '
                          'setattr -mod -set keep_hierarchy 1; write_rtlil /work/base.il')
                # Pay for the selected module's fixed point inside the timed
                # variant. Both runs still perform all ordinary global passes.
                variants = {'ordinary': COARSE,
                            'scoped': f'proc {pre_opt}; opt {pre_opt}; ' + COARSE}
                prove = scoped_equivalence_commands()
            base_elapsed, _ = run_yosys(image_id, rtl, work, prefix, timeout)
            elapsed = {}
            sizes = {}
            rounds = {}
            for variant, opt in variants.items():
                elapsed[variant], log = run_yosys(image_id, rtl, work,
                    f'read_rtlil /work/base.il; {opt}; check -assert; '
                    f'write_rtlil /work/{variant}.il', timeout)
                if pre_opt is not None:
                    rounds[variant] = post_fsm_rounds(log)
                sizes[variant] = (work / (variant + '.il')).stat().st_size
            proof_elapsed, proof = run_yosys(image_id, rtl, work, prove, timeout)
            if 'Equivalence successfully proven!' not in proof:
                raise RuntimeError('Missing successful equivalence receipt')
            extra = ({'pre_opt': pre_opt, 'post_fsm_rounds': rounds,
                      'equivalence_points': proven_points(proof)} if pre_opt is not None else {})
            return dict(top=top, definitions=len(files), physical_instances=sum(closure.values()),
                        **{k + '_seconds': v for k, v in elapsed.items()}, **extra,
                        rtlil_bytes=sizes, prefix_seconds=base_elapsed,
                        proof_seconds=proof_elapsed, equivalent=True,
                        image_id=image_id, verification_files_guarded=sum('verification/' in p for p in before),
                        rtl_and_verification_unchanged=True, mappedTiming=False, wholeHostQualified=False)
    finally:
        if snapshot(rtl) != before:
            raise RuntimeError('Input RTL or assertion layers changed during comparison')


def compare_rtl(reference, candidate, top, image, temporary_root, timeout, *,
                full_coarse=False, module_ports=None):
    """Measure identical passes on two complete, independently emitted hierarchies."""
    if not IDENT.fullmatch(top):
        raise ValueError('Invalid module identifier')
    roots = dict(reference=Path(reference).resolve(), candidate=Path(candidate).resolve())
    if roots['reference'] == roots['candidate']:
        raise ValueError('Expected two different RTL directories')
    before = {name: snapshot(root) for name, root in roots.items()}
    try:
        if not __debug__:
            raise RuntimeError('Port validation requires Python assertions')
        designs = {name: component_closure(root, top) for name, root in roots.items()}
        boundaries = {top}
        if module_ports is not None:
            if not IDENT.fullmatch(module_ports) or any(module_ports not in modules for modules, _ in designs.values()):
                raise ValueError('Select an exact module name reachable in both components')
            boundaries.add(module_ports)
        for module in sorted(boundaries):
            interfaces = [ports(root / (module + '.sv')) for root in roots.values()]
            if (interfaces[0] != interfaces[1] or
                    not any(direction == 'output' for direction, _ in interfaces[0].values())):
                label = 'top' if module == top else module
                raise ValueError(f'Expected matching {label} ports and at least one output')
        image_id = pin_image(image)
        temporary_root.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='opt-', dir=temporary_root) as name:
            work = Path(name)
            (work / 'tmp').mkdir()
            (work / 'home').mkdir()
            results = {}
            for variant, rtl in roots.items():
                modules, closure = designs[variant]
                sources = ' '.join(f'/src/{module}.sv' for module in sorted(modules))
                passes = FULL_COARSE if full_coarse else COARSE
                commands = (f'read_verilog -sv -DSYNTHESIS {sources}; hierarchy -check -top {top}; '
                            f'setattr -mod -set keep_hierarchy 1; {passes}; check -assert; '
                            f'write_rtlil /work/{variant}.il')
                seconds, log = run_yosys(image_id, rtl, work, commands, timeout)
                rounds = coarse_rounds(log) if full_coarse else dict(post_fsm_rounds=post_fsm_rounds(log))
                results[variant] = dict(definitions=len(modules), physical_instances=sum(closure.values()),
                                        **rounds, seconds=seconds)
            commands = scoped_equivalence_commands(different_rtl=True, module_ports=module_ports)
            _, proof = run_yosys(image_id, roots['candidate'], work, commands, timeout)
            if 'Equivalence successfully proven!' not in proof:
                raise RuntimeError('Missing successful equivalence receipt')
            return dict(top=top, image_id=image_id, **results, equivalent=True, module_ports=module_ports,
                        equivalence_points=proven_points(proof), mappedTiming=False, wholeHostQualified=False)
    finally:
        if any(snapshot(root) != before[name] for name, root in roots.items()):
            raise RuntimeError('Input RTL or assertion layers changed during comparison')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('rtl', type=Path)
    parser.add_argument('--top', action='append', required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--reference-rtl', type=Path,
                      help='compare the supplied RTL with this reference using the same coarse passes')
    mode.add_argument('--pre-opt', help='compare optimizing one reachable module before the full coarse passes')
    parser.add_argument('--full-coarse', action='store_true',
                        help='compare both emissions through the end of coarse synthesis')
    parser.add_argument('--module-ports', metavar='MODULE',
                        help='match this module at its ports without matching its private wire names')
    parser.add_argument('--image', required=True)
    parser.add_argument('--timeout', type=int, default=120)
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error('timeout must be positive')
    if (args.full_coarse or args.module_ports is not None) and args.reference_rtl is None:
        parser.error('--full-coarse and --module-ports require --reference-rtl')
    for top in args.top:
        options = (top, args.image, gpu_temporary_root(), args.timeout)
        result = (compare_rtl(args.reference_rtl, args.rtl, *options, full_coarse=args.full_coarse,
                              module_ports=args.module_ports) if args.reference_rtl is not None
                  else compare(args.rtl, *options, pre_opt=args.pre_opt))
        print(json.dumps(result), flush=True)


if __name__ == '__main__':
    main()
