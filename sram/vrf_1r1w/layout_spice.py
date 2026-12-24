"""Finger expansion for the supported SPICE primitives in the VRF layout."""
from vrf_array import array, cells


def subcircuit(name):
    body = cells().split(f'.subckt {name} ')[1].split(f'.ends {name}')[0]
    header, *lines = [line.split() for line in body.splitlines() if line.strip()]
    return header, lines


def cell_devices():
    _, lines = subcircuit('vrf8t')
    for line in lines:
        _, d, g, s, bulk, model, length, fins = line
        if length != 'l=21n' or bulk != ('vdd' if model == 'pmos_sram' else 'vss'):
            raise ValueError('Unexpected device contract')
        yield model, int(fins.split('=')[1]), g, sorted([s, d])


def expand(parts, pins, fingers=1, parameter=0):
    _, d, g, s, bulk, model, length, count = parts
    if (length != 'l=21n' or model not in ('pmos_rvt', 'nmos_rvt')
            or bulk != ('vp' if model == 'pmos_rvt' else 'vn')):
        raise ValueError('Unexpected peripheral device')
    if count.startswith('nfin=') and count[5:].isdigit():
        fins = int(count[5:])
    else:
        fins = {'nfin={f}': parameter, 'nfin={2*f}': 2 * parameter}[count]
    if not fins or fins % fingers:
        raise ValueError('Invalid finger count')
    for _ in range(fingers):
        yield model, fins // fingers, pins[g], *sorted((pins[s], pins[d]))


def column_devices():
    """Expand the column subcircuit into the fingers used on its two edges."""
    header, instances = subcircuit('column')
    signals = 'din dinb we eval wbl wblb rbl sense vdd vss'.split()
    ports = dict(zip(header, signals, strict=True))
    read_fingers = {'Npre': 2, 'Nsp': 3, 'Nsn': 1}
    for device in instances:
        if device[0] in read_fingers:
            for spec in expand(device, ports, read_fingers[device[0]]):
                yield -1, *spec
            continue
        name, *nodes = device
        override = int(nodes.pop()[2:]) if nodes[-1].startswith('f=') else None
        kind = nodes.pop()
        if kind != 'nand2':
            raise ValueError(f'Unexpected column element {kind}')
        inputs, transistors = subcircuit(kind)
        pins = dict(zip(inputs[:-2], (ports[n] for n in nodes), strict=True))
        if pins['vp'] != 'vdd' or pins['vn'] != 'vss':
            raise ValueError('Wrong column supplies')
        pins['mid'] = name + '_mid'
        parameter = int(inputs[-1][2:]) if override is None else override
        for transistor in transistors:
            for spec in expand(transistor, pins, 2, parameter):
                yield -2, *spec


def word_devices(size):
    """Read the generated first bank so the test includes port and address mapping."""
    header, parts = subcircuit('word')
    inverter, devices = subcircuit('inv')
    instances = {line.split()[0]: line.split()[1:] for line in array(slice_view=True)
                 if ' word drive=' in line}
    for port in 'rw':
        for row in range(size):
            wl = f'{port}0_wl{row}'
            *nodes, kind, drive = instances['X' + wl]
            codes = [f'{port}p{pair}_{row >> (2 * pair) & 3}' for pair in range(3)]
            if kind != 'word' or nodes != [*codes, port + '0_pulse', wl, 'vctrl', 'vss']:
                raise ValueError(f'Unexpected wordline connections on {wl}')
            nets = {f'{port}p{p}_{i}': ('pre', port, 4 * p + i) for p in range(3) for i in range(4)}
            nets.update({port + '0_pulse': ('pulse', port), wl: (port + 'wl', row),
                         'vctrl': ('vctrl', port), 'vss': ('vss',)})
            pins = dict(zip(header[:-2], (nets[n] for n in nodes), strict=True))
            for inner in ('s0', 's1', 's2', 'y'):
                pins[inner] = (inner, port, row)
            for part in parts:
                if part[0] == 'Xout':
                    if part[-2:] != ['inv', 'f={drive}'] or part[3:5] != ['vp', 'vn']:
                        raise ValueError('Unexpected word driver inverter')
                    inv = dict(zip(inverter[:-2], (pins[n] for n in part[1:5]), strict=True))
                    for transistor in devices:
                        for spec in expand(transistor, inv, 4, int(drive.removeprefix('drive='))):
                            yield port, row, *spec
                else:
                    for spec in expand(part, pins):
                        yield port, row, *spec
