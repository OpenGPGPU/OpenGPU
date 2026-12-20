#!/usr/bin/env python3
"""Strict compute-only controller records. No CPU instruction execution."""
import json
import struct
from prepare_native_owner_flashsim import EXPECTED_WORDS
from owner_resource_contract import (COMPUTE_SCHEMA, COMPUTE_STAGE, COMPUTE_WORDS,
    FULL_COMPUTE_SCHEMA, FULL_COMPUTE_CONTRACTS, SAMPLE_JOINT_GEOMETRY_PROFILE,
    SAMPLE_JOINT_GEOMETRY_STAGE, SAMPLE_JOINT_GEOMETRY_WORDS,
    SAMPLE_JOINT_RESOURCE_PROFILE, SAMPLE_JOINT_RESOURCE_STAGE, SAMPLE_JOINT_RESOURCE_WORDS,
    SAMPLE_JOINT_BUFFER_PROFILE, SAMPLE_JOINT_BUFFER_STAGE, SAMPLE_JOINT_BUFFER_WORDS)

from compute_p12_counter_cases import COMBINED

SCHEMA = 'opengpu-compute-owner-profile-v1'
RECOVERY_CASE = 'image-atomic-buffer-r32f'
RECOVERY_BASES = (0x10000000, 0x20000000)
RECOVERY_COMMAND_SCHEMA = 'opengpu-compute-image-recovery-command-v1'
AUXILIARY = (0, 0x60, 0x68, 0x320, 0x158, 0x494, 0x43c, 0x3fc, 0x4bc, 0x460)
MAGICS = (0x47544d01, 0x47534d01, 0x47494d01, 0x47414d01, 0x47554d01)
CAPTURE_CONTRACTS = FULL_COMPUTE_CONTRACTS | {
    SAMPLE_JOINT_GEOMETRY_PROFILE: (SAMPLE_JOINT_GEOMETRY_STAGE, SAMPLE_JOINT_GEOMETRY_WORDS),
    SAMPLE_JOINT_BUFFER_PROFILE: (SAMPLE_JOINT_BUFFER_STAGE, SAMPLE_JOINT_BUFFER_WORDS),
    SAMPLE_JOINT_RESOURCE_PROFILE: (SAMPLE_JOINT_RESOURCE_STAGE, SAMPLE_JOINT_RESOURCE_WORDS),
}


def reset_case_supported(case, channel):
    return case in (RECOVERY_CASE, COMBINED) and channel in ('read', 'write')


def permission_case_supported(case, access):
    return (case == RECOVERY_CASE and access in ('read', 'write')) or (case == COMBINED and access == 'write')


def recovery_base_supported(case):
    return reset_case_supported(case, 'read')


def uint(value, bits=32):
    if type(value) is not int or value < 0 or value >= 1 << bits:
        raise ValueError('unsigned integer required')
    return value


def strict_json(path):
    def pairs(values):
        result = {}
        for key, value in values:
            if key in result:
                raise ValueError('duplicate JSON key')
            result[key] = value
        return result
    return json.loads(path.read_text(), object_pairs_hook=pairs,
                      parse_constant=lambda value: (_ for _ in ()).throw(ValueError(value)))


def required_flags(value, flags):
    if type(value) is not dict:
        raise ValueError('record must be an object')
    for key, expected in flags.items():
        if type(value.get(key)) is not type(expected) or value[key] != expected:
            raise ValueError('invalid ' + key)


