#!/usr/bin/env python3
"""Prepare an unchanged emitted-host texture subsystem for local simulation."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys

from joint_emitted_components import joint_components, joint_generation, ports, sha


def vendor_srams(repo):
    return {str(repo / f'depends/asap7_sram_0p0/generated/verilog/srambank_64x4x{width}_6t122.v'):
            sha(repo / f'depends/asap7_sram_0p0/generated/verilog/srambank_64x4x{width}_6t122.v')
            for width in (32, 64)}


def emit(output, repo):
    output, repo = Path(output).resolve(), Path(repo).resolve()
    assert not output.exists(), output
    names = subprocess.check_output(['git', 'ls-files', 'src/main', 'build.sbt', 'project'], cwd=repo, text=True).splitlines()
    sources = {n: sha(repo / n) for n in names if (repo / n).is_file()}
    head = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=repo, text=True).strip()
    dependency = repo / 'depends/asap7_sram_0p0'
    pin = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=dependency, text=True).strip()
    vendor = dependency / 'generated/verilog/srambank_64x4x32_6t122.v'
    vendor_sha = sha(vendor)
    vendors = vendor_srams(repo)
    output.mkdir(parents=True)
    rtl = output / 'rtl'
    command = ['sbt', '-J-Xmx10G', '-J-XX:ActiveProcessorCount=2', '-Dopengpu.productQualification=0',
               'runMain opengpu.elaboration.EmitPpaRtl mobile-native-four-engine-host ' + str(rtl)]
    with (output / 'emission.log').open('x') as log:
        actual = subprocess.run(command, cwd=repo, stdout=log, stderr=subprocess.STDOUT).returncode
    assert actual == 0, f'Actual host emission failed: {actual}; inspect emission.log'
    assert all(sha(repo / n) == digest for n, digest in sources.items()) and sha(vendor) == vendor_sha
    assert vendor_srams(repo) == vendors
    assert subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=repo, text=True).strip() == head
    result = dict(profile='mobile-native-four-engine-host', actual_exit=actual, head=head,
                  source_sha256=sources, dependency_pin=pin, vendor_SRAM_sha256=vendor_sha,
                  vendor_SRAMs_sha256=vendors,
                  rtl=str(rtl), rtl_sha256={str(p.relative_to(rtl)): sha(p) for p in rtl.rglob('*.sv')}, command=command)
    assert result['rtl_sha256']
    manifest = output / 'emission.json'
    manifest.write_text(json.dumps(result, indent=2) + '\n')
    print(manifest)


def prepare(provenance, output, repo):
    provenance, output, repo = Path(provenance).resolve(), Path(output).resolve(), Path(repo).resolve()
    data = json.loads(provenance.read_text())
    assert data['actual_exit'] == 0 and data['profile'] == 'mobile-native-four-engine-host'
    assert not output.exists(), output
    assert data['source_sha256'] and data['rtl_sha256']
    for name, digest in data['source_sha256'].items():
        assert not Path(name).is_absolute() and '..' not in Path(name).parts
        assert sha(repo / name) == digest, f'Emission source changed: {name}'
    pin = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=repo / 'depends/asap7_sram_0p0', text=True).strip()
    assert pin == data['dependency_pin']
    vendor = repo / 'depends/asap7_sram_0p0/generated/verilog/srambank_64x4x32_6t122.v'
    assert sha(vendor) == data['vendor_SRAM_sha256']
    vendors = vendor_srams(repo)
    assert vendors == data['vendor_SRAMs_sha256']
    rtl = Path(data['rtl'])
    assert all(sha(rtl / name) == digest for name, digest in data['rtl_sha256'].items())
    output.mkdir(parents=True)
    library = output / 'rtl'
    library.mkdir()
    roots = [('vertex', 'NativeShaderTextureUnit', 101, {}),
             ('fragment', 'NativeShaderTextureUnit_1', 101, {}),
             ('cluster', 'NativeRgba8TextureSharedPool', 104,
              {'srambank_64x4x32_6t122': 16, 'srambank_64x4x64_6t122': 12})]
    files, closures = {}, []
    for label, top, count, macros in roots:
        dest = output / (label + '-closure')
        subprocess.run([sys.executable, str(repo / 'scripts/extract_emitted_rtl.py'), str(rtl), top, str(dest)], check=True)
        manifest = json.loads((dest / 'manifest.json').read_text())
        assert len(manifest['files']) == count and manifest['external_macros'] == macros
        for name, digest in manifest['files'].items():
            assert data['rtl_sha256'][name] == digest and sha(dest / name) == digest
            if name in files:
                assert files[name] == digest, f'Conflicting emitted module: {name}'
            else:
                shutil.copy2(dest / name, library / name)
                files[name] = digest
        closures.append(dict(profile=label, top=top, definitions=count, real_SRAMs=macros,
                             source_sha256=manifest['files']))
    wrapper = output / 'NativeHostTextureProduction.sv'
    wiring, top_ports = wire(library, roots, (0, 1), 5)
    wrapper.write_text(wiring)
    assert ports(wrapper) == top_ports
    assert sha(vendor) == data['vendor_SRAM_sha256']
    assert vendor_srams(repo) == vendors
    result = dict(schema=2, top='NativeHostTextureProduction', provenance=str(provenance),
                  provenance_sha256=sha(provenance), source_sha256=data['source_sha256'], dependency_pin=pin,
                  rtl=str(library), rtl_sha256=files, components=closures, wrapper=str(wrapper),
                  wrapper_sha256=sha(wrapper), ports=[dict(name=n, direction=d, width=w) for n, (d, w) in top_ports.items()],
                  vendor=str(vendor), vendor_SRAM_sha256=sha(vendor), vendor_SRAMs_sha256=vendors,
                  configured_clients=5, real_SRAMs=28,
                  production_RTL_copied_byte_exact=True, no_DUT_ports_or_logic_modified=True,
                  scope='Production component RTL plus a named-wire test wrapper; monitors observe existing group handshakes/tags only.')
    (output / 'manifest.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(dict(prepared=True, components=[r['definitions'] for r in closures],
                          configured_clients=5, real_SRAMs=28, copied_files=len(files))))


def wire(library, roots, active, clients):
    endpoint = [ports(library / (top + '.sv')) for _, top, _, _ in roots[:-1]]
    pool_name = roots[-1][1]
    pool = ports(library / (pool_name + '.sv'))
    assert len(endpoint) == len(set(active)) == len(active)
    assert sorted({int(re.match(r'io_client_(\d+)_', n)[1]) for n in pool if re.match(r'io_client_(\d+)_', n)}) == list(range(clients))
    top_ports = {'clock': ('input', 1), 'reset': ('input', 1)}
    wires, instances, monitors = {}, [], []
    for client, ep in enumerate(endpoint):
        assert ep['io_uniforms_version'] == ('input', 2)
        assert ep['io_vectorIn_bits_issued_decode_warpId'] == ('input', 3)
        assert ep['io_vectorIn_bits_issued_vs1Data_15'] == ('input', 32)
        group = {n[len('io_grouped_'):]: v for n, v in ep.items() if n.startswith('io_grouped_')}
        prefix = f'io_client_{active[client]}_'
        target = {n[len(prefix):]: v for n, v in pool.items() if n.startswith(prefix)}
        assert set(group) == set(target)
        assert all(group[n][1] == target[n][1] and group[n][0] != target[n][0] for n in group)
        connections = []
        for name, (direction, width) in ep.items():
            if name in ('clock', 'reset'):
                signal = name
            elif name.startswith('io_grouped_'):
                signal = f'group{client}_' + name[len('io_grouped_'):]
                wires[signal] = width
            else:
                signal = f'n{client}_' + name
                top_ports[signal] = direction, width
            connections.append(f'    .{name}({signal})')
        instances.append(roots[client][1] + f' endpoint{client} (\n' + ',\n'.join(connections) + '\n  );')
        for kind, expression, width in [
            ('requestFire', f'group{client}_request_valid & group{client}_request_ready', 1),
            ('replyFire', f'group{client}_response_valid & group{client}_response_ready', 1),
            ('requestTag', f'group{client}_request_bits_tag', group['request_bits_tag'][1]),
            ('replyTag', f'group{client}_response_bits_tag', group['response_bits_tag'][1])]:
            name = f'monitor{client}_{kind}'
            top_ports[name] = 'output', width
            monitors.append(f'  assign {name} = {expression};')
    connections = []
    for name, (direction, width) in pool.items():
        client = re.match(r'io_client_(\d+)_(.*)', name)
        if name in ('clock', 'reset'):
            signal = name
        elif client and int(client[1]) in active:
            signal = f'group{active.index(int(client[1]))}_' + client[2]
        else:
            signal = 'pool_' + name
            top_ports[signal] = direction, width
        connections.append(f'    .{name}({signal})')
    instances.append(pool_name + ' pool (\n' + ',\n'.join(connections) + '\n  );')
    def declaration(direction, width, name):
        return f'  {direction} ' + (f'[{width-1}:0] ' if width > 1 else '') + name
    wiring = ('module NativeHostTextureProduction(\n' +
              ',\n'.join(declaration(d, w, n) for n, (d, w) in top_ports.items()) + '\n);\n' +
              '\n'.join(declaration('wire', w, n) + ';' for n, w in wires.items()) + '\n' +
              '\n'.join(instances + monitors) + '\nendmodule\n')
    return wiring, top_ports


def check_joint_route(rtl, hashes):
    """Trace the isoline TCS port bundle through the emitted host to pool slot 5."""
    from extract_emitted_rtl import code_only

    def connections(parent, child, instance, prefix):
        path = rtl / (parent + '.sv')
        assert sha(path) == hashes[path.name]
        code = code_only(path.read_text())
        matches = re.findall(rf'\b{child}\s+{instance}\s*\((.*?)\)\s*;', code, re.S)
        assert len(matches) == 1, (parent, child, instance)
        return dict(re.findall(rf'\.{prefix}(\w+)\s*\(\s*(\w+)\s*\)', matches[0]))

    group = 'io_textureGroups_client_0_'
    job = 'TessellationJointThreeDomainGeometryJobImage'
    pool = connections('GpuHostSystemAxi', 'NativeRgba8TexturePool', r'\w+', 'io_client_5_')
    assert pool == connections('GpuHostSystemAxi', job, 'jointGeometryTessellation', group)
    signals = {n.removeprefix('io_grouped_') for n in ports(rtl / 'NativeShaderTextureUnit_7.sv')
               if n.startswith('io_grouped_')}
    assert signals == pool.keys()
    parent, exported = job, group
    for child, instance, prefix in (
        ('TessellationSystemIsolineJointGeometryVertexImage', 'isoline', group),
        ('TessellationSystemIsolineVertexInputImage', 'image', group),
        ('TessellationSystemIsolineImagePipeline', 'image', group),
        ('TessellationSystemIsolineImageBinSource', 'source', group),
        ('TessellationSystemIsolineGeometryBinPass', 'source', group),
        ('TessellationSystemIsolineGeometryViewportPipeline', 'source', group),
        ('TessellationCuIsolineSystemClient', 'source', 'io_samplerGrouped_client_0_'),
        ('CheckedStageTextureCuService', 'sampler', 'io_grouped_client_0_'),
        ('NativeShaderTextureUnit_7', 'engines_0', 'io_grouped_'),
    ):
        actual = connections(parent, child, instance, prefix)
        assert actual == {s: exported + s for s in signals}, (parent, child)
        parent, exported = child, prefix


def prepare_joint(model, output, sram, *, verify=False):
    model, output, sram = Path(model).resolve(), Path(output).resolve(), Path(sram).resolve()
    provenance, rtl, vendor, hashes = joint_generation(model, sram)
    check_joint_route(rtl, hashes)
    roots = [('control', 'NativeShaderTextureUnit_7', 114, {}),
             ('cluster', 'NativeRgba8TexturePool', 106,
              {'srambank_64x4x32_6t122': 8, 'srambank_64x4x64_6t122': 6})]
    components, files = joint_components(rtl, hashes, roots)
    assert len(files) == 183
    wrapper = output / 'NativeHostTextureProduction.sv'
    wiring, top_ports = wire(rtl, roots, (5,), 14)
    if verify:
        assert wrapper.read_bytes() == wiring.encode(), 'joint wrapper wiring changed'
    else:
        output.mkdir(parents=True)
        wrapper.write_text(wiring)
    assert ports(wrapper) == top_ports
    result = dict(schema=3, top='NativeHostTextureProduction', provenance=str(provenance),
                  provenance_sha256=sha(provenance), rtl=str(rtl), rtl_sha256=files,
                  components=components, wrapper=str(wrapper), wrapper_sha256=sha(wrapper),
                  ports=[dict(name=n, direction=d, width=w) for n, (d, w) in top_ports.items()],
                  vendor=str(vendor), vendor_SRAM_sha256=sha(vendor), vendor_SRAMs_sha256={str(vendor): sha(vendor)},
                  sram_source=str(sram), configured_clients=14, real_SRAMs=14, no_DUT_ports_or_logic_modified=True)
    if verify:
        return result
    (output / 'manifest.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(dict(prepared=True, clients=14, active_slot=5, definitions=len(files), ports=len(top_ports))))


def main():
    if not __debug__:
        raise SystemExit('Python assertions required for production RTL validation')
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='mode', required=True)
    emitter = sub.add_parser('emit', help='Emit a current 640x480 production host with provenance')
    emitter.add_argument('output')
    preparer = sub.add_parser('prepare', help='Extract byte-exact components and add named test wiring')
    preparer.add_argument('provenance', help='Successful four-engine emission manifest with source and RTL hashes')
    preparer.add_argument('output')
    joint = sub.add_parser('joint', help='Use the original two-CU GSS6/GJP6 model RTL in place')
    joint.add_argument('model')
    joint.add_argument('output')
    joint.add_argument('--sram-source', type=Path, default=Path(__file__).resolve().parents[1] / 'depends/asap7_sram_0p0')
    check = sub.add_parser('check-joint', help='Reconstruct the checked route, wrapper and input inventory')
    check.add_argument('manifest', type=Path)
    args = parser.parse_args()
    repo = Path(__file__).resolve().parent.parent
    if args.mode == 'emit':
        emit(args.output, repo)
    elif args.mode == 'joint':
        prepare_joint(args.model, args.output, args.sram_source)
    elif args.mode == 'check-joint':
        manifest = json.loads(args.manifest.read_text())
        model = Path(manifest['provenance']).parents[1]
        assert manifest == prepare_joint(model, args.manifest.parent, manifest['sram_source'], verify=True)
    else:
        prepare(args.provenance, args.output, repo)


if __name__ == '__main__':
    main()
