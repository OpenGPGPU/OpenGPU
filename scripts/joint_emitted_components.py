"""Read byte-exact component hierarchies from an assertion-enabled GSS6/GJP6 emission."""
import hashlib
import json
from pathlib import Path
import re


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def ports(path, *, expand_bits=False):
    """Read module ports as (direction, width) or per-bit SDC names and directions."""
    source = Path(path).read_text()
    code = re.sub(r'//[^\n]*|/\*.*?\*/', '', source, flags=re.S)
    # Assertion-enabled joint emissions also have macros before the module.
    start = re.search(r'\bmodule\s+\w+\s*\(', code).end()
    header = code[start:code.index(');', start)]
    result = {}
    names = set()
    direction, width, indices = None, 1, None
    for item in header.split(','):
        item = item.strip()
        match = re.fullmatch(r'(input|output)\s*(?:\[(\d+):(\d+)\])?\s*(\w+)', item)
        if match:
            direction = match[1]
            width = int(match[2]) - int(match[3]) + 1 if match[2] else 1
            indices = range(int(match[3]), int(match[2]) + 1) if match[2] else None
            name = match[4]
        else:
            assert re.fullmatch(r'\w+', item), f'Unsupported port declaration: {item}'
            name = item
        assert direction and width > 0 and name not in names
        names.add(name)
        if not expand_bits:
            result[name] = (direction, width)
        elif indices is None:
            result[name] = direction
        else:
            result.update((f'{name}[{i}]', direction) for i in indices)
    return result


def joint_generation(model, sram):
    from prepare_joint_geometry_verilator import GENERATION, TOP, check_source, sram_models

    if not __debug__:
        raise SystemExit('Python assertions required for production RTL validation')
    provenance = model / 'verilator/generation.json'
    data = json.loads(provenance.read_text())
    assert data['schema'] == GENERATION and data['top'] == TOP
    assert data['sample_transport'] and data['joint_sample_inputs'] and data['advanced_blend'] and not data['ordered_dither']
    check_source(data['head'])
    rtl = model / 'rtl'
    assert rtl == Path(data['rtl'])
    vendor = rtl / 'NativeFourEngineSramModels.sv'
    assert vendor.read_bytes() == sram_models(sram, data['head'])
    assert sha(vendor) == data['rtl_sha256'][vendor.name]
    return provenance, rtl, vendor, data['rtl_sha256']


def joint_components(rtl, hashes, roots):
    """Read only reachable modules and check their physical SRAM instance counts."""
    from extract_emitted_rtl import MACRO, children, code_only, expanded_counts

    modules = {}

    def load(name):
        if name in modules or MACRO.fullmatch(name):
            return
        path = rtl / (name + '.sv')
        raw = path.read_bytes()
        code = code_only(raw.decode())
        digest = hashlib.sha256(raw).hexdigest()
        assert hashes[path.name] == digest
        assert re.findall(r'\bmodule\s+(\w+)\s*\(', code) == [name]
        assert len(re.findall(r'\bendmodule\b', code)) == 1
        modules[name] = path, children(code), digest
        for child in modules[name][1]:
            load(child)

    components = []
    for label, top, count, macros in roots:
        load(top)
        instances = expanded_counts(modules, top)
        assert {n: v for n, v in instances.items() if MACRO.fullmatch(n)} == macros
        assert len(set(instances) - set(macros)) == count
        components.append(dict(profile=label, top=top, definitions=count, real_SRAMs=macros))
    return components, {path.name: digest for path, _, digest in modules.values()}