def profile_bytes(profile):
    version = 1
    expected_words = EXPECTED_WORDS
    schema = profile.get('schema') if type(profile) is dict else None
    if schema == FULL_COMPUTE_SCHEMA:
        name = profile.get('ownerProfile')
        if type(name) is not str or name not in CAPTURE_CONTRACTS:
            raise ValueError('unknown complete geometry compute factory')
        stage, expected_words = CAPTURE_CONTRACTS[name]
        required_flags(profile, dict(ownerProfile=name, ownerResourceStage=stage,
                                     ownerResourceVersion=2, fullResourceQualification=False))
        version = 3
    elif schema == COMPUTE_SCHEMA:
        required_flags(profile, dict(ownerProfile=COMPUTE_STAGE, ownerResourceStage='compute',
                                     ownerResourceVersion=2, fullResourceQualification=False))
        version, expected_words = 2, COMPUTE_WORDS
    elif type(profile) is dict and any(key in profile for key in
            ('ownerProfile', 'ownerResourceStage', 'ownerResourceVersion', 'fullResourceQualification')):
        raise ValueError('frozen compute profile cannot carry resource factory labels')
    required_flags(profile, dict(schema={1: SCHEMA, 2: COMPUTE_SCHEMA, 3: FULL_COMPUTE_SCHEMA}[version], resetCount=1,
        sourceQualificationRequired=True, gpuExecution=False,
        clockQualified=False, fpsQualified=False))
    words, registers = profile.get('words'), profile.get('registers')
    if type(words) is not list or len(words) != len(expected_words) or type(registers) is not list or len(registers) != 10:
        raise ValueError('complete exact compute resource profile and ten actual auxiliary reads required')
    for actual, expected in zip(words, expected_words):
        if type(actual) is not dict or set(actual) != {'address', 'value'}:
            raise ValueError('malformed discovery word')
        if uint(actual['address']) != expected['address'] or uint(actual['value']) != expected['value']:
            raise ValueError('mismatched complete owner factory')
    values = []
    for item, address in zip(registers, AUXILIARY):
        if type(item) is not dict or set(item) != {'address', 'value'} or uint(item['address']) != address:
            raise ValueError('missing, reordered or duplicate auxiliary register')
        values.append(uint(item['value']))
    device, caps, pointer, quota, shader = values[:5]
    # Use the generated ABI; never infer transport capability from a CPU mode.
    from pathlib import Path
    import re
    abi = (Path(__file__).resolve().parents[1] / 'driver/gpu_abi.h').read_text()
    names = ('UNIFIED_COMMANDS', 'PROTECTED_VM_STATE', 'COMPUTE_SCALAR_FPU', 'SHADER_CONFIG_INFO', 'NATIVE_PIXEL_FORMATS')
    required_caps = 0
    for name in names:
        match = re.search(r'^#define GPU_CAP_' + name + r'\s+\(1u << (\d+)\)', abi, re.M)
        if not match:
            raise ValueError('unsupported capability ABI expression')
        required_caps |= 1 << int(match.group(1))
    batch_shift = re.search(r'^#define GPU_CAP_FRAGMENT_BATCH_SHIFT\s+(\d+)u', abi, re.M)
    if not batch_shift:
        raise ValueError('unsupported fragment batch ABI expression')
    fragment_batch = (caps >> int(batch_shift.group(1))) & 255
    banks = shader >> 16 & 255
    if (device & 0xffff0000 != 0x47550000 or device & 0xffff < 2 or
            caps & required_caps != required_caps or pointer != 0x160 or quota != 1048576 or
            shader & 255 != 16 or shader >> 8 & 255 != 8 or banks < 2 or banks & 1 or shader >> 24 != 2 or
            fragment_batch != (shader & 255) * (shader >> 8 & 255) or
            tuple(values[5:]) != MAGICS):
        raise ValueError('incoherent actual compute discovery')
    output = bytearray({1: b'OGCP0001', 2: b'OGCP0002', 3: b'OGCP0003'}[version] + struct.pack('<I', len(expected_words)))
    for item in words:
        output.extend(struct.pack('<II', item['address'], item['value']))
    output.extend(struct.pack('<I', 10))
    for item in registers:
        output.extend(struct.pack('<II', item['address'], item['value']))
    return bytes(output)


def held_payload(value):
    required_flags(value, dict(schema='opengpu-compute-owner-held-v1', phase='held', record=0,
        sourceQualificationRequired=True, heldCompletionDrained=True, readOnlyGuards=True,
        independentBytesRequired=True, resetCount=1, clockQualified=False, fpsQualified=False))
    command = uint(value.get('commandId'))
    completion, processed = uint(value.get('completion')), uint(value.get('processedBytes'), 64)
    legacy, status, irq = (uint(value.get(key)) for key in ('heldLegacyStatus', 'heldStatus', 'heldIrq'))
    if not 0 < command < 256 or completion != 0x8000 | command or processed or legacy or not status & 2 or status & (4 | 8 | 16):
        raise ValueError('wrong compute completion or identity')
    if type(value.get('heldIrqAsserted')) is not bool or not value['heldIrqAsserted'] or irq != 3:
        raise ValueError('held completion IRQ required')
    if 'gnx' in value or 'retiredStatus' in value or 'retiredIrq' in value:
        raise ValueError('native or premature retired observation in compute held phase')
    return struct.pack('<IIQIIII', command, completion, processed, legacy, status, irq, 1)


