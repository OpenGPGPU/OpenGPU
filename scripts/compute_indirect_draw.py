"""Verify original device-written indirect arguments and the resulting Gallium draw."""
from functools import partial
import os
import subprocess

import compute_owner_protocol as compute
import native_sample_owner_protocol as graphics
from compute_indirect_oracle import Originals, capture
from compute_owner_controller import atomic, input_digest, wait_file
from compute_owner_oracle import SparseMemory, union_original_memory, verify
from compute_rendered_attachment import checked_retirement, require
from native_sample_owner_controller import gl_readback_payload
from native_sample_owner_oracle import verify_gl_vertex_capacity
from owner_process_lifetime import stop_group
from owner_resource_contract import SAMPLE_JOINT_GEOMETRY_PROFILE


def run_indirect_draw(bridge, executor, session, timeout, layout, sample_profile, compute_profile,
                      execution_log, check_qualification):
    dispatch, draw, output = (session / name for name in ('compute', 'graphics', 'results'))
    wait_file(dispatch / 'READY', bridge, None, timeout)
    memory, captured, oracle, originals = (dispatch / name for name in
        ('union.memory', 'record-0.capture', 'oracle.json', 'originals.bytes'))
    guarded = {path: input_digest(path) for path in (memory, captured, oracle, originals)}
    description = compute.strict_json(oracle)
    command, _, writable, _, _, registers = capture(captured.read_bytes(), 0, compute_profile)
    original = Originals(originals.read_bytes())
    with SparseMemory(memory) as before:
        original.verify(before, 0, 0, command)
    physical = description['output']['allocationPhysical']
    require(registers[0x14c] == registers[0x150] and
            [registers[address] for address in range(0xd4, 0xe9, 4)] == [1] * 6 and
            (physical, physical + 8192) in writable, 'wrong original indirect argument dispatch')
    check_qualification()

    running = subprocess.Popen([executor, '--active-indirect-draw', output, session],
        env=dict(os.environ, OPENGPU_COMPUTE_HOST_TIMEOUT=str(timeout)), stdout=execution_log,
        stderr=subprocess.STDOUT, start_new_session=True)
    try:
        def live_json(path):
            wait_file(path, bridge, running, timeout)
            return compute.strict_json(path)

        compute_retired, response = checked_retirement(
            dispatch, live_json, command, compute.held_bytes, compute.retired_bytes)
        actual_originals = (output / 'compute/record-0.originals').read_bytes()
        returned = Originals(actual_originals)
        with SparseMemory(memory) as before, SparseMemory(output / 'compute/record-0.memory') as after:
            verify(before, after, description)
            returned.verify(after, 0, 0, command)
        require({handle: obj.extent for handle, obj in original.objects.items()} ==
                {handle: obj.extent for handle, obj in returned.objects.items()},
                'device argument transfer changed original GEM identities')
        atomic(dispatch / 'returned.bytes', actual_originals)
        atomic(dispatch / 'record-0.retired.response', response)
        atomic(dispatch / 'IMPORT_ARGUMENTS', b'OGCDA001')
        wait_file(dispatch / 'publication.observed', bridge, running, timeout)
        atomic(dispatch / 'BEGIN_CLEANUP', compute.cleanup_authorization())
        compute.checked_cleanup(live_json(dispatch / 'cleanup.json'))
        atomic(dispatch / 'FINAL_RESPONSE', b'OGCMOK01\x01\x00\x00\x00')

        wait_file(draw / 'READY', bridge, running, timeout)
        draw_memory, draw_capture, draw_oracle, vs, fs = (draw / name for name in (
            'union.memory', 'record-0.capture', 'gl-vertex-inputs.json', 'original-vs.words', 'original-fs.words'))
        guarded.update({path: input_digest(path) for path in (draw_memory, draw_capture, draw_oracle, vs, fs)})
        baseline = output / 'graphics/record-0.before.memory'
        wait_file(baseline, bridge, running, timeout)
        with SparseMemory(output / 'compute/cleanup.memory') as prior, SparseMemory(draw_memory) as uploaded:
            require(baseline.read_bytes() == union_original_memory(prior, uploaded),
                    'draw upload replaced compute RAM')
        guarded[baseline] = input_digest(baseline)
        drawing = compute.strict_json(draw_oracle)
        data = draw_capture.read_bytes()
        programs = (vs.read_bytes(), fs.read_bytes())
        verify_draw = partial(verify_gl_vertex_capacity, owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE,
                              color_count=1, instancing=layout, indirect_draw=True)
        with SparseMemory(baseline) as before:
            draw_command = verify_draw(before, None, drawing, programs, data, sample_profile)
        draw_retired, response = checked_retirement(draw, live_json, draw_command,
            partial(graphics.held_bytes, owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE),
            partial(graphics.retired_bytes, owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE))
        with SparseMemory(baseline) as before, SparseMemory(output / 'graphics/record-0.memory') as after:
            require(verify_draw(before, after, drawing, programs, data, sample_profile) == draw_command,
                    'indirect draw changed the original command')
            color = gl_readback_payload(after, drawing['colors'])
        atomic(draw / 'record-0.retired.response', response)
        atomic(draw / 'oracle-authorized.response', graphics.cleanup_authorization())
        compute.checked_cleanup(live_json(draw / 'cleanup.json'))
        require(running.wait(timeout=timeout) == 0 and bridge.poll() is None,
                'indirect draw did not reach observed cleanup')
        check_qualification()
        require(all(input_digest(path) == expected for path, expected in guarded.items()),
                'indirect draw qualification inputs changed')
        atomic(draw / 'gl-vertex-readback.bin', color)
        atomic(draw / 'final-authorized.response', graphics.final_authorization())
        require(bridge.wait(timeout=timeout) == 0, 'GL producer rejected actual results or retirements')
        return compute_retired['serviceCycles'], draw_retired['serviceCycles']
    finally:
        stop_group(running)
