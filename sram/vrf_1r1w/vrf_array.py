"""Generate the 256 x 64 VRF transistor array and its single-column test view."""
from pathlib import Path


ROWS = 64
BANKS = 4
BITS = 64
# Limit the overlap of the master and slave gates on the falling edge.
CLOCK_DRIVER = 'Xclkb clk clkb vctrl vss inv f=128'
# The late SAMPLE input switches the series device nearest the NAND output.
CAPTURE_GATE = 'Xcap sample req cap vctrl vss and2 f=32 front=8'
CAPTURE_INVERTER = 'Xcapb cap capb vctrl vss inv f=18'


def ports(width):
    return (['clk', 're', 'we'] +
            [f'{op}a{i}' for op in 'rw' for i in range(8)] +
            [f'{op}{i}' for op in ('din', 'dout') for i in range(width)] +
            ['vcore', 'vctrl', 'vss'])


def phases(*, reference=False):
    # Early and late taps lengthen the bitline window and shorten the wordline
    # pulse. The falling clock opens capture before the delayed clock closes it.
    yield 'Xt1 re we clk clkb t1 vctrl vss phase_start'
    for i in range(2, 54):
        if reference:
            yield f'Xt{i} t{i-1} t{i} vctrl vss inv f=3'
        else:
            # Keep the strong bitline driver at 13. One extra fin on
            # each stage 29 device loads tap 28 and delays wordline release.
            fins = 5 if i == 13 else 4 if i in (28, 29, 34, 46, 53) else 3
            yield f'Xt{i} t{i-1} t{i} vctrl vss delay_inv f={fins}'
    yield 'Xwin t13 t53 window vctrl vss nand2 f=6'
    if reference:
        # Original RVT generator for the isolated idle-current comparison.
        yield 'Xfire t32 t46 fire vctrl vss and2 f=40 front=5'
        yield 'Xsample t5 t36 sample vctrl vss and2 f=8 front=3'
    else:
        # Tap 46 starts discharge. Tap 28 drops the wordline before
        # precharge. Start capture directly from the gated falling edge.
        yield 'Xfire t28 t46 fire vctrl vss and2 f=40 front=5'
        yield 'Xsample t1 t34 sample vctrl vss and2 f=8 front=3'


def predecode(port):
    # Decode pairs before the edge, then capture the active-low one-hot codes.
    for bit in range(8):
        yield f'X{port}inv{bit} {port}a{bit} {port}a{bit}b vctrl vss inv f=3'
    for pair in range(4):
        for choice in range(4):
            a, b = (f'{port}a{2 * pair + j}' + ('' if choice & (1 << j) else 'b') for j in range(2))
            line = f'{port}p{pair}_{choice}'
            yield f'X{line}decode {a} {b} {line}d vctrl vss nand2'
            yield f'X{line}ff {line}d clk clkb {line}q vctrl vss posedge'
            if pair == 3:
                yield f'X{line} {line}q {line} vctrl vss inv f=5'
            else:
                yield f'X{line}a {line}q {line}a vctrl vss inv f=6'
                yield f'X{line}b {line}a {line}b vctrl vss inv f=16'
                yield f'X{line} {line}b {line} vctrl vss inv f=48'
    yield f'X{port}en {port}e clk clkb {port}eq vctrl vss posedge'
    yield f'X{port}win {port}eq window {port}win vctrl vss and2 f=10 front=4'


def bank_pulse(bank, port):
    name = f'{port}{bank}_'
    gate = 'read_pulse' if port == 'r' else 'write_pulse'
    return f'X{name}pulse {name}sel fire {name}pulse vctrl vss {gate}'


def bank_lines(bank, port, drive):
    # Both ports decode independently, including the upper two bank bits.
    name = f'{port}{bank}_'
    yield f'X{name}sel {port}win {port}p3_{bank} {name}sel vctrl vss and2 f=40 front=8'
    yield bank_pulse(bank, port)
    for row in range(ROWS):
        inputs = ' '.join(f'{port}p{pair}_{(row >> (2 * pair)) & 3}' for pair in range(3))
        wl = f'{name}wl{row}'
        yield f'X{wl} {inputs} {name}pulse {wl} vctrl vss word drive={drive}'


def column(bank, bit):
    tag = f'{bank}_{bit}'
    lines = f'wbl{tag} wblb{tag} rbl{tag}'
    yield (f'Xcol{tag} d{bit} d{bit}b w{bank}_sel r{bank}_sel {lines} '
           f'sense{tag} vcore vss column')
    for row in range(ROWS):
        suffix = f'{tag}_{row}'
        yield (f'Xbit{suffix} q{suffix} qb{suffix} {lines} w{bank}_wl{row} '
               f'r{bank}_wl{row} vcore vss vrf8t')


def cells():
    return Path(__file__).with_name('cells.sp').read_text().rstrip()


def data_register(bit):
    # Both polarities drive the write NANDs in all four banks.
    yield f'Xdata{bit} din{bit} clk clkb d{bit} vctrl vss posedge f=5'
    yield f'Xdinb{bit} d{bit} d{bit}b vctrl vss dinb_inv'


def array(*, slice_view=False):
    yield from array_view(1 if slice_view else BITS)


def replicated_cells():
    # ngspice's OSDI device accepts m. Propagate the number of identical
    # columns through every nested gate, leaving shared logic at one copy.
    for line in cells().splitlines():
        if line.startswith('.subckt '):
            line += ('' if 'params:' in line else ' params:') + ' copies=1'
        elif line.startswith('X'):
            line += ' copies={copies}'
        elif line.startswith('N'):
            line += ' m={copies}'
        elif line and not line.startswith(('*', '.ends ')):
            raise ValueError(f'Unsupported replicated cell element {line}')
        yield line


def array_view(width, *, copies=1):
    """Represent identical bit slices by parallel devices on private nets."""
    if width < 1 or copies < 1 or width * copies > BITS:
        raise ValueError('Invalid column count')
    replica = f' copies={copies}' if copies > 1 else ''
    yield '\n'.join(replicated_cells()) if replica else cells()
    yield '.subckt vrf256x64 ' + ' '.join(ports(width))
    yield from phases()
    yield CLOCK_DRIVER
    yield CAPTURE_GATE
    yield CAPTURE_INVERTER
    for port in 'rw':
        yield from predecode(port)
    for bit in range(width):
        for line in data_register(bit):
            yield line + replica
        sense = ' '.join(f'sense{bank}_{bit}' for bank in range(BANKS))
        yield f'Xout{bit} {sense} cap capb dout{bit} vcore vss collect{replica}'
    for bank in range(BANKS):
        yield from bank_lines(bank, 'r', 12)
        yield from bank_lines(bank, 'w', 20)
        for bit in range(width):
            for line in column(bank, bit):
                yield line + replica
    yield '.ends vrf256x64'


if __name__ == '__main__':
    print('\n'.join(array()))
