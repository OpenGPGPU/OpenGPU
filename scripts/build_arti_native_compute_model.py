#!/usr/bin/env python3
"""Explicit, isolated two-native-CU Linux resource qualification model.

--plan only prints immutable argv; --run additionally requires the qualification
environment flag. Never rebuild QEMU/Linux or overwrite a shared model/DTB.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
from arti_flashsim import check_environment, require_flashsim
from build_arti_compute_flashsim import build_environment, check_bridge
from set_arti_guest_extent import patch_extent

ROOT = Path(__file__).resolve().parents[1]
SRAM_FILES = ('srambank_64x4x32_6t122.v', 'srambank_64x4x64_6t122.v')
SRAM_COMMIT = '9f5af0939e8dd3cc1a9693a50b23441691dd7d25'


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def commands(args):
    out = args.output
    rtl, model = out / 'rtl', out / 'model'
    result = {
        'emit': ['sbt', '-J-Xmx3G', '-J-XX:ActiveProcessorCount=2', '-J-XX:+ExitOnOutOfMemoryError',
                 'set Test / sources := (Test / sources).value.filter(_.getName == "EmitNativeLinuxResourceGuest.scala")',
                 f'Test/runMain opengpu.system.EmitNativeLinuxResourceGuest {rtl}'],
        'generate_wrapper': [sys.executable, '-m', 'arti.cli', 'generate', str(out / 'arti.yaml'),
                             '--output', str(out / 'generated')],
        'generate_model': [sys.executable, '-B', '-m', 'flashsim', 'arti-model', str(rtl/'GpuHostSystemAxi.sv'),
                           '--frontend', 'circt', '--assertions', '--top', 'GpuHostSystemAxi', '-o', str(model)],
        'compile_model': ['bash', str(model / 'build_embedded.sh')],
        'link_qemu': [sys.executable, str(ROOT / 'scripts/link_arti_model.py'),
                      str(model / 'libarti_rtl_model.a'), str(out / 'qemu-system-aarch64'),
                      '--qemu-build', str(args.qemu_build)],
        'dump_dtb': [str(out / 'qemu-system-aarch64'), '-machine', f'virt,dumpdtb={out / "original.dtb"}',
                     '-accel', 'tcg', '-cpu', 'cortex-a53', '-m', f'{args.ram_mib}M', '-L', str(args.firmware),
                     '-display', 'none', '-monitor', 'none', '-serial', 'none'],
        'match_extent': [sys.executable, str(ROOT / 'scripts/set_arti_guest_extent.py'),
                         str(out / 'original.dtb'), str(out / 'guest.dtb'),
                         '--width', '16', '--height', '16', '--stride', '64', '--dtc', str(args.dtc)],
    }
    return result


def arti_config(sources):
    # ARTI's bootstrap parser consumes this documented YAML subset, not JSON.
    # It parses the top module from the first source file.
    top = [p for p in sources if p.name == 'GpuHostSystemAxi.sv']
    if len(top) != 1:
        raise ValueError('expected one actual GpuHostSystemAxi source')
    sources = top + [p for p in sources if p != top[0]]
    if any(any(c in str(p) for c in ',\n\r\"') for p in sources):
        raise ValueError('source path is outside the supported YAML subset')
    return ('rtl:\n  top_module: GpuHostSystemAxi\n  source_files: [' +
            ', '.join('"'+str(p)+'"' for p in sources) + ']\n'
            'bridge:\n  mode: qemu-embedded\n  base_address: 0xb000000\n  data_width: 32\n'
            'advanced:\n  timeout_cycles: 1000\ndisplay:\n  enabled: false\n')


def observed_wrapper(source):
    """Observe actual pins/MMIO; keep all resource/memory responses unchanged."""
    init = 'extern "C" void arti_rtl_model_init(void)'
    edge = '    g_rtl->io_s_axi_aclk = 1;\n    g_rtl->eval();'
    pre_edge = '    g_rtl->io_s_axi_aclk = 0;\n    g_rtl->eval();'
    tick = 'static void tick(void)'
    for needle in (init, edge, pre_edge, tick, '#include <cstring>'):
        if source.count(needle) != 1:
            raise ValueError('ARTI wrapper observer insertion point changed: ' + needle)
    source = source.replace('#include <cstring>', '#include <cstring>\n#include <cstdlib>')
    source = source.replace(tick, 'static void native_memory_observer_init();\n'
                            'static void native_memory_observer_edge();\n'
                            'static unsigned g_native_peak_cus;\nstatic bool g_native_profile;\n' + tick)
    source = source.replace(pre_edge, pre_edge + '\n    if (g_rtl->io_s_axi_aresetn) native_memory_observer_edge();')
    source = source.replace(edge, edge + '\n    if (g_rtl->io_performance_activeComputeUnits > g_native_peak_cus)\n'
                            '        g_native_peak_cus = g_rtl->io_performance_activeComputeUnits;')
    source = source.replace(init, 'extern "C" void arti_native_resource_inner_init(void)')
    source += r'''
static void native_resource_summary() {
    const char *required = std::getenv("ARTI_NATIVE_REQUIRE_TWO_CUS");
    if (!required || std::strcmp(required,"1")) return;
    bool ok = g_native_profile && g_native_peak_cus == 2;
    std::fprintf(stderr,"ARTI_NATIVE_COMPUTE_OBSERVER actualProfile=%s peakActiveCUs=%u status=%s\n",
                 g_native_profile?"true":"false",g_native_peak_cus,ok?"PASS":"FAIL");
    std::fflush(stderr);
    if (!ok) std::_Exit(1);
}
extern "C" void arti_rtl_model_init(void) {
    native_memory_observer_init();
    arti_native_resource_inner_init();
    const unsigned registers[]={0x360,0x36c,0x370,0x374,0x378,0x37c,0x384,0x394};
    const uint64_t expected[]={0x47435201,2,16,8,128,128,16384,32};
    g_native_profile=true;
    for(unsigned i=0;i<sizeof(registers)/sizeof(registers[0]);i++) {
        uint64_t data=0;
        int status=arti_rtl_model_read(registers[i],&data,4);
        std::fprintf(stderr,"ARTI_NATIVE_GCR1 offset=0x%x actual=0x%llx status=%d\n",
                     registers[i],(unsigned long long)data,status);
        g_native_profile &= status==0 && data==expected[i];
    }
    uint64_t flags=0;
    g_native_profile &= arti_rtl_model_read(0x368,&flags,4)==0 && (flags&0x7f0)==0x7f0;
    std::fprintf(stderr,"ARTI_NATIVE_GCR1 flags=0x%llx fullServices=%s\n",
                 (unsigned long long)flags,g_native_profile?"true":"false");
    std::atexit(native_resource_summary);
}
'''
    return source + (ROOT / 'scripts/qualification/guest_memory_observer_adapter.inc').read_text()


def check_guest_memory(decoded, ram_mib=2048):
    if ram_mib not in (2048, 3072):
        raise ValueError('explicit guest RAM must be 2048 or 3072 MiB')
    if len(re.findall(r'(?m)^\tmemory(?:@[0-9a-f]+)?\s*\{', decoded)) != 1:
        raise ValueError('expected exactly one root RAM node')
    nodes = re.findall(r'(?ms)^\tmemory@40000000\s*\{(.*?)^\t\};', decoded)
    if len(nodes) != 1:
        raise ValueError('expected one QEMU virt memory node at0x40000000')
    reg = re.findall(r'\breg\s*=\s*<([^>]+)>;', nodes[0])
    cells = [int(c, 0) for c in reg[0].split()] if len(reg) == 1 else []
    ram_bytes = ram_mib * 1024 * 1024
    if cells != [0, 0x40000000, 0, ram_bytes]:
        raise ValueError(f'guest DTB must describe exactly {ram_mib} MiB RAM below4 GiB')
    # These are proposed boot arguments; only the boot log proves reservation.
    cma_mib, cma_base = (768, 0x60000000) if ram_mib == 2048 else (1536, 0x80000000)
    return {'ram_base': 0x40000000, 'ram_bytes': ram_bytes,
            'cma_base': cma_base, 'cma_bytes': cma_mib * 1024 * 1024}


def check_guest_dtb(decoded, ram_mib=2048):
    memory = check_guest_memory(decoded, ram_mib)
    patched, _ = patch_extent(decoded, 16, 16, 64)
    if patched != decoded:
        raise ValueError('guest GPU metadata must match the 16x16 model')
    return memory


def prepare_observer(wrapper, model):
    check_bridge(wrapper / 'arti_rtl_model.h', model / 'arti_rtl_model.h')
    # Use the generator's address/data handshake points observed by the
    # memory proof, with the native FlashSim adapter in place of a runtime.
    for name in ('VGpuHostSystemAxi.h', 'verilated.h'):
        shutil.copyfile(ROOT / 'scripts/flashsim_native' / name, model / name)
    shutil.copyfile(ROOT / 'scripts/qualification/guest_memory_observer.h', model / 'guest_memory_observer.h')
    source = observed_wrapper((wrapper / 'arti_rtl_model.cpp').read_text())
    flags = ('#define OPENGPU_FLASHSIM_ARTI 1\n#define OPENGPU_FLASHSIM_ARTI_OBSERVER 1\n'
             '#define ARTI_MODEL_IDLE_GRACE 64\n')
    (model / 'arti_rtl_model.cpp').write_text(flags + source)


def build(args):
    check_environment()
    if os.environ.get('OPENGPU_NATIVE_LINUX_RESOURCE_QUALIFICATION') != '1':
        raise ValueError('--run requires OPENGPU_NATIVE_LINUX_RESOURCE_QUALIFICATION=1')
    if args.output.exists():
        raise FileExistsError('choose a fresh output directory')
    sram_head = subprocess.check_output(['git', '-C', str(args.sram), 'rev-parse', 'HEAD'], text=True).strip()
    if sram_head != SRAM_COMMIT:
        raise ValueError('SRAM source does not match the GPU submodule pin')
    for p in [args.flashsim / 'flashsim/arti_model.py', args.qemu_build / 'build.ninja', args.firmware / 'efi-virtio.rom', args.dtc,
              *[args.sram / 'generated/verilog' / f for f in SRAM_FILES]]:
        if not p.is_file():
            raise FileNotFoundError(p)
    args.output.mkdir(parents=True)
    cmd = commands(args)
    state = {'argv': cmd, 'qualification': 'two native CU Linux resource views', 'events': []}
    def save():
        (args.output / 'build-state.json').write_text(json.dumps(state, indent=2) + '\n')
    def run(label, argv, cwd=ROOT, env=None):
        event = {'label': label, 'argv': list(map(str, argv)), 'cwd': str(cwd), 'started': time.time()}
        state['events'].append(event);save()
        with (args.output / (label + '.log')).open('w') as stream:
            p = subprocess.Popen(argv, cwd=cwd, env=env, stdout=stream, stderr=subprocess.STDOUT)
            event['pid']=p.pid;save();event['exit_code']=p.wait()
        event['finished']=time.time();save()
        if event['exit_code']:
            raise RuntimeError(label + ' failed; see its log')
    source_files = subprocess.check_output(['git','-C',str(ROOT),'ls-files','src/main','build.sbt','project'],text=True).splitlines()
    source_files = sorted(set(source_files + ['src/test/scala/opengpu/system/EmitNativeLinuxResourceGuest.scala',
                                               'scripts/build_arti_native_compute_model.py',
                                               'scripts/build_arti_compute_flashsim.py', 'scripts/arti_flashsim.py',
                                               'scripts/flashsim_native/VGpuHostSystemAxi.h',
                                               'scripts/flashsim_native/verilated.h',
                                               'scripts/link_arti_model.py', 'scripts/set_arti_guest_extent.py',
                                               'scripts/qualification/guest_memory_observer.h',
                                               'scripts/qualification/guest_memory_observer_adapter.inc']))
    state['source_sha256']={f:sha(ROOT/f) for f in source_files}
    state['arti_head']=subprocess.check_output(['git','-C',str(args.arti),'rev-parse','HEAD'],text=True).strip()
    arti_files=subprocess.check_output(['git','-C',str(args.arti),'ls-files','src/arti'],text=True).splitlines()
    state['arti_source_sha256']={f:sha(args.arti/f) for f in arti_files}
    state['sram_sha256']={f:sha(args.sram/'generated/verilog'/f) for f in SRAM_FILES}
    state['sram_head']=sram_head;save()
    run('emit', cmd['emit'])
    rtl=args.output/'rtl';model=args.output/'model'
    macros = rtl / 'NativeGuestSramModels.sv'
    with macros.open('xb') as stream:
        for f in SRAM_FILES:
            stream.write((args.sram / 'generated/verilog' / f).read_bytes() + b'\n')
    with (rtl / 'filelist.f').open('a') as listing:
        listing.write(macros.name + '\n')
    sv=sorted(rtl.rglob('*.sv'))
    if not (rtl/'GpuHostSystemAxi.sv').is_file() or not sv:
        raise ValueError('expected the actual host emission')
    state['rtl_sha256']={str(f.relative_to(rtl)):sha(f) for f in sv};save()
    (args.output/'arti.yaml').write_text(arti_config(sv))
    env={**os.environ,'PYTHONPATH':str(args.arti/'src')}
    run('generate-wrapper',cmd['generate_wrapper'],env=env)
    wrapper=args.output/'generated/embedded'
    run('generate-model', cmd['generate_model'], cwd=args.flashsim)
    prepare_observer(wrapper, model)
    state['wrapper_sha256'] = {f.name: sha(f) for f in model.glob('arti_rtl_model.*')}
    with build_environment(model) as env:
        env['FLASHSIM_COMPILE_JOBS'] = '1'
        run('compile-model', cmd['compile_model'], cwd=model, env=env)
    run('link-qemu', cmd['link_qemu'])
    require_flashsim(args.output / 'qemu-system-aarch64')
    run('dump-dtb',cmd['dump_dtb'])
    run('match-extent',cmd['match_extent'])
    decoded=subprocess.check_output([str(args.dtc),'-I','dtb','-O','dts',str(args.output/'guest.dtb')],text=True)
    state['guest_memory']=check_guest_dtb(decoded, args.ram_mib)
    state['final_sha256']={str(f.relative_to(args.output)):sha(f) for f in
                          (model/'libarti_rtl_model.a',args.output/'qemu-system-aarch64',args.output/'guest.dtb')}
    if any(sha(ROOT/f)!=h for f,h in state['source_sha256'].items()):
        raise ValueError('GPU source changed during native build')
    if any(sha(args.arti/f)!=h for f,h in state['arti_source_sha256'].items()):
        raise ValueError('ARTI source changed during native build')
    if any(sha(args.sram/'generated/verilog'/f)!=h for f,h in state['sram_sha256'].items()):
        raise ValueError('SRAM source changed during native build')
    state['status']='BUILT_NOT_GUEST_EXECUTED';save()
    print(args.output)


def main():
    p=argparse.ArgumentParser(description=__doc__)
    mode=p.add_mutually_exclusive_group(required=True);mode.add_argument('--plan',action='store_true');mode.add_argument('--run',action='store_true')
    p.add_argument('--qemu-build',type=Path,required=True);p.add_argument('--arti',type=Path,required=True)
    p.add_argument('--sram',type=Path,required=True);p.add_argument('--firmware',type=Path,required=True)
    p.add_argument('--dtc',type=Path,required=True);p.add_argument('--output',type=Path,required=True)
    p.add_argument('--ram-mib',type=int,choices=(2048,3072),default=2048,
                   help='explicit private DTB RAM profile (default: 2048 MiB)')
    p.add_argument('--flashsim', type=Path, default=os.getenv('FLASHSIM_DIR', ROOT.parent / 'FlashSim'))
    a=p.parse_args()
    check_environment()
    for k in ('qemu_build','arti','sram','firmware','dtc','output','flashsim'):
        setattr(a,k,getattr(a,k).resolve())
    if a.plan:
        print(json.dumps({'commands':commands(a),'run_guard':'OPENGPU_NATIVE_LINUX_RESOURCE_QUALIFICATION=1',
                          'heap_gib':3,'active_processors':2,'native_workers':1,'guest_ram_mib':a.ram_mib,
                          'source':str(ROOT),'status':'PLAN_ONLY_NO_EMISSION_OR_MODEL'},indent=2));return
    build(a)


if __name__=='__main__':main()
