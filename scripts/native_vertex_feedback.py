"""Verify live GLES transform feedback, application readback and primitive query scopes."""
import json
import os
from pathlib import Path
import struct
import subprocess

from compute_owner_controller import atomic, wait_file
from compute_owner_oracle import SparseMemory
from compute_owner_protocol import strict_json
from native_joint_geometry_live_oracle import cleanup_checked
from native_joint_geometry_mesa_oracle import feedback_step
from native_sample_graphics_controller import wait_cleanup
from native_sample_owner_oracle import (catalog_fields, field, fields, original_gem,
    public_gl_draw_completion, public_gl_draw_inputs, public_multisample_writable, public_sample_frame)
from owner_process_lifetime import stop_group
from qualify_native_joint_geometry_live import check_inputs, digest, regular, require

ROOT = Path(__file__).resolve().parents[1]
POSITIONS = ((-1., -1., 0., 1.), (3., -1., 0., 1.), (-1., 3., 0., 1.))


def feedback_layout(separate):
    # (physical byte offset, bound bytes, components per vertex)
    return ((64, 128, 4), (320, 128, 4), (448, 64, 1)) if separate else ((64, 256, 9),)


def feedback_bytes(separate, draws):
    expected = bytearray(b'\x5a' * 512)
    for i, (x, y, z, w) in enumerate(POSITIONS * draws):
        values = (x, y, z, w, x + .5, y + 1., z + 2., w + 3., x + 5.)
        for offset, _, components in feedback_layout(separate):
            struct.pack_into(f'<{components}f', expected, offset + i * components * 4, *values[:components])
            values = values[components:]
    return bytes(expected)


def check_checkpoint(control, final, root, separate, index):
    layout = feedback_layout(separate)
    strides = tuple(item[2] for item in layout) + (0,) * (4 - len(layout))

    def offsets(draws):
        return tuple(word for stride in strides for word in (12 * draws * stride, 0))

    require(control[:5] == (0x47544601, 512, 1, 4 if index else 0, 1) and control[5] and control[6] and
            control[7:14] == (2, int(not separate) | (2 if index else 0), len(layout), *strides) and
            control[28:42] == (*offsets(index), index, 0, 3 * index, 0, 0, root) and
            control[48:] == (*range(8), 68) + (0,) * 71,
            'wrong GTF1 triangle, varying order or restored primitive count')
    draws = index + 1
    expected = list(control)
    expected[3] = 5
    expected[8] |= 2
    expected[28:44] = (*offsets(draws), draws, 0, draws * 3, 0, 0, root, 0, 6)
    require(final == tuple(expected), 'GTF1 eviction lost the committed primitive count or target offsets')


def verify_vertex_feedback(initial, returned, description, programs, begin, draw, separate, index):
    begin_regs, page, control = feedback_step(begin, 5 if index else 0, 12)
    draw_regs, _, _ = feedback_step(draw, 7 if index else 1, 7)
    regs = begin_regs | draw_regs
    require((regs[0xec], regs[0x104], regs[0x108], regs[0x10c], regs[0x110]) ==
            (24 if index else 16, 1, control[6], control[5], 0),
            'wrong original vertex capture scope or raster discard')
    space, job, get = public_sample_frame(initial, description, regs, 1, samples=1, epoch=index + 1)
    writable = [(m['physical'], m['physical'] + m['bytes']) for m in space.maps if m.get('writable')]
    require([(m['physical'], m['bytes'], m['executable']) for m in description['privateSegments']
             if m.get('writable')] == [(page, 512, False)],
            'unexpected writable or executable private feedback mapping')
    require(space.physical(begin_regs[0xf4], 512, writable=True) == page,
            'GTF1 record escaped the original writable mapping')
    final = struct.unpack('<128I', returned.read(page, 512))
    check_checkpoint(control, final, regs[0x14c], separate, index)

    view = description['feedback']
    target, size = original_gem(initial, view['allocation'])
    layout = feedback_layout(separate)
    require(size >= 512 and (view['offset'], view['bytes']) == layout[0][:2],
            'wrong application feedback target')
    allowed = [(page, page + 512)]
    for i, (offset, extent, stride) in enumerate(layout):
        va, end, high = control[16 + i * 3:19 + i * 3]
        require((end | high << 32) == va + extent and
                space.physical(va, extent, writable=True) == target + offset,
                'GTF1 does not reference the bound byte range')
        start = target + offset + 12 * index * stride
        allowed.append((start, start + 12 * stride))
    require(initial.read(target, 512) == feedback_bytes(separate, index) and
            returned.read(target, 512) == feedback_bytes(separate, index + 1),
            'vertex capture changed a guard, previous vertex, position, varying or point size')

    descriptor = space.read(struct.unpack_from('<I', job, 16 * 4)[0], 2048)
    dc = fields(ROOT / 'driver/opengpu_native_binned_abi.h', 'OPENGPU_NATIVE_BINNED_DRAW_')
    sc = catalog_fields(json.loads((ROOT / 'docs/abi/typed-fragment-state-v1.json').read_text()))
    state = space.read(get('FRAME_STATES_BASE'), 512)

    def vertex(name):
        return field(descriptor, dc, 'DRAW_VERTEX_GEOMETRY_VERTEX_' + name)

    vertices = b''.join(struct.pack('<4f', *position) for position in POSITIONS)
    require(vertex('VERSION') == 2, 'vertex capture lost the point size output')
    public_gl_draw_inputs(initial, space, writable, description, programs, vertex,
                          field(state, sc, 'fragment.shaderPc'), vertices, vertex_offset=0)
    require(len(description['colors']) == 1, 'vertex capture requires one color attachment')
    color, color_size = original_gem(initial, description['colors'][0])
    prefix = 'FRAME_IMAGE_VIEWS0_'
    require(color != target and color_size >= 208 and
            tuple(get(prefix + name) for name in ('IMAGEWIDTH', 'IMAGEHEIGHT', 'ROWPITCH', 'STORE')) == (4, 4, 64, 1)
            and public_multisample_writable(space, writable, get(prefix + 'BASE'), get(prefix + 'LIMIT')) ==
            (color, color + 208), 'wrong original vertex feedback attachment')
    for y in range(4):
        at = color + y * 64
        require(returned.read(at, 16) == b'\xff' * 16 and (not index or initial.read(at, 16) == b'\xff' * 16),
                'vertex feedback lost a shaded pixel or changed it during discard')
        if not index:
            allowed.append((at, at + 16))
    public_gl_draw_completion(initial, returned, regs[0xc4], space, job, get, vertex, writable, allowed)
    return (regs[0x14c], control[5:7], tuple(programs), (target, size), (color, color_size))


