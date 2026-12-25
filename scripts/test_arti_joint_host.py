#!/usr/bin/env python3
"""CPU checks for the private ARTI resource host adapter."""
import json
from pathlib import Path
import tempfile
import unittest

from build_arti_joint_host import (
    BASE, check_replies, device_command, device_config, poll_interval, register_map,
)
from run_arti_joint_blit import check_result


class JointHostTests(unittest.TestCase):
    def test_exact_rtl_list_with_top_first(self):
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp)
            top, ram = rtl / 'GpuHostSystemAxi.sv', rtl / 'SRAM.sv'
            top.touch()
            ram.touch()
            names = rtl / 'filelist.f'
            names.write_text(f'{ram.name}\n{top.name}\n')
            config = device_config(rtl)
            self.assertIn(f'source_files: ["{top}", "{ram}"]', config)
            self.assertIn('width: 640\n', config)
            self.assertIn('height: 480\n', config)
            for other in ('', ram.name + '\n' + ram.name, 'different.sv'):
                names.write_text(f'{top.name}\n{other}\n')
                with self.assertRaises(ValueError):
                    device_config(rtl)

    def test_check_each_profile_before_combining(self):
        rows = [dict(address=i * 4, value=i) for i in range(117)]
        rows += [dict(address=0x600 + i * 4, value=i) for i in range(4)]
        joint = dict(registers=rows[:5], words=rows[5:])
        sample = dict(registers=rows[:5], words=rows[5:-4])
        self.assertEqual(register_map(joint, sample), {r['address']: r['value'] for r in rows})
        for bad in ([], [rows[0]], [dict(address=20, value=6)], [rows[-1]]):
            with self.assertRaises(ValueError):
                register_map(joint, dict(sample, words=bad + sample['words'][1:]))
        for invalid in (-4, 1, 4096, False):
            with self.assertRaises(ValueError):
                register_map(dict(joint, registers=[dict(address=invalid, value=0), *rows[1:5]]), sample)

    def test_qmp_matches_physical_addresses_and_values(self):
        def check(*reads):
            replies = [{'QMP': {}}, {'id': 'cap', 'return': {}}, *reads,
                       {'event': 'SHUTDOWN'}, {'id': 'exit', 'return': {}}]
            check_replies(map(json.dumps, replies), {0: 7, 4: 12})

        first = {'id': 0, 'return': f'{BASE:016x}: 0x00000007\r\n'}
        second = {'id': 4, 'return': f'{BASE+4:x}: 0x0000000c'}
        check(second, first)
        for invalid in ([], [second, second], [dict(first, id=4)],
                        [dict(second, id=8)], [dict(second, error='read fault')],
                        [dict(second, **{'return': f'{BASE+4:x}: 0x00000007'})]):
            with self.assertRaises(ValueError):
                check(first, *invalid)

    def test_private_device_outputs(self):
        original = 'libsystem.a.p/hw_misc_arti-rtl.c.o'
        rule = f'cc -Ibuild -MD -MQ {original} -MF {original}.d -o {original} -c ../hw/misc/arti-rtl.c'
        args = device_command([rule], Path('gen'), Path('out'))
        self.assertNotIn(original, ' '.join(args))
        self.assertIn('-Igen/embedded', args)
        self.assertEqual(args[-1], 'out/arti-rtl.c')
        for flag, target in [('-o', 'arti-device.o'), ('-MQ', 'arti-device.o'), ('-MF', 'arti-device.d')]:
            self.assertEqual(args[args.index(flag)+1], 'out/' + target)
        for commands in ([], [rule, rule], [rule.replace('-o ', '@args -o ')]):
            with self.assertRaises(ValueError):
                device_command(commands, Path('gen'), Path('out'))

    def test_boot_timer_preserves_mmio_wakeup_and_irq_polling(self):
        source = """#define ARTI_IRQ_ACTIVE_NS 100000
#define ARTI_IRQ_IDLE_NS 8000000
    if (s->irq_poll_ns != ARTI_IRQ_ACTIVE_NS) {
        s->irq_poll_ns = ARTI_IRQ_ACTIVE_NS;
    }
    arti_update_irqs(s);
    if (before != UINT64_MAX && before == after)
        s->irq_poll_ns = MIN(s->irq_poll_ns * 2, ARTI_IRQ_IDLE_NS);
    else
        s->irq_poll_ns = ARTI_IRQ_ACTIVE_NS;
    arti_irq_wake(s);
    arti_irq_wake(s);
    s->irq_poll_ns = ARTI_IRQ_ACTIVE_NS;
    s->irq_timer = timer_new_ns(QEMU_CLOCK_HOST, arti_irq_timer, s);
"""
        device = poll_interval(source)
        self.assertIn('#define ARTI_IRQ_BOOT_NS 128000000\n#define ARTI_IRQ_ACTIVE_NS 8000000\n', device)
        self.assertIn('s->irq_poll_ns = ARTI_IRQ_BOOT_NS;\n    s->irq_timer = timer_new_ns(', device)
        self.assertIn('else if (s->irq_poll_ns != ARTI_IRQ_BOOT_NS)', device)
        self.assertEqual(device.count('arti_irq_wake(s);'), 2)
        self.assertIn('arti_update_irqs(s);', device)
        self.assertEqual(device.count('s->irq_poll_ns = ARTI_IRQ_ACTIVE_NS;'), 2)
        for changed in ('', source * 2, source.replace('100000', '200000'),
                        source.replace('arti_irq_wake(s);', '', 1), source.replace('timer_new_ns', 'new_timer')):
            with self.assertRaises(ValueError):
                poll_interval(changed)

    def test_guest_requires_hardware_completion_and_the_exact_readback_case(self):
        lines = [
            'gl_framebuffer_blit: requested OpenGL ES 3.0',
            'gl_framebuffer_blit: renderer opengpu, version OpenGL ES 3.0 Mesa 22.3.6',
            'opengpu: complete framebuffer blit grid=2x1',
            'gl_framebuffer_blit: scissored linear downscale PASS',
            'gl_framebuffer_blit: smoke readback PASS',
        ]
        output = '\r\n'.join(lines)
        check_result(output)
        for line in lines:
            with self.assertRaises(ValueError):
                check_result(output.replace(line, ''))
            with self.assertRaises(ValueError):
                check_result(output + '\n' + line)
        for old, new in [('renderer opengpu', 'renderer llvmpipe'), ('grid=2x1', 'grid=1x1'),
                         ('version OpenGL ES 3.0', 'version OpenGL ES 2.0')]:
            with self.assertRaises(ValueError):
                check_result(output.replace(old, new))


if __name__ == '__main__':
    unittest.main()
