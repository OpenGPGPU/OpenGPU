"""Check the original rendering and compute sampling of a shared MSAA attachment."""
from functools import partial
import os
import struct
import subprocess

import compute_owner_protocol as compute
import native_sample_owner_protocol as graphics
from compute_counter_source import translate
from compute_indirect_oracle import capture, executable_physical
from compute_owner_controller import atomic, input_digest, wait_file
from compute_owner_oracle import SparseMemory, union_original_memory, verify_byte_changes
from native_sample_owner_oracle import capture as sample_capture, original_gem, verify_gallium_rendered_msaa
from owner_process_lifetime import stop_group
from owner_resource_contract import SAMPLE_JOINT_GEOMETRY_PROFILE


def require(value, message):
    if not value:
        raise ValueError(message)


def verify_compute_inputs(memory, description, data, profile, attachment, graphics_satp, samples):
    command, _, writable, inactive, _, registers = capture(data, 0, profile)
    satp = registers[0x14c]
    require(satp == registers[0x150] and (satp >> 22) & 511 and
            (satp >> 22) & 511 != (graphics_satp >> 22) & 511 and
            satp & 0x3fffff != graphics_satp & 0x3fffff and len(inactive) == 1,
            'compute did not use its own protected VM while graphics retained its original VM')
    require([registers[i] for i in range(0xd4, 0xe9, 4)] == [1, 1, 1, 4, 1, 1],
            'compute attachment dispatch changed its original invocation dimensions')
    require(description['samples'] == samples and samples in (2, 4), 'wrong render sample count')
    original, size = original_gem(memory, attachment)
    require((description['inputPhysical'], description['inputBytes']) == (original, size) and
            all(end <= original or first >= original + size for first, end in writable),
            'compute did not retain the original attachment as a shader input')

    def words(va, count):
        physical = translate(memory, satp, va, 15)
        return struct.unpack(f'<{count}I', memory.read(physical, count * 4))

    texture = description['textureRoot']
    storage = description['storageRoot']
    owner = description['context']
    require((registers[0x484], registers[0x488], registers[0x424], registers[0x430]) ==
            (texture, owner, storage, owner) and
            translate(memory, satp, texture, 15) == description['texturePhysical'],
            'captured compute tables differ from the original protected submit')
    table = words(texture, 32)
    require(table[:8] == (0x47585202, 128, 1, owner, 0, 0, 2, 1), 'wrong attachment texture table')
    binding = words(table[8], 16)
    image = words(table[11], 32)
    require(binding[:10] == (0x47584202, 64, 1, owner, 0, 0, 2, 0, 0, 0) and
            image[:9] == (0x47584901, 128, 1, owner, 0, 0, 0, 7, 3),
            'compute did not select the original RGBA8 multisample image')
    level = words(image[19], 32)
    extent = 256 + 3 * 64 + 4 * samples * 4
    require(level[:9] == (0x47584c01, 128, 1, owner, 0, 0, 0, 7, 0) and
            level[13:18] == (4, 4, 1, 2, 64) and level[19:23] == (0, 0, 256, 0) and
            level[24] == 4 and level[30:32] == (samples, 0) and
            translate(memory, satp, level[12], 15) == original + 256 and
            translate(memory, satp, level[12] + extent - 1, 15) == original + 256 + extent - 1,
            'compute changed the original attachment layer, sample layout or physical backing')
    code = description['codePhysical']
    require(executable_physical(memory, satp, registers[0xcc]) == code,
            'compute launched outside the original code snapshot')
    texture_ops = [word >> 26 for word, in struct.iter_unpack('<I', memory.read(code, description['codeBytes']))
                   if word & 0x0200007f == 0x0200002b]
    require(texture_ops.count(29) >= 2 and 6 in texture_ops, 'compute lost the two sample fetches or size query')

    result, result_size = original_gem(memory, {'physical': description['outputPhysical'],
                                                 'bytes': description['outputBytes']})
    ssbo = words(storage, 16)
    require(ssbo[:10] == (0x47534201, 64, 1, owner, 0, 0, 0, 1, 1, 1) and
            translate(memory, satp, ssbo[10], 15) == result and
            ssbo[11] - ssbo[10] == 192 and (result, result + 192) in writable and result_size >= 192 and
            memory.read(result, 192) == struct.pack('<I', samples) + bytes([0xa5]) * 188,
            'compute lost the original result view or shader arguments')
    return command, result


def expected_words(samples):
    # The graphics shader writes (sample ID / 4, 0, 1, 1) in layer 2.
    # Layer 1 remains filled with the original guards.
    red = (0, 64, 128, 191)
    values = [red[lane & (samples - 1)] / 255 for lane in range(4)]
    return struct.pack('<20f12I', *values, *([0.0] * 4), *([1.0] * 8), *([165 / 255] * 4),
                       *([4] * 8), *([2] * 4))


