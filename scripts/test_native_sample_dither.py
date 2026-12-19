#!/usr/bin/env python3
"""Modeled public GL draw admission and context teardown. No GPU execution."""
import argparse
from pathlib import Path
import subprocess
import tempfile

from native_joint_geometry_live_oracle import GeometryProfile, SAMPLE_INPUT_PROFILE
from owner_resource_contract import SAMPLE_CENTER_COVERAGE_WORDS, SAMPLE_JOINT_GEOMETRY_WORDS
from test_gallium_sample_graphics_bridge import profile


def fixture(joint, dither):
    words = SAMPLE_JOINT_GEOMETRY_WORDS if joint else SAMPLE_CENTER_COVERAGE_WORDS
    if dither:
        changes = {0x520: 0x47535307, 0x528: 7, 0x52c: 2047}
        words = [dict(row, value=changes.get(row['address'], row['value'])) for row in words]
    if not joint:
        return profile(words)
    graphics = tuple((row['address'], row['value']) for row in words)
    geometry = tuple((0x600 + i * 4, value) for i, value in enumerate(SAMPLE_INPUT_PROFILE))
    registers = ((0, 0x47550002), (0x60, 0x3fee80f9), (0x68, 0x160), (0x320, 1048576), (0x158, 0x02040810))
    return GeometryProfile(graphics + geometry, registers).packet()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('producer', type=Path, help='native-gl-vertex from test_native_five.py')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='gl-dither-') as directory:
        for joint in (False, True):
            for dither in (False, True):
                name = f'GSS{7 if dither else 6}-{"joint" if joint else "ordinary"}'
                path = Path(directory) / name
                path.write_bytes(fixture(joint, dither))
                for samples in (1, 2, 4):
                    for option in ('--multisample', '--multisample-dither'):
                        print(name, samples, option, flush=True)
                        subprocess.run([args.producer.resolve(strict=True), option, str(samples), path], check=True)
    print('Public GL dither and alpha coverage admission passed for 24 modeled draws.')


if __name__ == '__main__':
    main()
