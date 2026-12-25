#!/usr/bin/env python3
"""Bounded controls for module-sized slices of a canonical Yosys design."""
from pathlib import Path
import json
import os
import tempfile
import unittest
from unittest.mock import patch

import split_yosys_rtlil as split
from extract_emitted_rtl import inventory

SRAM = 'srambank_64x4x32_6t122'


def block(name, children=(), attrs=()):
    result = ''.join('attribute \\' + key + ' ' + value + '\n' for key, value in attrs)
    result += 'module \\' + name + '\n'
    for index, child in enumerate(children):
        result += '  cell \\' + child + ' \\i' + str(index) + '\n  end\n'
    return result + 'end\n'


class PartitionPreparationTest(unittest.TestCase):
    def fixture(self, root):
        rtl = root / 'rtl'
        rtl.mkdir()
        (rtl / 'Top.sv').write_text('module Top(input clock);\n Child a(.clock(clock));\n Child b(.clock(clock));\nendmodule\n')
        (rtl / 'Child.sv').write_text(f'module Child(input clock);\n {SRAM} ram(.clk(clock));\nendmodule\n')
        (rtl / 'Unrelated.sv').write_text('module Unrelated(); endmodule\n')
        (rtl / 'filelist.f').write_text('Child.sv\nTop.sv\nUnrelated.sv\nverification/assert/unused.sv\n')
        parts = {
            'library': block('LibraryCell', attrs=[('liberty_cell', '1'), ('whitebox', '1')]),
            'sram': block(SRAM, attrs=[('liberty_cell', '1'), ('blackbox', '1')]),
            'child': block('Child', [SRAM]),
            'top': block('Top', ['Child', 'Child'], [('top', '1')]),
        }
        checkpoint = root / 'design.rtlil'
        checkpoint.write_text('# generated\nautoidx 9\n' + ''.join(parts.values()))
        return rtl, checkpoint, parts

    def test_complete_root_and_child_slices_preserve_shared_instances_and_real_sram(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rtl, checkpoint, parts = self.fixture(root)
            manifest = split.prepare(rtl, checkpoint, 'Top', 'Top', root / 'top')
            self.assertEqual(manifest['direct_dut_children_to_blackbox'], ['Child'])
            self.assertEqual(manifest['direct_child_instances'], {'Child': 2})
            self.assertEqual(manifest['expanded_sram_instances'], {SRAM: 2})
            self.assertEqual((manifest['reachable_definitions'], manifest['library_definitions']), (2, 2))
            self.assertFalse(manifest['physical_qualified'])
            self.assertIn('provenance', manifest['scope'])
            output = (root / 'top/partition.rtlil').read_text()
            for item in parts.values():
                self.assertIn(item, output)
            self.assertNotIn('module \\Unrelated', output)
            self.assertEqual(json.loads((root / 'top/manifest.json').read_text()), manifest)
            child = split.prepare(rtl, checkpoint, 'Top', 'Child', root / 'child')
            self.assertEqual(child['direct_dut_children_to_blackbox'], [])
            self.assertNotIn(parts['top'], (root / 'child/partition.rtlil').read_text())
            with self.assertRaises(FileExistsError):
                split.prepare(rtl, checkpoint, 'Top', 'Top', root / 'top')

    def test_one_index_and_one_slice_per_reachable_definition(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rtl, checkpoint, _ = self.fixture(root)
            batch = root / 'batch'
            with patch.object(split, 'index_checkpoint', wraps=split.index_checkpoint) as index, \
                    patch.object(split, 'split_emission', wraps=split.split_emission) as parse:
                report = split.prepare(rtl, checkpoint, 'Top', None, batch)
            index.assert_called_once_with(checkpoint)
            parse.assert_called_once_with(rtl)
            self.assertEqual(json.loads((batch / 'manifest.json').read_text()), report)
            self.assertEqual(set(report['partitions']), {'Top', 'Child'})
            self.assertEqual(set(p.name for p in batch.iterdir()), {'Top', 'Child', 'manifest.json'})
            self.assertEqual(report['expanded_sram_instances'], {SRAM: 2})
            for module, plan in report['partitions'].items():
                single = root / module
                original = split.prepare(rtl, checkpoint, 'Top', module, single)
                self.assertEqual(original, {**{k: v for k, v in report.items() if k != 'partitions'}, **plan})
                self.assertEqual((batch / module / 'partition.rtlil').read_bytes(),
                                 (single / 'partition.rtlil').read_bytes())
                record = json.loads((batch / module / 'manifest.json').read_text())
                self.assertEqual(record['checkpoint_sha256'], report['checkpoint_sha256'])
                self.assertEqual(record['direct_child_instances'], plan['direct_child_instances'])
                self.assertNotIn('emitted_sha256', record)
                self.assertFalse(record['physical_qualified'])
            with self.assertRaises(FileExistsError):
                split.prepare(rtl, checkpoint, 'Top', None, batch)

    def test_batch_rechecks_early_slices_and_source_before_publishing_any_manifest(self):
        for kind in ('slice', 'rtl', 'filelist', 'checkpoint'):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                rtl, checkpoint, _ = self.fixture(root)
                batch = root / 'batch'
                targets = dict(slice=batch / 'Child/partition.rtlil', rtl=rtl / 'Child.sv',
                               filelist=rtl / 'filelist.f', checkpoint=checkpoint)
                original = split.write_partition

                def corrupt(index, module, *args):
                    result = original(index, module, *args)
                    if module == 'Top':
                        target = targets[kind]
                        stat = target.stat()
                        with target.open('r+b') as stream:
                            stream.write(b'!')
                        os.utime(target, ns=(stat.st_atime_ns, stat.st_mtime_ns))
                    return result

                with patch.object(split, 'write_partition', side_effect=corrupt), self.assertRaisesRegex(
                        ValueError, 'changed'):
                    split.prepare(rtl, checkpoint, 'Top', None, batch)
                self.assertFalse(list(batch.rglob('manifest.json')))

    def test_behavioral_models_remain_external_and_cannot_mask_dut_definitions(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rtl, checkpoint, parts = self.fixture(root)
            path = rtl / 'Models.sv'
            model = f'module {SRAM}(input clk); endmodule\n'
            path.write_text(model)
            with self.assertRaisesRegex(ValueError, 'external'):
                inventory(rtl)
            with self.assertRaisesRegex(ValueError, 'filelist'):
                split.prepare(rtl, checkpoint, 'Top', 'Child', root / 'missing')
            with (rtl / 'filelist.f').open('a') as stream:
                stream.write('Models.sv\n')
            result = split.prepare(rtl, checkpoint, 'Top', 'Child', root / 'child')
            self.assertEqual(result['emitted_sha256'][path.name], split.file_sha256(path))
            self.assertEqual(result['excluded_simulation_models'], [path.name])
            self.assertEqual(result['expanded_sram_instances'], {SRAM: 2})
            self.assertIn(parts['sram'], (root / 'child/partition.rtlil').read_text())
            real = split.write_partition

            def change_model(*args, **kwargs):
                result = real(*args, **kwargs)
                path.write_text(model + '// changed\n')
                return result

            with patch.object(split, 'write_partition', side_effect=change_model):
                with self.assertRaisesRegex(ValueError, 'Emitted RTL changed.*Models.sv'):
                    split.prepare(rtl, checkpoint, 'Top', 'Child', root / 'stale')
            self.assertFalse((root / 'stale/manifest.json').exists())
            for invalid in (model * 2, model + 'module Hidden(); endmodule',
                            model.replace('endmodule', 'module Nested(); endmodule'),
                            model.replace('x32_', 'x64_'), model + 'wire extra;',
                            model.replace('endmodule', '')):
                path.write_text(invalid)
                with self.subTest(invalid=invalid), self.assertRaisesRegex(ValueError, 'SRAM'):
                    split.prepare(rtl, checkpoint, 'Top', 'Child', root / 'invalid')

    def test_only_empty_input_monitors_with_a_matching_guard_are_allowed(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rtl, checkpoint, parts = self.fixture(root)
            source = rtl / 'Monitor.sv'
            text = ('module Monitor(input clock, reset, input [3:0] id);\n'
                    '`ifndef SYNTHESIS\nalways @(posedge clock) begin\n'
                    '  if (!reset && id > 12) begin\n    $error("bad id");\n    $fatal;\n  end\nend\n'
                    '`endif\nendmodule\n')
            source.write_text(text)
            with (rtl / 'filelist.f').open('a') as stream:
                stream.write('Monitor.sv\n')
            top = rtl / 'Top.sv'
            top.write_text(top.read_text().replace('endmodule', ' Monitor guard(.clock(clock));\nendmodule'))
            monitor = ('attribute \\blackbox 1\nmodule \\Monitor\n  wire input 1 \\clock\n'
                       '  wire input 2 \\reset\n  wire width 4 input 3 \\id\nend\n')
            child = block('Top', ['Child', 'Child', 'Monitor'], [('top', '1')])
            design = checkpoint.read_text().replace(parts['top'], child) + monitor
            checkpoint.write_text(design)
            plan = split.prepare(rtl, checkpoint, 'Top', 'Top', root / 'good')
            self.assertEqual(plan['synthesis_empty_monitors'], ['Monitor'])
            self.assertEqual(plan['direct_child_instances']['Monitor'], 1)
            self.assertIn(monitor, (root / 'good/partition.rtlil').read_text())
            batch = split.prepare(rtl, checkpoint, 'Top', None, root / 'batch')
            self.assertEqual(batch['synthesis_empty_monitors'], ['Monitor'])
            self.assertEqual(set(batch['partitions']), {'Top', 'Child'})
            self.assertEqual(batch['partitions']['Top']['direct_child_instances']['Monitor'], 1)
            self.assertEqual(batch['partitions']['Top']['assertion_sources'], {'Monitor': split.file_sha256(source)})
            self.assertIn(monitor, (root / 'batch/Top/partition.rtlil').read_text())
            with self.assertRaisesRegex(ValueError, 'cannot be mapped'):
                split.prepare(rtl, checkpoint, 'Top', 'Monitor', root / 'bad')
            for invalid in (text.replace('input [3:0]', 'output [3:0]'), text.replace('ifndef', 'ifdef'),
                            text.replace('`endif', '`else\nwire enabled;\n`endif'),
                            text.replace('endmodule', 'reg retained;\nendmodule'),
                            text.replace('$error', '$display'), text.replace('reset', 'rst')):
                source.write_text(invalid)
                with self.subTest(source=invalid), self.assertRaisesRegex(ValueError, 'abstracted'):
                    split.prepare(rtl, checkpoint, 'Top', 'Top', root / 'bad')
            source.write_text(text)
            for invalid in (monitor.replace('width 4', 'width 5'), monitor.replace('input 1', 'output 1'),
                            monitor.replace('blackbox', 'whitebox'), monitor.replace('end\n', '  wire \\x\nend\n')):
                checkpoint.write_text(design.replace(monitor, invalid))
                with self.subTest(block=invalid), self.assertRaisesRegex(ValueError, 'abstracted'):
                    split.prepare(rtl, checkpoint, 'Top', 'Top', root / 'bad')

    def test_changed_child_graph_missing_sram_and_unreachable_module_fail_closed(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rtl, checkpoint, parts = self.fixture(root)
            for modified in (
                checkpoint.read_text().replace(parts['top'], block('Top', ['Child'])),
                checkpoint.read_text().replace(parts['child'], ''),
                checkpoint.read_text().replace(parts['sram'], ''),
            ):
                checkpoint.write_text(modified)
                with self.assertRaises(ValueError):
                    split.prepare(rtl, checkpoint, 'Top', 'Top', root / 'never')
                self.assertFalse((root / 'never').exists())
                checkpoint.write_text('# generated\nautoidx 9\n' + ''.join(parts.values()))
            with self.assertRaisesRegex(ValueError, 'not reachable'):
                split.prepare(rtl, checkpoint, 'Top', 'Unrelated', root / 'never')

    def test_abstracted_dut_unknown_library_and_invalid_filelist_are_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rtl, checkpoint, parts = self.fixture(root)
            original = checkpoint.read_text()
            for modified in (
                original.replace(parts['child'], block('Child', [SRAM], [('blackbox', '1')])),
                original.replace(parts['library'], block('LibraryCell')),
                original.replace(parts['sram'], block(SRAM, attrs=[('liberty_cell', '1')])),
            ):
                checkpoint.write_text(modified)
                with self.assertRaises(ValueError):
                    split.prepare(rtl, checkpoint, 'Top', 'Top', root / 'never')
                checkpoint.write_text(original)
            (rtl / 'filelist.f').write_text('Child.sv\nTop.sv\nTop.sv\n')
            with self.assertRaisesRegex(ValueError, 'filelist'):
                split.prepare(rtl, checkpoint, 'Top', 'Top', root / 'never')

    def test_matching_hierarchy_is_not_a_source_or_timing_qualification(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rtl, checkpoint, _ = self.fixture(root)
            child = rtl / 'Child.sv'
            child.write_text(child.read_text().replace('endmodule', "wire changed = 1'b1;\nendmodule"))
            result = split.prepare(rtl, checkpoint, 'Top', 'Top', root / 'out')
            self.assertFalse(result['physical_qualified'])
            self.assertIn('checkpoint provenance', result['scope'])
            self.assertFalse((root / 'out/qualification.json').exists())

    def test_truncated_duplicate_and_unrecognized_checkpoint_syntax_fail(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            _, checkpoint, parts = self.fixture(root)
            original = checkpoint.read_text()
            for altered in (original[:-4], original + parts['top'],
                            original.replace('autoidx 9\n', 'autoidx 9\nunknown command\n')):
                checkpoint.write_text(altered)
                with self.assertRaises(ValueError):
                    split.index_checkpoint(checkpoint)

    def test_changed_checkpoint_and_changed_emission_cannot_produce_a_manifest(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rtl, checkpoint, _ = self.fixture(root)
            indexed = split.index_checkpoint(checkpoint)
            modules = inventory(rtl)
            reachable, libraries, _, _ = split.validate_hierarchy(indexed, modules, 'Top')
            stat = checkpoint.stat()
            with checkpoint.open('r+b') as stream:
                stream.seek(indexed.blocks['Top'].start)
                first = stream.read(1)
                stream.seek(indexed.blocks['Top'].start)
                stream.write(b'X' if first != b'X' else b'Y')
            os.utime(checkpoint, ns=(stat.st_atime_ns, stat.st_mtime_ns))
            with self.assertRaisesRegex(ValueError, 'module changed'):
                split.write_partition(indexed, 'Top', modules, reachable, libraries, root / 'stale.rtlil')

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rtl, checkpoint, _ = self.fixture(root)
            real = split.write_partition
            def modify_after_writing(*args, **kwargs):
                result = real(*args, **kwargs)
                (rtl / 'Child.sv').write_text('module Child(); endmodule\n')
                return result
            with patch.object(split, 'write_partition', side_effect=modify_after_writing):
                with self.assertRaisesRegex(ValueError, 'Emitted RTL changed'):
                    split.prepare(rtl, checkpoint, 'Top', 'Top', root / 'out')
            self.assertFalse((root / 'out/manifest.json').exists())

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rtl, checkpoint, _ = self.fixture(root)
            real = split.write_partition
            def modify_filelist_after_writing(*args, **kwargs):
                result = real(*args, **kwargs)
                (rtl / 'filelist.f').write_text('Child.sv\nTop.sv\n')
                return result
            with patch.object(split, 'write_partition', side_effect=modify_filelist_after_writing):
                with self.assertRaisesRegex(ValueError, 'filelist changed'):
                    split.prepare(rtl, checkpoint, 'Top', 'Top', root / 'out')
            self.assertFalse((root / 'out/manifest.json').exists())


if __name__ == '__main__':
    unittest.main()
