#!/usr/bin/env python3
"""Copy a complete component from FIRRTL's unrolled, root-level split SV.

Characterized srambank_*_6t122 cells remain external. This intentionally rejects
parameterized/generate/array instances rather than guessing their hierarchy.
"""
import argparse
from collections import Counter
from functools import cache
import hashlib
import json
from pathlib import Path
import re
import shutil

IDENT = r'[A-Za-z_][A-Za-z0-9_$]*'
NAME = r'(?:\\[^\s]+|' + IDENT + r')'
MACRO = re.compile(r'srambank_[1-9]\d*x[1-9]\d*x[1-9]\d*_6t122\Z')
STATEMENT = r'(?m)(?:^[ \t]*|(?<=;)[ \t]*)'
INSTANCE = re.compile(STATEMENT + r'(' + IDENT + r')\s+(' + NAME + r')\s*\(')
TERMINATOR = re.compile(r'\s*;')
KEYWORDS = {'module', 'if', 'else', 'for', 'while', 'case', 'begin', 'end',
            'function', 'task', 'assert', 'assume', 'cover', 'return'}


def code_only(source):
    # Ignore strings as well as comments: assertion text can contain HDL-like
    # names. Preserve line boundaries for the statement recognizer.
    return re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"',
                  lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]), source, flags=re.S)


def children(code):
    if re.search(r'`include\b|\$readmem[hb]\b', code):
        raise ValueError('External HDL/data dependencies are unsupported')
    if re.search(r'\b(generate|genvar)\b', code) or re.search(STATEMENT + IDENT + r'\s*#\s*\(', code):
        raise ValueError('Parameterized or generated hierarchy is unsupported')
    if re.search(STATEMENT + r'\\[^\s]+\s+' + NAME + r'\s*\(', code):
        raise ValueError('Escaped module types are unsupported')
    if re.search(STATEMENT + IDENT + r'\s+' + NAME + r'\s*\[[^;]+\]\s*\(', code):
        raise ValueError('Array instances are unsupported')
    result = Counter()
    names = set()
    for match in INSTANCE.finditer(code):
        kind, name = match.groups()
        if kind in KEYWORDS:
            continue
        name = name.removeprefix('\\')
        if name in names:
            raise ValueError('Duplicate instance: ' + name)
        names.add(name)
        depth, cursor = 1, match.end()
        while depth and cursor < len(code):
            depth += (code[cursor] == '(') - (code[cursor] == ')')
            cursor += 1
        # Do not copy the remainder of a large generated module for every cell.
        if depth or TERMINATOR.match(code, cursor) is None:
            raise ValueError('Unsupported instance statement: ' + name)
        result[kind] += 1
    return result


def split_emission(directory):
    """Index split DUT files and standalone behavioral SRAMs, hashing both."""
    directory = Path(directory)
    modules, hashes, models = {}, {}, {}
    for path in sorted(directory.glob('*.sv')):
        raw = path.read_bytes()
        code = code_only(raw.decode())
        hashes[path.name] = hashlib.sha256(raw).hexdigest()
        definitions = re.findall(r'\bmodule\s+(' + IDENT + r')\s*([(#])', code)
        if any(MACRO.fullmatch(name) for name, _ in definitions):
            # The joint emission appends both SRAM models in one simulation
            # file. Reject mixed files and anything outside the definitions.
            pieces = re.split(r'\bendmodule\b', code)
            if len(pieces) != len(definitions) + 1 or pieces[-1].strip():
                raise ValueError('Malformed behavioral SRAM file: ' + str(path))
            for (name, kind), piece in zip(definitions, pieces):
                if (not MACRO.fullmatch(name) or kind != '(' or
                        len(re.findall(r'\bmodule\b', piece)) != 1 or
                        not re.match(r'\s*module\s+' + re.escape(name) + r'\s*\([^;]*\)\s*;', piece)):
                    raise ValueError('Expected only behavioral SRAM definitions: ' + str(path))
                if name in models:
                    raise ValueError('Duplicate behavioral SRAM: ' + name)
                models[name] = path.name
            continue
        if definitions != [(path.stem, '(')] or len(re.findall(r'\bendmodule\b', code)) != 1:
            raise ValueError('Expected one non-parameterized module matching filename: ' + str(path))
        modules[path.stem] = (path, children(code), hashes[path.name])
    return modules, hashes, models


def inventory(directory):
    """Controller extraction requires external macros and no simulation models."""
    modules, _, models = split_emission(directory)
    if models:
        raise ValueError('Physical SRAM cells must be external to this controller emission')
    return modules


def expanded_counts(modules, top):
    """Expand the complete reachable hierarchy, rejecting missing and recursive modules."""
    visiting = set()

    @cache
    def visit(name):
        result = Counter({name: 1})
        if MACRO.fullmatch(name):
            return result
        if name not in modules:
            raise ValueError('Missing DUT module: ' + name)
        if name in visiting:
            raise ValueError('Recursive hierarchy: ' + name)
        visiting.add(name)
        for child, count in modules[name][1].items():
            result.update({kind: amount * count for kind, amount in visit(child).items()})
        visiting.remove(name)
        return result

    return visit(top)


def extract(directory, top, output):
    directory, output = Path(directory), Path(output)
    modules = inventory(directory)
    counts = expanded_counts(modules, top)
    selected = set(counts) & modules.keys()
    files = {modules[name][0].name: modules[name][2]
             for name in sorted(selected)}
    output.mkdir(parents=True, exist_ok=False)
    for name in selected:
        path = modules[name][0]
        shutil.copy2(path, output / path.name)
        if hashlib.sha256((output / path.name).read_bytes()).hexdigest() != files[path.name]:
            raise ValueError('Copied RTL changed: ' + path.name)
    (output / 'filelist.f').write_text(''.join(name + '\n' for name in sorted(files)))
    manifest = dict(top=top, source=str(directory.resolve()), files=files,
        expanded_instances=dict(counts),
        external_macros={name: count for name, count in counts.items() if MACRO.fullmatch(name)},
        scope='Byte-exact complete reachable DUT closure; external characterized SRAM cells require their real libraries. No synthesis/timing claim.')
    (output / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('top')
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    result = extract(args.directory, args.top, args.output)
    print(json.dumps(dict(top=result['top'], copied_files=len(result['files']),
                          external_macros=result['external_macros'])))


if __name__ == '__main__':
    main()