def checked_retirement(session, live_json, command, make_held, make_retired):
    held = live_json(session / 'record-0.held.json')
    require(held['commandId'] == command, 'held receipt changed the original command')
    atomic(session / 'record-0.held.response', make_held(held))
    retired = live_json(session / 'record-0.retired.json')
    return retired, make_retired(retired, held)


def run_attachment(bridge, executor, session, timeout, samples, sample_profile, compute_profile,
                   execution_log, check_qualification):
    draw = session / 'graphics'
    dispatch = session / 'compute'
    output = session / 'results'
    wait_file(draw / 'READY', bridge, None, timeout)
    draw_inputs = [draw / name for name in
                   ('union.memory', 'record-0.capture', 'gl-vertex-inputs.json', 'original-vs.words', 'original-fs.words')]
    guarded = {path: input_digest(path) for path in draw_inputs}
    memory, draw_capture, drawing, vs, fs = draw_inputs
    draw_data = draw_capture.read_bytes()
    description = compute.strict_json(drawing)
    programs = (vs.read_bytes(), fs.read_bytes())
    verify_draw = partial(verify_gallium_rendered_msaa, owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE, samples=samples)
    with SparseMemory(memory) as before:
        draw_command = verify_draw(before, None, description, programs, draw_data, sample_profile)
    _, draw_registers, _ = sample_capture(draw_data, sample_profile, owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE)
    check_qualification()
    env = dict(os.environ, OPENGPU_COMPUTE_HOST_TIMEOUT=str(timeout))
    running = subprocess.Popen([executor, '--active-rendered-attachment', output, session],
                               env=env, stdout=execution_log, stderr=subprocess.STDOUT, start_new_session=True)
    try:
        def live_json(path):
            wait_file(path, bridge, running, timeout)
            return compute.strict_json(path)

        draw_retired, draw_response = checked_retirement(
            draw, live_json, draw_command, partial(graphics.held_bytes, owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE),
            partial(graphics.retired_bytes, owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE))
        draw_returned = output / 'graphics/record-0.memory'
        with SparseMemory(memory) as before, SparseMemory(draw_returned) as after:
            require(verify_draw(before, after, description, programs, draw_data, sample_profile) == draw_command,
                    'original rendered sample verification changed the command')
        guarded[draw_returned] = input_digest(draw_returned)
        atomic(draw / 'record-0.retired.response', draw_response)

        wait_file(dispatch / 'READY', bridge, running, timeout)
        upload, dispatch_capture, oracle = (dispatch / name for name in ('union.memory', 'record-0.capture', 'oracle.json'))
        guarded.update({path: input_digest(path) for path in (upload, dispatch_capture, oracle)})
        next_description = compute.strict_json(oracle)
        baseline = output / 'compute/record-0.before.memory'
        wait_file(baseline, bridge, running, timeout)
        with SparseMemory(draw_returned) as prior, SparseMemory(upload) as loaded:
            require(baseline.read_bytes() == union_original_memory(prior, loaded),
                    'compute upload changed device-written attachment bytes or graphics mappings')
        data = dispatch_capture.read_bytes()
        with SparseMemory(baseline) as before:
            command, result = verify_compute_inputs(before, next_description, data, compute_profile,
                                                     description['colors'][0], draw_registers[0x14c], samples)
        guarded[baseline] = input_digest(baseline)
        atomic(dispatch / 'record-0.admit', b'OGNGA001' + struct.pack('<II', 0, len(data)) + data)

        compute_retired, response = checked_retirement(dispatch, live_json, command, compute.held_bytes, compute.retired_bytes)
        with SparseMemory(baseline) as before, SparseMemory(output / 'compute/record-0.memory') as after:
            verify_byte_changes(before, after, [(result + 4, expected_words(samples))])
        require(all(input_digest(path) == expected for path, expected in guarded.items()),
                'rendered attachment qualification inputs changed during execution')
        check_qualification()
        atomic(dispatch / 'record-0.retired.response', response)
        atomic(dispatch / 'BEGIN_CLEANUP', compute.cleanup_authorization())
        compute.checked_cleanup(live_json(dispatch / 'cleanup.json'))
        atomic(dispatch / 'FINAL_RESPONSE', b'OGCMOK01\x01\x00\x00\x00')
        atomic(draw / 'oracle-authorized.response', graphics.cleanup_authorization())
        compute.checked_cleanup(live_json(draw / 'cleanup.json'))
        require(running.wait(timeout=timeout) == 0 and bridge.poll() is None,
                'both owner cleanups must be observed before the source exits')
        check_qualification()
        require(all(input_digest(path) == expected for path, expected in guarded.items()),
                'rendered attachment qualification inputs changed during cleanup')
        atomic(draw / 'final-authorized.response', graphics.final_authorization())
        require(bridge.wait(timeout=timeout) == 0, 'source producer rejected the observed cleanups')
        return draw_retired['serviceCycles'], compute_retired['serviceCycles']
    finally:
        stop_group(running)