def held_bytes(value):
    return b'OGCMH001' + held_payload(value)


def failed_held_payload(value):
    """A distinct opcode-0 execution-failed observation; never a success."""
    required_flags(value, dict(schema='opengpu-compute-owner-failed-held-v1', phase='held', record=0,
        sourceQualificationRequired=True, heldCompletionDrained=True, readOnlyGuards=True,
        independentBytesRequired=True, resetCount=1, clockQualified=False, fpsQualified=False))
    command=uint(value.get('commandId'))
    completion,processed=uint(value.get('completion')),uint(value.get('processedBytes'),64)
    legacy,status,irq=(uint(value.get(key)) for key in ('heldLegacyStatus','heldStatus','heldIrq'))
    # GPU_UCMD_KERNEL_EXECUTION_FAILED=1, opcode zero, success bit clear.
    if not 0<command<256 or completion!=(1<<11)|command or processed or legacy or not status&2 or status&(4|8|16):
        raise ValueError('wrong failed compute completion or identity')
    if value.get('heldIrqAsserted') is not True or irq!=3:
        raise ValueError('failed held completion IRQ required')
    if 'gnx' in value or 'retiredStatus' in value or 'retiredIrq' in value:
        raise ValueError('native or premature retired observation in failed held phase')
    return struct.pack('<IIQIIII',command,completion,processed,legacy,status,irq,1)


def failed_held_bytes(value):
    return b'OGCFH001'+failed_held_payload(value)


def failed_retired_bytes(value,held):
    required_flags(value,dict(schema='opengpu-compute-owner-failed-retired-v1',phase='retired',record=0,
        sourceQualificationRequired=True,externalDrained=True,independentBytesRequired=True,
        resetCount=1,clockQualified=False,fpsQualified=False))
    payload=failed_held_payload(held)
    for key in ('commandId','completion','processedBytes','heldLegacyStatus','heldStatus','heldIrq','heldIrqAsserted'):
        if type(value.get(key)) is not type(held.get(key)) or value[key]!=held[key]:
            raise ValueError('failed retirement changed the held receipt')
    status,irq=uint(value.get('retiredStatus')),uint(value.get('retiredIrq'))
    if status!=1 or irq!=1 or value.get('retiredIrqAsserted') is not False:
        raise ValueError('failed compute retirement must be drained and idle')
    return b'OGCFR001'+payload+struct.pack('<IIII',status,irq,0,1)


def retired_bytes(value, held):
    required_flags(value, dict(schema='opengpu-compute-owner-retired-v1', phase='retired', record=0,
        sourceQualificationRequired=True, externalDrained=True, independentBytesRequired=True,
        resetCount=1, clockQualified=False, fpsQualified=False))
    for key in ('commandId', 'completion', 'processedBytes', 'heldLegacyStatus', 'heldStatus',
                'heldIrq', 'heldIrqAsserted'):
        if type(value.get(key)) is not type(held.get(key)) or value[key] != held[key]:
            raise ValueError('retired observation changed the held receipt')
    status, irq = uint(value.get('retiredStatus')), uint(value.get('retiredIrq'))
    if status & (2 | 8 | 32) or not status & 1 or irq != 1 or value.get('retiredIrqAsserted') is not False:
        raise ValueError('compute retirement must be drained and idle')
    return b'OGCMR001' + held_payload(held) + struct.pack('<IIII', status, irq, 0, 1)


def cleanup_authorization():
    # Distinct from execution/retirement receipts. The controller writes it
    # only after independent output/source/guard oracles all pass.
    return b'OGCMBA01' + struct.pack('<I', 1)


def checked_cleanup(value, *, records=1):
    required_flags(value, dict(phase='cleanup', ownerCleanupObserved=True, contextCleanupObserved=True,
        records=records, resetCount=1, ramReplaced=False, imagesPreserved=True,
        externalDrained=True, sourceQualificationRequired=True,
        clockQualified=False, fpsQualified=False))
    for key in ('batches', 'pteClears', 'shootdowns'):
        if uint(value.get(key)) == 0:
            raise ValueError('empty cleanup ' + key)
