#!/usr/bin/env python3
"""Fail-closed component selection, proof receipts and owned-container cleanup."""
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import verify_yosys_opt_equivalence as q

ROOT = Path(__file__).resolve().parents[1]


class OptEquivalenceTests(unittest.TestCase):
    def setUp(self):
        parent = ROOT / '.artifacts'
        parent.mkdir(exist_ok=True)
        self.directory = tempfile.TemporaryDirectory(prefix='opt-test-', dir=parent)
        self.addCleanup(self.directory.cleanup)
        self.rtl = Path(self.directory.name)

    def source(self, name, text):
        path = self.rtl / (name + '.sv')
        path.write_text(text)
        return path

    def test_reused_definition_retains_both_physical_instances(self):
        self.source('Top', 'module Top(input a, output y); Leaf a0(.a(a),.y()); Leaf a1(.a(a),.y(y)); endmodule')
        self.source('Leaf', 'module Leaf(input a, output y); assign y=a; endmodule')
        modules, counts = q.component_closure(self.rtl, 'Top')
        self.assertEqual(set(modules), {'Top', 'Leaf'})
        self.assertEqual(counts, {'Top': 1, 'Leaf': 2})

    def test_unrelated_simulation_macro_file_is_not_loaded(self):
        self.source('Top', 'module Top(input a, output y); assign y=a; endmodule')
        self.source('Models', 'module Models(); endmodule module srambank_1x1x1_6t122(); endmodule')
        self.assertEqual(q.component_closure(self.rtl, 'Top')[1], {'Top': 1})

    def test_reachable_macro_cannot_be_abstracted(self):
        self.source('Top', 'module Top(); srambank_64x4x32_6t122 mem(); endmodule')
        with self.assertRaisesRegex(ValueError, 'External macros'):
            q.component_closure(self.rtl, 'Top')

    def test_recursive_hierarchy_rejected(self):
        self.source('Top', 'module Top(); Top recursive(); endmodule')
        with self.assertRaisesRegex(ValueError, 'Recursive'):
            q.component_closure(self.rtl, 'Top')

    def test_missing_definition_rejected(self):
        self.source('Top', 'module Top(); Missing child(); endmodule')
        with self.assertRaises(FileNotFoundError):
            q.component_closure(self.rtl, 'Top')

    def test_parameterized_and_duplicate_definitions_rejected(self):
        for text in ('module Top #(parameter N=2)(); endmodule',
                     'module Top(); endmodule module Other(); endmodule'):
            self.source('Top', text)
            with self.assertRaisesRegex(ValueError, 'one unparameterized'):
                q.component_closure(self.rtl, 'Top')

    def test_identifier_cannot_inject_commands(self):
        with self.assertRaisesRegex(ValueError, 'Invalid module'):
            q.compare(self.rtl, 'Top; delete *', 'unused', self.rtl, 1)

    def test_pre_opt_requires_one_reachable_module(self):
        self.source('Top', 'module Top(input a, output y); assign y=a; endmodule')
        self.source('Unrelated', 'module Unrelated(); endmodule')
        for selector in ('*', 'Top; delete *', 'Unrelated', ''):
            with self.subTest(selector=selector), self.assertRaisesRegex(ValueError, 'exact module name'):
                q.compare(self.rtl, 'Top', 'unused', self.rtl, 1, pre_opt=selector)

    def test_reference_requires_distinct_inputs_and_compatible_outputs(self):
        reference = self.rtl / 'reference'
        reference.mkdir()
        self.source('Top', 'module Top(input a, output y); assign y=a; endmodule')
        with self.assertRaisesRegex(ValueError, 'different RTL'):
            q.compare_rtl(self.rtl, self.rtl, 'Top', 'unused', self.rtl, 1)
        for header in ('input a, output [1:0] y', 'input a, output z', 'input a'):
            (reference / 'Top.sv').write_text(f'module Top({header}); endmodule')
            with self.subTest(header=header), self.assertRaisesRegex(ValueError, 'matching top ports'):
                q.compare_rtl(reference, self.rtl, 'Top', 'unused', self.rtl, 1)

    def test_mutation_in_either_emission_rejects_the_pair(self):
        roots = [self.rtl / side for side in ('before', 'after')]
        for root in roots:
            (root / 'verification').mkdir(parents=True)
            (root / 'Top.sv').write_text('module Top(input a, output y); assign y=a; endmodule')
        for changed in roots:
            def run(image, rtl, work, commands, timeout):
                if 'equiv_status' in commands:
                    (changed / 'verification/Top.sv').write_text('// layer added during proof')
                    return 0, ('Equivalence successfully proven!\nFound 1 $equiv cells in equiv:\n'
                               'Of those cells 1 are proven and 0 are unproven.')
                return 0, 'Executing FSM pass\nExecuting OPT_DFF pass'

            with self.subTest(changed=changed), patch.object(q, 'pin_image', return_value='image'), \
                 patch.object(q, 'run_yosys', side_effect=run):
                with self.assertRaisesRegex(RuntimeError, 'assertion layers changed'):
                    q.compare_rtl(*roots, 'Top', 'image', self.rtl, 1)
            self.assertEqual(list(self.rtl.glob('opt-*')), [])

    def test_module_ports_requires_exact_reachable_matching_interfaces(self):
        reference = self.rtl / 'reference'
        reference.mkdir()
        parent = 'module Top(input a, output y); Leaf l(.a(a),.y(y)); endmodule'
        (reference / 'Top.sv').write_text(parent)
        (reference / 'Leaf.sv').write_text('module Leaf(input a, output y); assign y=a; endmodule')
        self.source('Top', 'module Top(input a, output y); assign y=a; endmodule')
        self.source('Leaf', 'module Leaf(input [1:0] a, output y); assign y=a[1]; endmodule')
        args = (reference, self.rtl, 'Top', 'unused', self.rtl, 1)
        for selector in ('*', 'Top; delete *', 'Leaf', ''):
            with self.subTest(selector=selector), self.assertRaisesRegex(ValueError, 'exact module name'):
                q.compare_rtl(*args, module_ports=selector)
        self.source('Top', parent)
        with self.assertRaisesRegex(ValueError, 'matching Leaf ports'):
            q.compare_rtl(*args, module_ports='Leaf')

    def test_coarse_rounds_stop_at_pass_boundaries(self):
        opt = 'Executing OPT_DFF pass\n'
        fsm, width, alu, memory = (f'Executing {name} pass\n' for name in ('FSM', 'WREDUCE', 'ALUMACC', 'MEMORY'))
        log = opt * 3 + fsm + opt * 2 + width + opt + alu + opt * 29 + memory + opt * 7
        self.assertEqual(q.coarse_rounds(log), dict(post_fsm_rounds=2, post_alumacc_rounds=29))
        for invalid in (log.replace(alu, ''), log + memory, log.replace(alu, width),
                        fsm + width + alu + opt + memory, fsm + opt + width + alu + memory,
                        fsm + opt + alu + opt + width + memory):
            with self.assertRaises(RuntimeError):
                q.coarse_rounds(invalid)

    def test_scoped_rounds_exclude_local_and_initial_optimization(self):
        opt = 'Executing OPT_DFF pass\n'
        fsm = 'Executing FSM pass\n'
        self.assertEqual(q.post_fsm_rounds(opt * 15 + fsm + opt * 3), 3)
        for log in (opt, opt + fsm, fsm + opt + fsm + opt):
            with self.assertRaises(RuntimeError):
                q.post_fsm_rounds(log)

    def test_scoped_proof_requires_nonempty_complete_comparison(self):
        proof = 'Found 6 $equiv cells in equiv:\nOf those cells 6 are proven and 0 are unproven.'
        self.assertEqual(q.proven_points(proof), 6)
        for log in ('', proof + proof, proof.replace('6', '0'), proof.replace('6 are', '5 are'),
                    proof.replace('0 are unproven', '1 are unproven')):
            with self.assertRaises(RuntimeError):
                q.proven_points(log)

    def test_timeout_still_removes_owned_container(self):
        def run(args, **kwargs):
            if args[:2] == ['docker', 'run']:
                raise subprocess.TimeoutExpired(args, 1)
            return subprocess.CompletedProcess(args, 0)
        with patch.object(q.subprocess, 'run', side_effect=run) as call:
            with self.assertRaises(subprocess.TimeoutExpired):
                q.run_yosys('image', self.rtl, self.rtl, 'help', 1)
        first, cleanup = [c.args[0] for c in call.call_args_list]
        self.assertEqual(cleanup, ['docker', 'rm', '--force', first[first.index('--name') + 1]])

    def test_failed_proof_cannot_return_success_and_cleans_container(self):
        def run(args, **kwargs):
            return subprocess.CompletedProcess(args, 1 if args[1] == 'run' else 0,
                                               stdout='ERROR: Unproven $equiv cells')
        with patch.object(q.subprocess, 'run', side_effect=run) as call:
            with self.assertRaisesRegex(RuntimeError, 'Unproven'):
                q.run_yosys('image', self.rtl, self.rtl, 'equiv_status -assert', 1)
        self.assertEqual(call.call_args_list[-1].args[0][1:3], ['rm', '--force'])

    def test_layer_mutation_retires_otherwise_successful_proof(self):
        self.source('Top', 'module Top(input a, output y); assign y=a; endmodule')
        layer = self.rtl / 'verification/assert/Top.sv'
        layer.parent.mkdir(parents=True)
        layer.write_text('// original assertions')
        def run(image, rtl, work, commands, timeout):
            for name in ('ordinary.il', 'fast.il'):
                (work / name).write_text('diagnostic mock')
            if 'equiv_status' in commands:
                layer.write_text('// changed assertion source')
                return 0, 'Equivalence successfully proven!'
            return 0, ''
        with patch.object(q.subprocess, 'check_output', return_value='sha256:' + '0' * 64), \
             patch.object(q, 'run_yosys', side_effect=run):
            with self.assertRaisesRegex(RuntimeError, 'assertion layers changed'):
                q.compare(self.rtl, 'Top', 'image', self.rtl, 1)
        self.assertEqual(list(self.rtl.glob('opt-*')), [])