def exchange_vertex_feedback(session, results, executor, bridge, timeout, identities, separate):
    memory = session / 'union.memory'
    wait_file(memory, bridge, None, timeout)
    identities[memory] = digest(memory)
    running = subprocess.Popen([executor, '--active-vertex-feedback-append', memory, results, session],
                               env={**os.environ, 'OPENGPU_NATIVE_HOST_TIMEOUT': str(timeout)},
                               start_new_session=True)
    try:
        first = None
        for index, (begin, draw, end) in enumerate(((0, 1, 4), (5, 7, 10))):
            wait_file(session / f'feedback-{end}.response', bridge, running, timeout)
            layout = regular(session / ('second-draw-inputs.json' if index else 'gl-vertex-inputs.json'))
            before = regular(results / 'record-1.before.memory') if index else memory
            after = regular(results / f'record-{index}.memory')
            commands = [regular(session / f'feedback-{phase}.request') for phase in range(begin, end + 1)]
            prefix = 'second' if index else 'original'
            code = [regular(session / f'{prefix}-{stage}.words') for stage in ('vs', 'fs')]
            for path in (before, after, layout, *commands, *code):
                identities.setdefault(path, digest(path))
            with SparseMemory(before) as initial, SparseMemory(after) as returned:
                verified = verify_vertex_feedback(initial, returned, strict_json(layout),
                    [path.read_bytes() for path in code], commands[0].read_bytes(),
                    commands[draw - begin].read_bytes(), separate, index)
                if index:
                    require(first == verified, 'restored capture replaced its VM, scope, program or allocations')
                    readback = bytearray(b'OGGLRB01')
                    for address, size in verified[-2:]:
                        readback.extend(struct.pack('<QQ', address, size))
                        readback.extend(returned.read(address, size))
                else:
                    first = verified
        check_inputs(identities)
        atomic(session / 'gl-vertex-readback.bin', readback)
        atomic(session / 'oracle-authorized.response', b'OGJBA001' + struct.pack('<I', 2))
        wait_cleanup(session / 'cleanup.json', bridge, running, timeout)
        cleanup_checked(strict_json(session / 'cleanup.json'), 2)
        require(running.wait(timeout=timeout) == 0, 'vertex feedback executor rejected cleanup')
        check_inputs(identities)
        atomic(session / 'final-authorized.response', b'OGJOK001' + struct.pack('<I', 2))
        require(bridge.wait(timeout=timeout) == 0, 'Mesa rejected vertex feedback query or cleanup')
    finally:
        stop_group(running)


def replay_vertex_feedback(build, directory, container, timeout, identities):
    from native_sample_owner_protocol import bridge_profile_bytes
    from owner_resource_contract import SAMPLE_JOINT_GEOMETRY_PROFILE
    from qualify_native_joint_geometry_live import observe_graphics_capabilities

    require(strict_json(regular(build / 'generation.json')).get('joint_sample_inputs') is True,
            'vertex feedback requires GSS6/GJP6')
    executor = regular(build / 'model/native_product_driver')
    probe = directory / 'feedback-sample-profile.json'
    subprocess.run([executor, '--probe-sample-profile', probe], check=True, timeout=timeout)
    profile = directory / 'feedback-profile.bin'
    packet = bridge_profile_bytes(strict_json(probe), owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE,
                                  joint_profile=strict_json(regular(build / 'profile.json')))
    for kind in ('fixed-depth-filtering', 'indexed-blend'):
        packet += observe_graphics_capabilities(build, directory, identities, kind=kind)
    atomic(profile, packet)
    identities[profile] = digest(profile)
    for mode in ('interleaved', 'separate'):
        check_inputs(identities)
        session, results = directory / f'{mode}-session', directory / f'{mode}-results'
        session.mkdir()
        command = container[:-1] + ['-v', f'{session}:/ipc:rw', container[-1],
            '/replay/build/native-gl-vertex', '--vertex-feedback-live', '/replay/feedback-profile.bin', '/ipc', mode]
        bridge = subprocess.Popen(command, start_new_session=True)
        try:
            exchange_vertex_feedback(session, results, executor, bridge, timeout, identities, mode == 'separate')
        finally:
            stop_group(bridge)
        print(f'GLES {mode} vertex capture, committed query, discard and observed cleanup: PASS')