if __name__ == '__main__':
    import argparse
    parser = argparse.ArgumentParser()
    parser.add_argument('--image')
    args, remaining = parser.parse_known_args()
    if args.image:
        class ActualOptProofTests(OptEquivalenceTests):
            # Select only these integration cases rather than rerunning the
            # inherited CPU guards when a pinned image is explicitly supplied.
            def test_actual_sequential_enable_reset_cancel_equivalence(self):
                self.source('Owner', '''module Owner(input clock, reset, cancel, enable,
                    input [15:0] data, output reg [15:0] value);
                    always @(posedge clock) if(reset || cancel) value<=0;
                    else if(enable) value<=data; endmodule''')
                result = q.compare(self.rtl, 'Owner', args.image, self.rtl, 60)
                self.assertTrue(result['equivalent'])

            def test_actual_changed_state_transition_rejected(self):
                self.source('Golden', '''module Owner(input clock, reset, enable,
                    input [15:0] data, output reg [15:0] value);
                    always @(posedge clock) if(reset) value<=0;
                    else if(enable) value<=data; endmodule''')
                self.source('Broken', (self.rtl / 'Golden.sv').read_text().replace(
                    'value<=data', 'value<=~data'))
                (self.rtl / 'tmp').mkdir(); (self.rtl / 'home').mkdir()
                q.run_yosys(args.image, self.rtl, self.rtl,
                    'read_verilog -formal /src/Golden.sv; proc; opt; '
                    'write_rtlil /work/ordinary.il; design -reset; '
                    'read_verilog -formal /src/Broken.sv; proc; opt; '
                    'write_rtlil /work/fast.il', 60)
                with self.assertRaisesRegex(RuntimeError, 'Unproven|unproven'):
                    q.run_yosys(args.image, self.rtl, self.rtl,
                                q.equivalence_commands(), 60)

            def test_actual_reference_with_split_enable_and_changed_child(self):
                reference = self.rtl / 'reference'
                candidate = self.rtl / 'candidate'
                for root in (reference, candidate):
                    root.mkdir()
                    (root / 'Top.sv').write_text('''module Top(input clock, enable, reset, d, output [1:0] y);
                        Leaf child(.clock(clock), .enable(enable), .reset(reset), .d(d), .q(y)); endmodule''')
                header = 'module Leaf(input clock, enable, reset, d, output reg [1:0] q); '
                (reference / 'Leaf.sv').write_text(header + '''
                    always @(posedge clock) if(enable) q <= reset ? 2'b10 : {1'b0, d}; endmodule''')
                split = header + '''always @(posedge clock) if(enable) begin
                    q[1] <= reset;
                    q[0] <= reset ? 1'b0 : d;
                end endmodule'''
                leaf = candidate / 'Leaf.sv'
                leaf.write_text(split)
                result = q.compare_rtl(reference, candidate, 'Top', args.image, self.rtl, 60)
                self.assertGreater(result['equivalence_points'], 0)
                for name in ('reference', 'candidate'):
                    self.assertEqual(result[name]['physical_instances'], 2)
                    self.assertGreater(result[name]['post_fsm_rounds'], 0)
                leaf.write_text(split.replace(' : d;', ' : ~d;'))
                with self.assertRaisesRegex(RuntimeError, 'Unproven|unproven'):
                    q.compare_rtl(reference, candidate, 'Top', args.image, self.rtl, 60)
                self.assertEqual(list(self.rtl.glob('opt-*')), [])

            def test_full_coarse_keeps_logic_behind_module_ports(self):
                before, after = self.rtl / 'before', self.rtl / 'after'
                for root in (before, after):
                    root.mkdir()
                    (root / 'Top.sv').write_text('''module Top(input clock, enable, d, output [2:0] y);
                        Leaf l(.clock(clock),.enable(enable),.d(d),.q(y)); endmodule''')
                header = '''module Leaf(input clock, enable, d, output [2:0] q);
                    reg [2:0] value;
                    assign q = value; '''
                (before / 'Leaf.sv').write_text(header + '''reg [2:0] payload;
                    always @(posedge clock) if(enable) begin
                        payload <= {1'b0, d, 1'b0};
                        value <= payload;
                    end endmodule''')
                split = header + '''reg bit_q;
                    always @(posedge clock) if(enable) begin
                        bit_q <= d;
                        value <= {1'b0, bit_q, 1'b0};
                    end endmodule'''
                for top in ('Leaf', 'Top'):
                    with self.subTest(top=top):
                        args_ = (before, after, top, args.image, self.rtl, 60)
                        leaf = after / 'Leaf.sv'
                        leaf.write_text(split)
                        result = q.compare_rtl(*args_, full_coarse=True, module_ports='Leaf')
                        self.assertEqual(result['module_ports'], 'Leaf')
                        # Both constant zeros can share one comparison point.
                        self.assertGreater(result['equivalence_points'], 0)
                        for side in ('reference', 'candidate'):
                            self.assertGreater(result[side]['post_fsm_rounds'], 0)
                            self.assertGreater(result[side]['post_alumacc_rounds'], 0)
                        for bad in (split.replace('bit_q <= d;', 'bit_q <= ~d;'),
                                    split.replace("{1'b0,", "{1'b1,"),
                                    split.replace(", 1'b0}", ", 1'b1}")):
                            leaf.write_text(bad)
                            with self.assertRaisesRegex(RuntimeError, 'Unproven|unproven'):
                                q.compare_rtl(*args_, full_coarse=True, module_ports='Leaf')
                self.assertEqual(list(self.rtl.glob('opt-*')), [])

            def test_actual_scoped_child_and_changed_transition(self):
                self.source('Parent', '''module Parent(input clock, enable, data, output a, b);
                    Stage first(.clock(clock),.enable(enable),.d(data),.q(a));
                    Stage second(.clock(clock),.enable(enable),.d(a),.q(b)); endmodule''')
                child = self.source('Stage', '''module Stage(input clock, enable, d, output reg q);
                    always @(posedge clock) if(enable) q<=d; endmodule''')
                result = q.compare(self.rtl, 'Parent', args.image, self.rtl, 60, pre_opt='Stage')
                self.assertEqual(result['physical_instances'], 3)
                self.assertEqual(set(result['post_fsm_rounds']), {'ordinary', 'scoped'})
                self.assertGreater(result['equivalence_points'], 0)
                self.assertFalse(result['wholeHostQualified'])
                self.assertFalse(result['mappedTiming'])
                self.assertEqual(list(self.rtl.glob('opt-*')), [])
                # Change a child only. A comparison that ignored the hierarchy
                # would still see byte-identical Parent modules.
                self.source('Broken', child.read_text().replace('q<=d', 'q<=~d'))
                (self.rtl / 'tmp').mkdir()
                (self.rtl / 'home').mkdir()
                for name, variant in [('Stage', 'ordinary'), ('Broken', 'scoped')]:
                    q.run_yosys(args.image, self.rtl, self.rtl,
                        f'read_verilog -sv /src/Parent.sv /src/{name}.sv; hierarchy -check -top Parent; '
                        f'setattr -mod -set keep_hierarchy 1; proc; opt; write_rtlil /work/{variant}.il', 60)
                with self.assertRaisesRegex(RuntimeError, 'Unproven|unproven'):
                    q.run_yosys(args.image, self.rtl, self.rtl, q.scoped_equivalence_commands(), 60)

        # Inherited tests have already run in their original class.
        for name in list(vars(OptEquivalenceTests)):
            if name.startswith('test_'):
                setattr(ActualOptProofTests, name, None)
    unittest.main(argv=[__file__, *remaining])
