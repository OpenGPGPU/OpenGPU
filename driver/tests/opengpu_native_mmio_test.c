/* Production MMIO composition test. The control peer executes no GPU code. */
#define OPENGPU_NATIVE_MMIO 1
#define OPENGPU_NATIVE_PROFILE_STORAGE_WORDS 121
struct opengpu_device;
struct native_mmio_state;
static void test_cleanup_peer(struct opengpu_device *,const char *,unsigned);
static void test_feedback_peer(struct native_mmio_state *);
static void test_visibility_peer(struct native_mmio_state *);
#define OPENGPU_NATIVE_MMIO_VISIBILITY_TEST_PEER(m) test_visibility_peer(m)
static void test_feedback_control_step(struct opengpu_device *, unsigned);
static void test_feedback_draw_peer(struct opengpu_device *);
#define OPENGPU_NATIVE_MMIO_CLEANUP_TEST_PEER(g,d,s) test_cleanup_peer(g,d,s)
#define OPENGPU_NATIVE_MMIO_FEEDBACK_TEST_PEER(m) test_feedback_peer(m)
#define OPENGPU_NATIVE_MMIO_FEEDBACK_CONTROL_TEST_PEER(g,a) test_feedback_control_step(g,a)
#define OPENGPU_NATIVE_MMIO_FEEDBACK_DRAW_TEST_PEER(g) test_feedback_draw_peer(g)
#define OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN native_submit_component_regression
#include "opengpu_native_submit_fixture.c"
#include "opengpu_joint_drm_inputs.inc"
#include <sys/wait.h>
static unsigned test_cleanup_bad,test_cleanup_bad_phase,test_context_flushes,test_final_flushes;
static u32 test_cleanup_bad_flush;
static void test_cleanup_peer(struct opengpu_device *gpu,const char *directory,unsigned sequence)
{
    assert(!gpu->hw.wedged);
    struct native_mmio_state *m=native_mmio_state(gpu);char path[4096];
    snprintf(path,sizeof(path),"%s/cleanup-%u.trace",directory,sequence);
    FILE *f=fopen(path,"rb");assert(f);char magic[8];u32 count;
    assert(fread(magic,1,8,f)==8 && !memcmp(magic,"OGCLN001",8) && !native_mmio_read_le(f,&count));
    unsigned clears=0,flushes=0,vector_zero=0,instruction_zero=0;
    u32 flush=0;
    for(u32 n=0;n<count;n++){
        u32 a[4];for(unsigned k=0;k<4;k++)assert(!native_mmio_read_le(f,&a[k]));
        if(a[0]==4){
            assert(a[2]==0 && (a[3]&1));bool found=false;
            for(struct native_mmio_pte_shadow *p=m->pte;p;p=p->next)if(a[1]>=p->physical && (u64)a[1]+4<=p->physical+p->size){
                assert(!p->words[(a[1]-p->physical)/4]);found=true;break;}
            assert(found);++clears;
        }else if(a[0]==1){
            if(a[1]==GPU_REG_UCMD_TLB_FLUSH){++flushes;flush=a[2];}
            else if(a[1]==GPU_REG_UCMD_VECTOR_SATP)vector_zero=a[2]==0;
            else if(a[1]==GPU_REG_UCMD_INSTRUCTION_SATP)instruction_zero=a[2]==0;
            else assert(0);
        }
    }
    assert(fgetc(f)==EOF && !fclose(f) && flushes<=1);
    assert(!clears || flushes==1);
    if(flushes)assert(gpu->hw.submit_lock.held && gpu->mmu.lock.held);
    /* Actual owner backing and original references remain live while the
     * production MMU call is blocked, before the CPU test peer acknowledges. */
    bool owner_live=false;
    for(struct native_kernel_record *r=running->records;r;r=r->next)if(!r->freed){
        assert(r->job && r->job->native_owner);owner_live=true;
        for(struct snapshot_segment *segment=r->job->native_owner->segments;segment;segment=segment->next)
            assert(segment->backing.cpu && segment->lease.active);
    }
    unsigned phase=owner_live?0:gpu->mmu.vms?1:2;
    if(flushes && phase){
        assert(gpu->mmu.enabled && gpu->mmu.root.cpu);
        if(phase==1){
            const u32 asid=(flush>>GPU_TLB_FLUSH_ASID_SHIFT)&GPU_TLB_FLUSH_ASID_MASK;
            const struct opengpu_vm *vm=gpu->mmu.vms;
            while(vm && vm->asid!=asid)vm=vm->next;
            u32 expected;
            assert(vm && vm->enabled && vm->root.cpu && !opengpu_tlb_flush_asid(asid,&expected) && flush==expected);
            ++test_context_flushes;
            assert(!vector_zero && !instruction_zero);
        }
        else {++test_final_flushes;assert(flush==GPU_TLB_FLUSH_FULL && vector_zero && instruction_zero);
            assert(!m->regs[GPU_REG_UCMD_VECTOR_SATP/4] && !m->regs[GPU_REG_UCMD_INSTRUCTION_SATP/4]);}
    }
    const bool reject_phase=!test_cleanup_bad_phase || phase==test_cleanup_bad_phase;
    const bool reject_flush=!test_cleanup_bad_flush || flush==test_cleanup_bad_flush;
    unsigned bad=reject_phase && reject_flush ? test_cleanup_bad : 0;
    snprintf(path,sizeof(path),"%s/cleanup-%u.observed",directory,sequence);
    f=fopen(path,"wbx");assert(f);fwrite("OGCLA001",1,8,f);
    native_mmio_le(f,sequence+(bad==1),4);
    native_mmio_le(f,bad==2?GPU_UCMD_STATUS_VM_BUSY:GPU_UCMD_STATUS_READY,4);
    native_mmio_le(f,GPU_IRQ_ENABLE,4);native_mmio_le(f,bad==3,4);native_mmio_le(f,bad!=4,4);assert(!fclose(f));
    if(bad==5 && !sequence){
        snprintf(path,sizeof(path),"%s/error",directory);
        f=fopen(path,"wbx");assert(f && !fclose(f));
    }
}
static void test_failed_cleanup(struct native_kernel_session *s,const char *base,unsigned bad)
{
    char directory[4096];snprintf(directory,sizeof(directory),"%s/failed-%u",base,bad);assert(!mkdir(directory,0700));
    pid_t child=fork();assert(child>=0);
    if(!child){
        test_cleanup_bad=bad;int allocations=live_allocations;
        assert(!native_kernel_begin_cleanup(s,directory));
        assert(native_kernel_finish_observed(s,0)==-EIO);
        struct native_kernel_record *r=native_session_record(s,0);
        assert(s->gpu.hw.wedged && r->job && r->job->native_owner && !r->freed);
        assert(live_allocations==allocations && !s->gpu.mmu.lock.held && !s->gpu.hw.submit_lock.held);
        assert(native_kernel_end_cleanup(s)==-EBUSY && native_kernel_session_destroy(s)==-EBUSY);
        /* A failed CPU-only session deliberately remains quarantined. The
         * child exits without inventing a successful GPU reset/ack/release. */
        _exit(0);
    }
    int status;assert(waitpid(child,&status,0)==child && WIFEXITED(status) && !WEXITSTATUS(status));
}
static void test_failed_context_cleanup(struct native_kernel_session *s,const char *base,unsigned phase)
{
    char directory[4096];snprintf(directory,sizeof(directory),"%s/context-failed-%u",base,phase);
    assert(!mkdir(directory,0700));pid_t child=fork();assert(child>=0);
    if(!child){
        struct native_mmio_state *m=native_mmio_state(&s->gpu);
        free(m->cleanup_directory);m->cleanup_directory=strdup(directory);assert(m->cleanup_directory);
        test_cleanup_bad=1;test_cleanup_bad_phase=phase;
        int allocations=live_allocations;void *vmroot=s->context.vm.root.cpu,*global=s->gpu.mmu.root.cpu;
        u32 asid=s->context.vm.asid;unsigned tables=s->context.vm.l1_count;
        assert(native_kernel_end_cleanup(s)==-EINVAL);
        assert(s->gpu.hw.wedged && !s->context_destroyed && !m->cleanup_done && m->cleanup_active);
        assert(s->gpu.mmu.enabled && s->gpu.mmu.root.cpu==global);
        if(phase==1){
            assert(s->context.vm.enabled && s->gpu.mmu.vms==&s->context.vm);
            assert(s->context.vm.root.cpu==vmroot && s->context.vm.asid==asid && live_allocations==allocations);
        }else {
            assert(!s->context.vm.enabled && !s->gpu.mmu.vms && !s->context.vm.root.cpu);
            assert(live_allocations==allocations-(int)tables-1);
        }
        assert(!s->gpu.mmu.lock.held && !s->gpu.hw.submit_lock.held);
        assert(native_kernel_session_destroy(s)==-EBUSY);
        _exit(0); /* Quarantine, without fabricated reset/ACK or host freeing. */
    }
    int status;assert(waitpid(child,&status,0)==child && WIFEXITED(status) && !WEXITSTATUS(status));
}
static void test_path(char *out,size_t size,const char *base,const char *name)
{int n=snprintf(out,size,"%s/%s",base,name);assert(n>0 && (size_t)n<size);}
static struct native_kernel_held_receipt test_held(struct native_kernel_session *s,unsigned index)
{
    struct native_kernel_held_receipt h={.record_index=index,.command_id=s->gpu.hw.unified_command_id,
        .completion=0x8700u|s->gpu.hw.unified_command_id,.append_read_bytes=(1ull<<32)+64,
        .held_legacy_status=GPU_STATUS_DONE,.held_status=GPU_UCMD_STATUS_READY|GPU_UCMD_STATUS_COMPLETION|GPU_UCMD_STATUS_VM_BUSY,
        .held_irq=GPU_IRQ_ENABLE|GPU_IRQ_PENDING,.held_irq_asserted=1};
    h.gnx[0]=OPENGPU_NATIVE_BINNED_COMPLETION_MAGIC;h.gnx[2]=0x12345678;h.gnx[3]=0x1234;
    h.gnx[6]=s->gpu.hw.native_context;h.gnx[7]=s->gpu.hw.native_pass;h.gnx[8]=s->gpu.hw.native_generation;
    return h;
}
static struct native_kernel_observed_receipt test_observed(struct native_kernel_held_receipt held)
{return (struct native_kernel_observed_receipt){.held=held,.retired_status=GPU_UCMD_STATUS_READY,
    .retired_irq=GPU_IRQ_ENABLE,.external_drained=1};}
static void test_joint_completion(struct native_kernel_session *s,struct native_kernel_record *record,
    const char *retire,enum native_joint_replay mode)
{
    struct native_mmio_state *mmio=native_mmio_state(&s->gpu);
    bool write_fault=mode==NATIVE_JOINT_WRITE_FAULT,read_fault=mode==NATIVE_JOINT_UNIFORM_READ_FAULT;
    /* A CPU control receipt tests the production drain's wire ordering and
     * high words. Live qualification obtains these values from the model. */
    u32 id=s->gpu.hw.unified_command_id;
    struct native_kernel_held_receipt held={
        .command_id=id,.completion=0x18700|id,.append_read_bytes=0x100000040ull,
        .held_status=GPU_UCMD_STATUS_COMPLETION|GPU_UCMD_STATUS_VM_BUSY,
        .held_irq=GPU_IRQ_ENABLE|GPU_IRQ_PENDING,.held_irq_asserted=1,
        .gnz2={0x474e5a02,0,0,17,8,9,1,1,2,0,3,0,4,2,5,3},
    };
    if(write_fault) {
        assert(record->joint_write_fault_address);
        held.completion=0x11f00|id;
        held.gnz2[1]=51;
        held.gnz2[2]=record->joint_write_fault_address;
        memset(held.gnz2+12,0,4*sizeof(u32));
        struct native_kernel_held_receipt wrong_line=held;
        wrong_line.gnz2[2]+=64;
        assert(native_kernel_drain_held(s,0,&wrong_line,retire)==-EINVAL);
    }
    if(read_fault) {
        assert(record->joint_uniform_read_fault);
        held.completion=0x10f00|id;
        held.gnz2[1]=41;
        memset(held.gnz2+7,0,9*sizeof(u32));
        struct native_kernel_held_receipt wrong_range=held;
        wrong_range.gnz2[7]=1;
        assert(native_kernel_drain_held(s,0,&wrong_range,retire)==-EINVAL);
    }
    struct native_kernel_held_receipt alien=held;
    alien.gnz2[5]++;
    assert(native_kernel_drain_held(s,0,&alien,retire)==-EINVAL);
    alien=held;
    alien.completion=0x8700|id;
    assert(native_kernel_drain_held(s,0,&alien,retire)==-EINVAL);
    assert(mmio->native_waiting && !record->job->joint_report->valid);
    assert(!native_kernel_drain_held(s,0,&held,retire));
    const struct opengpu_tessellation_joint_completion *report=record->job->joint_report;
    assert(report->valid && report->read_bytes==held.append_read_bytes &&
        report->status==(held.gnz2[1]&7u) && report->fault_stage==(held.gnz2[1]>>3) &&
        report->retired_ranges==held.gnz2[7] &&
        report->fault_address==record->joint_write_fault_address &&
        report->stored_bytes==((write_fault || read_fault)?0:0x200000004ull) &&
        report->resolved_bytes==((write_fault || read_fault)?0:0x300000005ull));
    assert(record->hardware->error==((write_fault || read_fault)?-EIO:0));
    assert(!mmio->native_waiting && !s->gpu.hw.joint_pending_completion);
    struct native_kernel_observed_receipt observed=test_observed(held);
    observed.held.gnz2[15]^=1;
    assert(native_kernel_observe_retired(s,0,&observed)==-EINVAL);
    observed=test_observed(held);
    assert(!native_kernel_observe_retired(s,0,&observed));
    assert(record->job->base.s_fence->finished.error==record->hardware->error);
}
static void test_joint_reset(struct native_kernel_session *s,struct native_kernel_record *record,
    const char *directory,const char *retire)
{
    char request[4096];
    test_path(request,sizeof(request),directory,"joint-cancel.request");
    struct native_kernel_reset_receipt held={
        .command_id=s->gpu.hw.unified_command_id,
        .status=GPU_UCMD_STATUS_READY|GPU_UCMD_STATUS_VM_BUSY,
        .irq=GPU_IRQ_ENABLE,
    };
    struct native_kernel_reset_receipt wrong=held;
    wrong.external_drained=1;
    assert(native_kernel_cancel_joint(s,&wrong,request)==-EINVAL);
    assert(!dma_fence_is_signaled(record->hardware));
    assert(!native_kernel_cancel_joint(s,&held,request));
    assert(s->gpu.hw.reset_pending && dma_fence_is_signaled(record->hardware) &&
        record->hardware->error==-ECANCELED && !record->job->base.s_fence->finished.signaled);
    assert(native_kernel_drain_joint_reset(s,&held,retire)==-EINVAL);
    assert(native_kernel_finish_observed(s,0)==-EINVAL);

    struct native_kernel_reset_receipt ack=held;
    ack.status=GPU_UCMD_STATUS_READY;
    ack.irq=GPU_IRQ_ENABLE|GPU_IRQ_PENDING;
    ack.irq_asserted=ack.external_drained=1;
    assert(!native_kernel_drain_joint_reset(s,&ack,retire));
    assert(!s->gpu.hw.reset_pending && !record->job->joint_report->valid &&
        !record->job->base.s_fence->finished.signaled);
    assert(native_kernel_observe_joint_reset_retired(s,&ack)==-EINVAL);
    assert(native_kernel_finish_observed(s,0)==-EINVAL);
    ack.irq=GPU_IRQ_ENABLE;ack.irq_asserted=0;
    assert(!native_kernel_observe_joint_reset_retired(s,&ack));
    assert(record->job->base.s_fence->finished.signaled &&
        record->job->base.s_fence->finished.error==-ECANCELED);
}
static void test_joint_mmio(const char *directory,enum native_joint_replay mode)
{
    bool write_fault=mode==NATIVE_JOINT_WRITE_FAULT,cancel=mode==NATIVE_JOINT_CANCEL;
    struct native_kernel_profile_word base[96],registers[5],words[92];
    native_test_profile_words(base,registers);
    unsigned count=0;
    for(unsigned i=0;i<96;++i)
        if(base[i].address<0x4c0 || base[i].address>=0x4e0)words[count++]=base[i];
    words[2].value=0x4367ff;
    const u32 gjp[]={0x474a5001,0x4ff,0x08100207,4};
    for(unsigned i=0;i<4;++i)
        words[count++]=(struct native_kernel_profile_word){0x550+4u*i,gjp[i]};
    assert(count==92);
    registers[1].value|=GPU_CAP_NATIVE_PIXEL_FORMATS|GPU_CAP_UNIFIED_RESET|(128u<<GPU_CAP_FRAGMENT_BATCH_SHIFT);
    assert(!native_kernel_joint_profile_create(words,count-1,registers,5));
    words[count-1].value=1;
    assert(!native_kernel_joint_profile_create(words,count,registers,5));
    words[count-1].value=4;
    struct native_kernel_profile *profile=native_kernel_joint_profile_create(words,count,registers,5);
    assert(profile);
    struct native_kernel_session *s=native_kernel_session_create_profile(17,profile);
    assert(s && s->context.vm.reserve_joint_lds);
    native_kernel_profile_destroy(profile);

    test_next_handle=0;
    u32 code=test_gem(s,4096).handle,defaults=test_gem(s,4096).handle;
    word(original_handle(s,code)->gem.vaddr,0,0x30500073);
    struct joint_drm_inputs original;
    joint_drm_inputs_init(s,&original,s->context.id,1,code,defaults);
    assert(!native_kernel_submit_joint(s,&original.request,NULL,NULL));
    struct native_kernel_record *record=native_session_record(s,0);
    assert(record && record->job && record->job->joint_report);
    assert(!native_kernel_original_close(s,code) && native_kernel_original_refcount(s,code)>0);

    char memory[4096],capture[4096],retire[4096],cleanup[4096];
    const char *stem="joint";
    if(cancel)stem="joint-cancel";
    if(write_fault)stem="joint-fault";
    if(mode==NATIVE_JOINT_UNIFORM_READ_FAULT)stem="joint-uniform-fault";
    char name[64];
    snprintf(name,sizeof(name),"%s.memory",stem);test_path(memory,sizeof(memory),directory,name);
    snprintf(name,sizeof(name),"%s.capture",stem);test_path(capture,sizeof(capture),directory,name);
    snprintf(name,sizeof(name),"%s.retire",stem);test_path(retire,sizeof(retire),directory,name);
    snprintf(name,sizeof(name),"%s-cleanup",stem);test_path(cleanup,sizeof(cleanup),directory,name);
    assert(!mkdir(cleanup,0700));
    assert(!native_kernel_export_memory(s,memory));
    assert(!native_mmio_capture(s,0,capture,1000000,16,mode));
    struct native_mmio_state *mmio=native_mmio_state(&s->gpu);
    assert(mmio->native_waiting && mmio->invalidates && s->gpu.hw.unified_opcode==15);
    assert(mmio->regs[GPU_REG_UCMD_PATTERN/4]==0x474a0102);
    assert(!record->job->joint_report->valid && !dma_fence_is_signaled(record->hardware));

    if(cancel) test_joint_reset(s,record,directory,retire);
    else test_joint_completion(s,record,retire,mode);
    assert(native_kernel_original_refcount(s,code)>0);
    assert(!native_kernel_begin_cleanup(s,cleanup));
    assert(!native_kernel_finish_observed(s,0) && !native_kernel_original_refcount(s,code));
    assert(!native_kernel_end_cleanup(s));
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
}
static struct native_kernel_held_receipt test_joint_geometry_held(struct native_kernel_session *s,unsigned index,
    enum native_joint_replay mode)
{
    const bool fetch=mode==NATIVE_JOINT_FRAGMENT_FETCH_FAULT;
    const bool fragment_fault=fetch || mode==NATIVE_JOINT_FRAGMENT_UNIFORM_READ_FAULT;
    const bool frame_fault=mode==NATIVE_JOINT_WRITE_FAULT || fragment_fault;
    const bool vertex_fault=mode==NATIVE_JOINT_VERTEX_UNIFORM_READ_FAULT;
    const bool range_fault=mode==NATIVE_JOINT_UNIFORM_READ_FAULT;
    u32 completion=fetch?0x12f00u:frame_fault?0x11f00u:vertex_fault?0x11700u:range_fault?0x10f00u:0x18700u;
    struct native_kernel_held_receipt held={
        .record_index=index,.command_id=s->gpu.hw.unified_command_id,
        .completion=completion|s->gpu.hw.unified_command_id,
        .append_read_bytes=64,.held_legacy_status=0,
        .held_status=GPU_UCMD_STATUS_COMPLETION|GPU_UCMD_STATUS_VM_BUSY,
        .held_irq=GPU_IRQ_ENABLE|GPU_IRQ_PENDING,.held_irq_asserted=1,
    };
    held.gnz3[0]=OPENGPU_JOINT_GEOMETRY_COMPLETION_MAGIC;
    held.gnz3[1]=fetch?0xb5:frame_fault?0xb3:vertex_fault?0xaa:range_fault?0xa9:0x80;
    held.gnz3[3]=s->gpu.hw.joint_geometry_context;held.gnz3[4]=s->gpu.hw.joint_geometry_pass;
    held.gnz3[5]=s->gpu.hw.joint_geometry_generation;held.gnz3[6]=1;
    held.gnz3[7]=range_fault || vertex_fault?0:1;
    if(fragment_fault)held.gnz3[8]=1;
    return held;
}
static void test_joint_geometry_mmio(const char *directory,bool paired,bool companion_fault,u32 patch_status)
{
    struct native_kernel_profile_word words[100],registers[5];
    native_test_joint_geometry_profile_words(words,registers);
    u32 saved=words[2].value;words[2].value^=1u<<22;
    assert(!native_kernel_joint_geometry_profile_create(words,100,registers,5));
    words[2].value=saved;saved=words[98].value;words[98].value^=1u;
    assert(!native_kernel_joint_geometry_profile_create(words,100,registers,5));words[98].value=saved;
    if(paired)registers[1].value|=GPU_CAP_UNIFIED_RESET;
    struct native_kernel_profile *profile=native_kernel_joint_geometry_profile_create(words,100,registers,5);
    assert(profile && profile->joint_geometry.available && !profile->joint.available);
    u64 value=0;
    assert(!native_kernel_profile_query(profile,OPENGPU_PARAM_DRIVER_FEATURES,&value) &&
        value==OPENGPU_DRIVER_FEATURE_TESS_JOINT_GEOMETRY);
    for(unsigned i=0;i<OPENGPU_PARAM_TESS_JOINT_PROFILE_WORDS;++i) {
        assert(!native_kernel_profile_query(profile,OPENGPU_PARAM_TESS_JOINT_PROFILE_BASE+i,&value) && !value);
    }
    struct native_kernel_session *s=native_kernel_session_create_profile(17,profile);
    assert(s && s->gpu.hw.joint_geometry.available && s->context.vm.reserve_joint_lds);
    native_kernel_profile_destroy(profile);
    test_next_handle=0;
    u32 code=test_gem(s,4096).handle,defaults=test_gem(s,4096).handle;
    word(original_handle(s,code)->gem.vaddr,0,0x30500073);
    word(original_handle(s,defaults)->gem.vaddr,4,0x11223344);
    struct joint_geometry_drm_inputs inputs;
    joint_geometry_drm_inputs_init(s,&inputs,s->context.id,1,code,defaults);
    assert(!native_kernel_submit_joint_geometry(s,&inputs.request,NULL,NULL));
    struct native_kernel_record *record=native_session_record(s,0);
    assert(record && record->job && record->job->joint_geometry_report && !record->job->joint_report &&
        record->job->joint_report_kind==OPENGPU_TESSELLATION_JOINT_REPORT_GNZ3);
    char memory[4096],capture_path[4096],retire[4096],cleanup[4096],rejected[4096];
    const char *suffix=companion_fault?"-paired-fault":paired?"-paired":"";
    char patch_suffix[24]="";
    if(patch_status)snprintf(patch_suffix,sizeof(patch_suffix),"-patch-%u",patch_status);
    snprintf(memory,sizeof(memory),"%s/joint-geometry%s%s.memory",directory,suffix,patch_suffix);
    snprintf(capture_path,sizeof(capture_path),"%s/joint-geometry%s%s.capture",directory,suffix,patch_suffix);
    snprintf(retire,sizeof(retire),"%s/joint-geometry%s%s.retire",directory,suffix,patch_suffix);
    snprintf(cleanup,sizeof(cleanup),"%s/joint-geometry%s%s-cleanup",directory,suffix,patch_suffix);
    assert(!mkdir(cleanup,0700));
    test_path(rejected,sizeof(rejected),directory,"joint-geometry-rejected.capture");
    if(paired)assert(!native_kernel_prepare_geometry_pair(s,0,false));
    assert(!native_kernel_export_memory(s,memory));
    if(patch_status)assert(!native_kernel_capture_joint_patch_failure(s,0,capture_path,1000000,16,patch_status));
    else assert(!native_mmio_capture(s,0,capture_path,1000000,16,NATIVE_JOINT_RENDER));
    struct native_mmio_state *mmio=native_mmio_state(&s->gpu);
    assert(mmio->native_waiting && s->gpu.hw.unified_opcode==15);
    if(paired)assert(mmio->compute_waiting);
    else assert((mmio->regs[GPU_REG_UCMD_PATTERN/4]&~7u)==0x474a0200u &&
        ((mmio->regs[GPU_REG_UCMD_PATTERN/4]>>1)&3u)==1u);
    struct native_kernel_held_receipt held=test_joint_geometry_held(s,0,NATIVE_JOINT_RENDER);
    if(patch_status) {
        held.completion=0x10700u|(patch_status<<11)|held.command_id;
        held.gnz3[1]=0x80u|(patch_status==4 ? 0 : NATIVE_JOINT_RANGE_FAULT_STAGE<<3)|patch_status;
        held.gnz3[7]=0;
    }
    struct native_kernel_held_receipt wrong=held;
    wrong.gnz3[20]|=0x40000000u;
    assert(native_kernel_drain_held(s,0,&wrong,retire)==-EINVAL);
    wrong=held;wrong.gnz3[45]=2;
    assert(native_kernel_drain_held(s,0,&wrong,retire)==-EINVAL);
    wrong=held;wrong.completion=0x8700u|s->gpu.hw.unified_command_id;
    assert(native_kernel_drain_held(s,0,&wrong,retire)==-EINVAL);
    if(paired) {
        char companion[4096];
        snprintf(companion,sizeof(companion),"%s/joint-geometry%s%s.companion",directory,suffix,patch_suffix);
        const u32 command=s->gpu.hw.companion_command_id;
        const u32 result_bits=companion_fault?(GPU_UCMD_KERNEL_EXECUTION_FAILED<<11):0x8000u;
        const struct native_kernel_companion_receipt result={
            .record_index=0,.completion=result_bits|command,
            .status=GPU_UCMD_STATUS_READY|GPU_UCMD_STATUS_COMPLETION|GPU_UCMD_STATUS_VM_BUSY,
            .irq=GPU_IRQ_ENABLE|GPU_IRQ_PENDING,.irq_asserted=1,.execution_fault=companion_fault,
        };
        struct native_kernel_companion_receipt wrong_result=result;
        wrong_result.execution_fault=!companion_fault;
        assert(native_kernel_drain_companion(s,0,&wrong_result,companion)==-EINVAL);
        assert(native_kernel_drain_held(s,0,&held,retire)==-EBUSY);
        assert(!native_kernel_drain_companion(s,0,&result,companion));
        assert(native_kernel_drain_companion(s,0,&result,companion)==-EBUSY);
        assert(dma_fence_is_signaled(record->companion_hardware) && !dma_fence_is_signaled(record->hardware));
        assert(record->companion_hardware->error==(companion_fault?-EIO:0));
        if(companion_fault) {
            const struct opengpu_fault_snapshot *fault=&s->gpu.hw.last_fault;
            assert(fault->command_id==command && fault->expected_command_id==command &&
                fault->status==GPU_UCMD_KERNEL_EXECUTION_FAILED &&
                fault->flags==(OPENGPU_FAULT_VALID|OPENGPU_FAULT_COMPLETION_ERROR));
        }
    }
    assert(!native_kernel_drain_held(s,0,&held,retire));
    assert(record->hardware->error==(patch_status==4 ? -ECANCELED : patch_status ? -EIO : 0));
    assert(record->job->joint_geometry_report->valid && !s->gpu.hw.joint_geometry_pending_completion);
    struct native_kernel_observed_receipt observed=test_observed(held);
    observed.held.gnz3[44]^=1;
    assert(native_kernel_observe_retired(s,0,&observed)==-EINVAL);
    struct native_kernel_observed_receipt valid=test_observed(held);
    assert(!native_kernel_observe_retired(s,0,&valid));
    assert(!native_kernel_original_close(s,code) && native_kernel_original_refcount(s,code)>0);
    assert(!native_kernel_begin_cleanup(s,cleanup));
    assert(!native_kernel_finish_observed(s,0) && !native_kernel_original_refcount(s,code));
    assert(!native_kernel_end_cleanup(s));
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
}
static struct native_kernel_session *test_joint_geometry_session(void)
{
    struct native_kernel_profile_word words[100],registers[5];
    native_test_joint_geometry_profile_words(words,registers);
    registers[1].value|=GPU_CAP_UNIFIED_RESET;
    struct native_kernel_profile *profile=native_kernel_joint_geometry_profile_create(words,100,registers,5);
    assert(profile);
    struct native_kernel_session *s=native_kernel_session_create_profile(17,profile);
    assert(s && s->gpu.hw.joint_geometry.available);
    native_kernel_profile_destroy(profile);
    return s;
}
static struct native_kernel_record *test_joint_geometry_submit_record(struct native_kernel_session *s,
    u32 code,u32 defaults,struct joint_geometry_drm_inputs *inputs)
{
    test_next_handle=0;
    code=test_gem(s,4096).handle;defaults=test_gem(s,4096).handle;
    word(original_handle(s,code)->gem.vaddr,0,0x30500073);
    word(original_handle(s,defaults)->gem.vaddr,4,0x11223344);
    joint_geometry_drm_inputs_init(s,inputs,s->context.id,1,code,defaults);
    assert(!native_kernel_submit_joint_geometry(s,&inputs->request,NULL,NULL));
    struct native_kernel_record *record=native_session_record(s,0);
    assert(record && record->job && record->job->joint_geometry_report);
    return record;
}
static void test_joint_geometry_first_mmio(const char *directory,bool fault)
{
    struct native_kernel_session *s=test_joint_geometry_session();
    struct joint_geometry_drm_inputs inputs;
    struct native_kernel_record *record=test_joint_geometry_submit_record(s,0,0,&inputs);
    char session[4096],memory[4096],capture[4096],geometry[4096],compute[4096];
    test_path(session,sizeof(session),directory,fault?"joint-geometry-first-fault":"joint-geometry-first");
    assert(!mkdir(session,0700));
    test_path(memory,sizeof(memory),session,"union.memory");
    test_path(capture,sizeof(capture),session,"record.capture");
    test_path(geometry,sizeof(geometry),session,"geometry.retire");
    test_path(compute,sizeof(compute),session,"companion.retire");
    assert(!native_kernel_prepare_geometry_pair(s,0,true));
    assert(!native_kernel_export_memory(s,memory));
    assert(!native_kernel_capture(s,0,capture,1000000,16));
    const u32 command=s->gpu.hw.companion_command_id;
    const u32 outcome=fault ? GPU_UCMD_KERNEL_EXECUTION_FAILED<<11 : 0x8000u;
    const struct native_kernel_companion_receipt completion={
        .completion=outcome|command,
        .status=GPU_UCMD_STATUS_READY|GPU_UCMD_STATUS_COMPLETION|GPU_UCMD_STATUS_VM_BUSY,
        .irq=GPU_IRQ_ENABLE|GPU_IRQ_PENDING,.irq_asserted=1,.execution_fault=fault,
    };
    assert(native_kernel_drain_companion(s,0,&completion,compute)==-EBUSY);
    const struct native_kernel_held_receipt held=test_joint_geometry_held(s,0,NATIVE_JOINT_RENDER);
    assert(!native_kernel_drain_held(s,0,&held,geometry));
    assert(dma_fence_is_signaled(record->hardware) && !dma_fence_is_signaled(record->companion_hardware));
    assert(native_kernel_drain_companion(s,0,&completion,compute)==-EBUSY);
    struct native_kernel_observed_receipt observed=test_observed(held);
    assert(native_kernel_observe_retired(s,0,&observed)==-EINVAL);
    observed.retired_status|=GPU_UCMD_STATUS_VM_BUSY;
    observed.external_drained=0;
    assert(!native_kernel_observe_retired(s,0,&observed));
    assert(record->job->base.s_fence->finished.signaled && !dma_fence_is_signaled(record->companion_hardware));
    assert(native_kernel_begin_cleanup(s,session)==-EBUSY);
    assert(!native_kernel_drain_companion(s,0,&completion,compute));
    assert(record->companion_hardware->error==(fault ? -EIO : 0) && !record->hardware->error);
    assert(!native_kernel_begin_cleanup(s,session));
    assert(!native_kernel_finish_observed(s,0));
    assert(!native_kernel_end_cleanup(s));
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
}

static void test_pair_completion(struct opengpu_device *gpu, u32 completion,
    const struct native_kernel_held_receipt *geometry)
{
    struct native_mmio_state *m=native_mmio_state(gpu);
    m->regs[GPU_REG_UCMD_STATUS/4]=GPU_UCMD_STATUS_COMPLETION|GPU_UCMD_STATUS_VM_BUSY;
    m->regs[GPU_REG_UCMD_COMPLETION/4]=completion;
    if(geometry) {
        m->regs[GPU_REG_UCMD_COMPLETION_BYTES_LO/4]=(u32)geometry->append_read_bytes;
        for(unsigned i=0;i<OPENGPU_JOINT_GEOMETRY_COMPLETION_WORDS;++i)
            m->regs[native_mmio_joint_geometry_detail_address(i)/4]=geometry->gnz3[i];
    }
    m->receipt_loaded=true;
    m->regs[GPU_REG_IRQ/4]=GPU_IRQ_ENABLE|GPU_IRQ_PENDING;
    unsigned pops=m->pops;
    opengpu_irq_handler(0,gpu);
    assert(m->pops==pops+1 && !m->receipt_loaded);
}

enum test_pair_case { PAIR_COMPUTE_FIRST, PAIR_GEOMETRY_FIRST, PAIR_QUEUE_FULL, PAIR_CANCEL_COMPUTE };

static struct opengpu_private_snapshot *test_pair_owner(struct opengpu_device *gpu,
    struct opengpu_render_context *context,
    struct opengpu_private_compute *compute, const struct snapshot_resource_map *alias)
{
    struct opengpu_private_snapshot *owner=opengpu_private_snapshot_create(gpu,context);
    const u32 code=0x30500073,args=0;

    assert(!IS_ERR(owner));
    compute->owner=owner;
    assert(!opengpu_private_snapshot_append_code(owner,&code,sizeof(code),&compute->code_segment));
    assert(!opengpu_private_snapshot_append(owner,&args,sizeof(args),&compute->kernarg_segment));
    if(alias) {
        u32 resource;
        assert(!opengpu_private_snapshot_resource(owner,OPENGPU_MMU_PAGE_SIZE,&resource));
        assert(!opengpu_private_snapshot_resource_map(owner,resource,0,alias->physical,OPENGPU_MMU_PAGE_SIZE,false));
    }
    assert(!opengpu_private_snapshot_prepare(owner));
    assert(!opengpu_private_snapshot_publish(owner));
    return owner;
}

static void test_pair_foreign_context(struct opengpu_sched_job *job, struct native_mmio_state *mmio)
{
    struct opengpu_device *gpu = job->gpu;
    /* Context IDs can repeat across clients. Use a distinct VM on the same device. */
    struct opengpu_render_context foreign = {.gpu = gpu, .id = job->context->id, .references = 1};
    struct opengpu_private_compute compute;
    struct dma_fence *geometry = NULL, *kernel = NULL;

    assert(!opengpu_mmu_vm_create(gpu, &foreign.vm));
    foreign.vm.reserve_joint_lds = job->context->vm.reserve_joint_lds;
    assert(foreign.vm.asid != job->context->vm.asid && foreign.vm.root.dma != job->context->vm.root.dma);
    struct opengpu_private_snapshot *owner = test_pair_owner(gpu, &foreign, &compute, NULL);
    mutex_lock(&gpu->hw.submit_lock);
    assert(!opengpu_private_snapshot_verify_locked(owner, gpu, &foreign));
    mutex_unlock(&gpu->hw.submit_lock);

    const size_t start = mmio->count;
    assert(opengpu_hw_protected_tessellation_joint_geometry_pair_async(gpu, job->native_owner,
        job->context, job->native_job_segment, job->joint_geometry_report, &compute, &geometry, &kernel) == -EINVAL);
    assert(!geometry && !kernel && !opengpu_hw_execution_busy(gpu));
    assert(!mmio->native_submissions && !mmio->compute_submissions);
    for (size_t i = start; i < mmio->count; ++i)
        assert(mmio->actions[i].kind != 1);

    assert(!opengpu_private_snapshot_retire(owner) && foreign.references == 1);
    assert(!opengpu_mmu_vm_destroy(gpu, &foreign.vm));
}

static void test_joint_geometry_pair(enum test_pair_case mode)
{
    bool compute_first=mode==PAIR_COMPUTE_FIRST, queue_full=mode==PAIR_QUEUE_FULL;
    struct native_kernel_session *s=test_joint_geometry_session();
    struct joint_geometry_drm_inputs inputs;
    struct native_kernel_record *record=test_joint_geometry_submit_record(s,0,0,&inputs);
    struct opengpu_sched_job *job=record->job;
    struct opengpu_device *gpu=&s->gpu;
    struct native_mmio_state *m=native_mmio_state(gpu);
    struct opengpu_private_compute compute;
    struct opengpu_private_snapshot *owner=test_pair_owner(gpu,job->context,&compute,NULL);
    struct dma_fence *geometry=NULL,*kernel=NULL;
    struct opengpu_private_compute invalid=compute;
    invalid.code_segment=compute.kernarg_segment;
    size_t start=m->count;
    unsigned invalidates=m->invalidates;
    assert(opengpu_hw_protected_tessellation_joint_geometry_pair_async(gpu,job->native_owner,
        job->context,job->native_job_segment,job->joint_geometry_report,&invalid,&geometry,&kernel)==-EINVAL);
    assert(!geometry && !kernel && m->invalidates==invalidates && !m->native_submissions);
    if(compute_first) {
        const struct snapshot_resource_map *alias=NULL;
        for(const struct snapshot_resource *resource=job->native_owner->resources;resource && !alias;
            resource=resource->next)
            for(const struct snapshot_resource_map *map=resource->maps;map;map=map->next)
                if(map->writable) {
                    alias=map;
                    break;
                }
        assert(alias);
        struct opengpu_private_snapshot *aliased_owner=test_pair_owner(gpu,job->context,&invalid,alias);
        assert(opengpu_hw_protected_tessellation_joint_geometry_pair_async(gpu,job->native_owner,
            job->context,job->native_job_segment,job->joint_geometry_report,&invalid,&geometry,&kernel)==-EINVAL);
        assert(!geometry && !kernel && m->invalidates==invalidates && !m->native_submissions);
        assert(!opengpu_private_snapshot_retire(aliased_owner));
    }
    invalid.owner=job->native_owner;
    assert(opengpu_hw_protected_tessellation_joint_geometry_pair_async(gpu,job->native_owner,
        job->context,job->native_job_segment,job->joint_geometry_report,&invalid,&geometry,&kernel)==-EINVAL);
    assert(!geometry && !kernel && m->invalidates==invalidates && !m->native_submissions);

    if(compute_first)
        test_pair_foreign_context(job,m);
    m->pair_queue_full=queue_full;
    assert(!opengpu_hw_protected_tessellation_joint_geometry_pair_async(gpu,job->native_owner,
        job->context,job->native_job_segment,job->joint_geometry_report,&compute,&geometry,&kernel));
    assert(geometry && kernel && geometry->context!=kernel->context);
    assert(gpu->hw.unified_command_id!=gpu->hw.companion_command_id);
    assert(!geometry->signaled && kernel->signaled==queue_full);
    assert(gpu->hw.unified_fence==geometry && opengpu_hw_execution_busy(gpu));
    assert(m->native_submissions==1 && m->compute_submissions==!queue_full);
    u32 satp=GPU_SATP_ENABLE|(s->context.vm.asid<<GPU_SATP_ASID_SHIFT)|(u32)(s->context.vm.root.dma>>12);
    assert(satp==m->regs[GPU_REG_UCMD_VECTOR_SATP/4] && satp==m->regs[GPU_REG_UCMD_INSTRUCTION_SATP/4]);
    if(!queue_full) {
        u32 pc,kernarg;
        assert(!opengpu_private_snapshot_address(owner,compute.code_segment,&pc));
        assert(!opengpu_private_snapshot_address(owner,compute.kernarg_segment,&kernarg));
        assert(pc==m->regs[GPU_REG_UCMD_KERNEL_PC/4] && kernarg==m->regs[GPU_REG_UCMD_KERNARG/4]);
        /* Only the final, non-maintenance submissions share a root. */
        bool geometry_submitted=false;
        u32 opcode=0;
        for(size_t i=start;i<m->count;++i) {
            const struct native_mmio_action *action=&m->actions[i];
            if(action->kind!=1)continue;
            if(action->address==GPU_REG_UCMD_OPCODE)opcode=action->value;
            if(geometry_submitted)
                assert(action->address!=GPU_REG_UCMD_VECTOR_SATP &&
                    action->address!=GPU_REG_UCMD_INSTRUCTION_SATP && action->address!=GPU_REG_UCMD_TLB_FLUSH);
            if(action->address==GPU_REG_UCMD_SUBMIT && opcode==GPU_UCMD_OP_TESSELLATION)
                geometry_submitted=true;
        }
        assert(geometry_submitted);
    }
    struct native_kernel_held_receipt held=test_joint_geometry_held(s,0,NATIVE_JOINT_RENDER);
    u32 kernel_result=(GPU_UCMD_OP_KERNEL<<8)|gpu->hw.companion_command_id;
    u32 kernel_success=kernel_result|(1u<<15);
    u32 kernel_fault=kernel_result|(GPU_UCMD_KERNEL_EXECUTION_FAILED<<11);
    /* The live geometry ID paired with the kernel opcode cannot retire a fence. */
    test_pair_completion(gpu,(held.completion&0xffu)|(GPU_UCMD_OP_KERNEL<<8)|(1u<<15),NULL);
    assert(!geometry->signaled && kernel->signaled==queue_full && !job->joint_geometry_report->valid);
    if(compute_first) {
        test_pair_completion(gpu,kernel_fault,NULL);
        assert(kernel->signaled && kernel->error==-EIO && !geometry->signaled);
        test_pair_completion(gpu,kernel_success,NULL);
        assert(kernel->error==-EIO && !geometry->signaled && opengpu_hw_execution_busy(gpu));
    }
    test_pair_completion(gpu,held.completion,&held);
    assert(geometry->signaled && !geometry->error && job->joint_geometry_report->valid);
    if(!compute_first && !queue_full) {
        assert(!kernel->signaled && opengpu_hw_execution_busy(gpu));
        test_pair_completion(gpu,held.completion,&held);
        assert(!kernel->signaled && opengpu_hw_execution_busy(gpu));
        if(mode==PAIR_CANCEL_COMPUTE) {
            m->recording_reset=true;
            native_mmio_abort_actual(gpu,-ECANCELED);
            m->recording_reset=false;
            assert(m->issued_reset && !geometry->error && kernel->signaled && kernel->error==-ECANCELED);
            assert(gpu->hw.last_fault.expected_command_id==gpu->hw.companion_command_id);
            assert(gpu->hw.last_fault.expected_opcode==GPU_UCMD_OP_KERNEL);
            m->regs[GPU_REG_UCMD_STATUS/4]=GPU_UCMD_STATUS_RESET_BUSY|GPU_UCMD_STATUS_VM_BUSY;
            assert(opengpu_hw_unified_reset_pending(gpu) && opengpu_hw_execution_busy(gpu));
            assert(!opengpu_private_snapshot_address(owner,compute.kernarg_segment,&satp));
            m->compute_waiting=false;
            m->regs[GPU_REG_UCMD_STATUS/4]=GPU_UCMD_STATUS_READY;
            m->regs[GPU_REG_IRQ/4]=GPU_IRQ_ENABLE|GPU_IRQ_PENDING;
            opengpu_irq_handler(0,gpu);
            assert(!gpu->hw.reset_pending);
        } else {
            test_pair_completion(gpu,kernel_success,NULL);
            assert(kernel->signaled && !kernel->error);
        }
    }
    assert(!opengpu_hw_execution_busy(gpu) && !m->native_waiting && !m->compute_waiting);
    assert(kernel->error==(queue_full?-EBUSY:compute_first?-EIO:mode==PAIR_CANCEL_COMPUTE?-ECANCELED:0));
    assert(geometry->refs==1 && kernel->refs==1);
    dma_fence_put(geometry);
    dma_fence_put(kernel);
    assert(!opengpu_private_snapshot_retire(owner));
    dma_fence_signal(&job->base.s_fence->finished);
    opengpu_sched_free_job(&job->base);
    record->job=NULL;
    s->head=s->tail=NULL;
    s->count=0;
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
}
static void test_joint_geometry_negative_completion(struct native_kernel_session *s,
    struct native_kernel_record *record,const char *retire,enum native_joint_replay mode)
{
    const bool write_fault=mode==NATIVE_JOINT_WRITE_FAULT;
    const bool read_fault=mode==NATIVE_JOINT_UNIFORM_READ_FAULT || mode==NATIVE_JOINT_VERTEX_UNIFORM_READ_FAULT ||
        mode==NATIVE_JOINT_FRAGMENT_UNIFORM_READ_FAULT || mode==NATIVE_JOINT_FRAGMENT_FETCH_FAULT;
    struct native_kernel_held_receipt held=test_joint_geometry_held(s,0,mode),wrong=held;
    assert((write_fault || read_fault) && held.gnz3[2]==0);
    wrong.gnz3[2]=1;
    assert(native_kernel_drain_held(s,0,&wrong,retire)==-EINVAL);
    wrong=held;wrong.gnz3[1]^=0x80;
    assert(native_kernel_drain_held(s,0,&wrong,retire)==-EINVAL);
    wrong=held;wrong.completion=0x18700u|s->gpu.hw.unified_command_id;
    assert(native_kernel_drain_held(s,0,&wrong,retire)==-EINVAL);
    if(mode==NATIVE_JOINT_FRAGMENT_FETCH_FAULT) {
        wrong=test_joint_geometry_held(s,0,NATIVE_JOINT_FRAGMENT_UNIFORM_READ_FAULT);
        assert(native_kernel_drain_held(s,0,&wrong,retire)==-EINVAL);
    }
    if(read_fault) {
        wrong=held;wrong.gnz3[7]^=1;
        assert(native_kernel_drain_held(s,0,&wrong,retire)==-EINVAL);
    }
    assert(!native_kernel_drain_held(s,0,&held,retire));
    const struct opengpu_tessellation_joint_geometry_completion *report=record->job->joint_geometry_report;
    assert(report->valid);
    assert(report->status==(held.gnz3[1]&7u));
    assert(report->fault_stage==((held.gnz3[1]>>3)&7));
    assert(report->fault_address==0);
    assert(report->retired_ranges==held.gnz3[7]);
    const struct opengpu_fault_snapshot *fault=&s->gpu.hw.last_fault;
    assert(fault->joint_geometry_valid && fault->joint_geometry.valid);
    assert(fault->joint_geometry.status==report->status);
    assert(fault->joint_geometry.fault_stage==report->fault_stage);
    assert(fault->joint_geometry.retired_ranges==report->retired_ranges);
    assert(record->hardware->error==-EIO);
    struct native_kernel_observed_receipt observed=test_observed(held);
    observed.held.gnz3[45]=1;
    assert(native_kernel_observe_retired(s,0,&observed)==-EINVAL);
    observed=test_observed(held);
    assert(!native_kernel_observe_retired(s,0,&observed));
}
static void test_joint_geometry_write_fault(const char *directory)
{
    struct native_kernel_session *s=test_joint_geometry_session();
    struct joint_geometry_drm_inputs inputs;
    struct native_kernel_record *record=test_joint_geometry_submit_record(s,0,0,&inputs);
    char memory[4096],capture[4096],retire[4096],cleanup[4096];
    test_path(memory,sizeof(memory),directory,"joint-geometry-fault.memory");
    test_path(capture,sizeof(capture),directory,"joint-geometry-fault.capture");
    test_path(retire,sizeof(retire),directory,"joint-geometry-fault.retire");
    snprintf(cleanup,sizeof(cleanup),"%s/joint-geometry-fault-cleanup",directory);assert(!mkdir(cleanup,0700));
    assert(!native_kernel_export_memory(s,memory));
    assert(!native_kernel_capture_joint_write_fault(s,0,capture,1000000,16));
    assert(record->joint_write_fault_address);
    assert(record->captured && !record->drained);
    struct native_mmio_state *mmio=native_mmio_state(&s->gpu);
    assert(mmio->native_waiting && s->gpu.hw.joint_geometry_pending_completion);
    test_joint_geometry_negative_completion(s,record,retire,NATIVE_JOINT_WRITE_FAULT);
    assert(!native_kernel_begin_cleanup(s,cleanup));
    assert(!native_kernel_finish_observed(s,0));
    assert(!native_kernel_end_cleanup(s));
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
}
static void test_joint_geometry_read_fault(const char *directory,const char *name,enum native_joint_replay mode)
{
    struct native_kernel_session *s=test_joint_geometry_session();
    struct joint_geometry_drm_inputs inputs;
    struct native_kernel_record *record=test_joint_geometry_submit_record(s,0,0,&inputs);
    char memory[4096],capture[4096],retire[4096],cleanup[4096];
    snprintf(memory,sizeof(memory),"%s/%s.memory",directory,name);
    snprintf(capture,sizeof(capture),"%s/%s.capture",directory,name);
    snprintf(retire,sizeof(retire),"%s/%s.retire",directory,name);
    snprintf(cleanup,sizeof(cleanup),"%s/%s-cleanup",directory,name);assert(!mkdir(cleanup,0700));
    assert(!native_kernel_export_memory(s,memory));
    assert(!native_mmio_capture(s,0,capture,1000000,16,mode));
    assert(record->joint_uniform_read_fault);
    assert(record->captured && !record->drained);
    assert(!record->joint_write_fault_address);
    struct native_mmio_state *mmio=native_mmio_state(&s->gpu);
    assert(mmio->native_waiting && s->gpu.hw.joint_geometry_pending_completion);
    test_joint_geometry_negative_completion(s,record,retire,mode);
    assert(!native_kernel_begin_cleanup(s,cleanup));
    assert(!native_kernel_finish_observed(s,0));
    assert(!native_kernel_end_cleanup(s));
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
}
static void test_alternate_context_cleanup(struct native_kernel_session *s,const char *base)
{
    char directory[4096];
    test_path(directory,sizeof(directory),base,"alternate-asid-unacknowledged");
    assert(!mkdir(directory,0700));
    pid_t child=fork();assert(child>=0);
    if(!child){
        struct native_mmio_state *m=native_mmio_state(&s->gpu);
        free(m->cleanup_directory);m->cleanup_directory=strdup(directory);assert(m->cleanup_directory);
        struct opengpu_vm *alternate=&s->alternate_context.vm;
        void *root=alternate->root.cpu;
        const int retained=live_allocations-(int)s->context.vm.l1_count-1;
        test_cleanup_bad=1;test_cleanup_bad_phase=1;
        assert(!opengpu_tlb_flush_asid(alternate->asid,&test_cleanup_bad_flush));
        assert(native_kernel_end_cleanup(s)==-EINVAL);
        assert(s->gpu.hw.wedged && !s->context_destroyed && m->cleanup_active && !m->cleanup_done);
        assert(!s->context.vm.enabled && !s->context.vm.root.cpu);
        assert(alternate->enabled && alternate->root.cpu==root && s->gpu.mmu.vms==alternate);
        assert(s->gpu.mmu.enabled && live_allocations==retained);
        assert(native_kernel_session_destroy(s)==-EBUSY);
        _exit(0);
    }
    int status;assert(waitpid(child,&status,0)==child && WIFEXITED(status) && !WEXITSTATUS(status));
}
static void test_joint_geometry_context_switch(const char *directory)
{
    struct native_kernel_session *s=test_joint_geometry_session();
    struct opengpu_render_context *contexts[]={&s->context,&s->alternate_context};
    assert(native_kernel_session_add_context(s,s->context.id)==-EINVAL);
    assert(!native_kernel_session_add_context(s,s->context.id+1));
    assert(contexts[0]->vm.asid!=contexts[1]->vm.asid && contexts[0]->vm.root.dma!=contexts[1]->vm.root.dma);
    assert(contexts[0]->vm.owner_cookie && contexts[1]->vm.owner_cookie &&
        contexts[0]->vm.owner_cookie!=contexts[1]->vm.owner_cookie);
    assert(contexts[0]->vm.reserve_joint_lds && contexts[1]->vm.reserve_joint_lds);

    const unsigned records=4;
    test_next_handle=0;
    for(unsigned index=0;index<records;++index){
        const struct opengpu_render_context *context=contexts[index%2];
        const u32 code=test_gem(s,4096).handle,defaults=test_gem(s,4096).handle;
        word(original_handle(s,code)->gem.vaddr,0,0x30500073);
        word(original_handle(s,defaults)->gem.vaddr,4,0x11223344u+index);
        struct joint_geometry_drm_inputs inputs;
        joint_geometry_drm_inputs_init(s,&inputs,context->id,1,code,defaults);
        assert(!native_kernel_submit_joint_geometry(s,&inputs.request,NULL,NULL));
        assert(native_session_record(s,index)->job->context==context);
    }
    char session[4096],memory[4096];
    test_path(session,sizeof(session),directory,"joint-geometry-context-switch");
    assert(!mkdir(session,0700));
    test_path(memory,sizeof(memory),session,"union.memory");
    assert(!native_kernel_export_memory(s,memory));
    const struct native_mmio_state *m=native_mmio_state(&s->gpu);
    for(unsigned index=0;index<records;++index){
        char name[64],capture[4096],retire[4096];
        snprintf(name,sizeof(name),"record-%u.capture",index);test_path(capture,sizeof(capture),session,name);
        snprintf(name,sizeof(name),"record-%u.retire",index);test_path(retire,sizeof(retire),session,name);
        const enum native_joint_replay mode=index==1 ? NATIVE_JOINT_UNIFORM_READ_FAULT : NATIVE_JOINT_RENDER;
        assert(!native_mmio_capture(s,index,capture,1000000,16,mode));
        const struct opengpu_render_context *context=contexts[index%2];
        const u32 satp=GPU_SATP_ENABLE|context->vm.asid<<GPU_SATP_ASID_SHIFT|(u32)(context->vm.root.dma>>12);
        assert(m->regs[GPU_REG_UCMD_VECTOR_SATP/4]==satp && m->regs[GPU_REG_UCMD_INSTRUCTION_SATP/4]==satp);
        struct native_kernel_held_receipt held=test_joint_geometry_held(s,index,mode),wrong=held;
        wrong.gnz3[3]=contexts[1-index%2]->id;
        assert(held.gnz3[3]==context->id && native_kernel_drain_held(s,index,&wrong,retire)==-EINVAL);
        assert(s->gpu.hw.unified_owner_cookie==context->vm.owner_cookie);
        s->gpu.hw.unified_owner_cookie=contexts[1-index%2]->vm.owner_cookie;
        assert(native_kernel_drain_held(s,index,&held,retire)==-EINVAL);
        assert(!dma_fence_is_signaled(native_session_record(s,index)->hardware));
        s->gpu.hw.unified_owner_cookie=context->vm.owner_cookie;
        assert(!native_kernel_drain_held(s,index,&held,retire));
        if(index>=1)assert(s->gpu.hw.last_fault.owner_cookie==contexts[1]->vm.owner_cookie);
        struct drm_opengpu_context_reset query={.context_id=context->id};
        assert(!native_mmio_context_reset_ioctl(&s->drm,&query,&s->file) && !query.status);
        if(index+1<records)assert(native_kernel_capture(s,index+1,capture,1000000,16)==-EBUSY);
        struct native_kernel_observed_receipt observed=test_observed(held);
        assert(!native_kernel_observe_retired(s,index,&observed));
        const struct dma_fence *f=&native_session_record(s,index)->job->base.s_fence->finished;
        assert(f->signaled && f->error==(index==1 ? -EIO : 0));
    }
    assert(!native_kernel_begin_cleanup(s,session));
    for(unsigned index=0;index<records;++index)assert(!native_kernel_finish_observed(s,index));
    test_alternate_context_cleanup(s,session);
    const unsigned vm_flushes=test_context_flushes,final_flushes=test_final_flushes;
    assert(!native_kernel_end_cleanup(s));
    assert(test_context_flushes==vm_flushes+2 && test_final_flushes==final_flushes+1);
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
    puts("joint geometry context switch: separate SATP, fault, fence and ASID cleanup PASS (CPU peer)");
}
static void test_joint_geometry_cancel(const char *directory,enum native_joint_abort_source source)
{
    const int reason=source==NATIVE_JOINT_ADMIN?-ECANCELED:-ETIMEDOUT;
    const u32 owner=reason==-ETIMEDOUT?OPENGPU_CONTEXT_RESET_GUILTY:OPENGPU_CONTEXT_RESET_UNKNOWN;
    const u32 peer=reason==-ETIMEDOUT?OPENGPU_CONTEXT_RESET_INNOCENT:OPENGPU_CONTEXT_RESET_UNKNOWN;
    struct native_kernel_session *s=test_joint_geometry_session();
    assert(s->gpu.hw.capabilities&GPU_CAP_UNIFIED_RESET);
    assert(!native_kernel_session_add_context(s,s->context.id+1));
    struct joint_geometry_drm_inputs inputs;
    struct native_kernel_record *record=test_joint_geometry_submit_record(s,0,0,&inputs);
    char memory[4096],capture[4096],request[4096],retire[4096],cleanup[4096];
    test_path(memory,sizeof(memory),directory,"joint-geometry-cancel.memory");
    test_path(capture,sizeof(capture),directory,"joint-geometry-cancel.capture");
    test_path(request,sizeof(request),directory,"joint-geometry-cancel.request");
    test_path(retire,sizeof(retire),directory,"joint-geometry-cancel.retire");
    test_path(cleanup,sizeof(cleanup),directory,"joint-geometry-cancel-cleanup");assert(!mkdir(cleanup,0700));
    assert(!native_kernel_export_memory(s,memory));
    assert(!native_kernel_capture_joint_cancel(s,0,capture,1000000,16));
    assert(record->joint_source_cancel);
    struct native_kernel_reset_receipt held={
        .command_id=s->gpu.hw.unified_command_id,
        .status=GPU_UCMD_STATUS_READY|GPU_UCMD_STATUS_VM_BUSY,
        .irq=GPU_IRQ_ENABLE,
    };
    struct native_kernel_reset_receipt wrong=held;
    wrong.external_drained=1;
    assert(native_kernel_abort_joint(s,&wrong,request,source)==-EINVAL);
    s->gpu.hw.unified_owner_cookie=s->alternate_context.vm.owner_cookie;
    assert(native_kernel_abort_joint(s,&held,request,source)==-EINVAL);
    assert(!record->hardware->signaled && !s->gpu.hw.reset_pending);
    s->gpu.hw.unified_owner_cookie=s->context.vm.owner_cookie;
    assert(native_kernel_abort_joint(s,&held,request,(enum native_joint_abort_source)-1)==-EINVAL);
    if(reason==-ETIMEDOUT){
        const unsigned long armed=s->gpu.hw.timeout_work.delay;
        assert(armed==msecs_to_jiffies(OPENGPU_DRAW_WAIT_MS));
        s->gpu.hw.timeout_work.delay=0;
        assert(native_kernel_abort_joint(s,&held,request,source)==-EINVAL);
        assert(!record->hardware->signaled && !s->gpu.hw.reset_pending);
        s->gpu.hw.timeout_work.delay=armed;
    }
    assert(!native_kernel_abort_joint(s,&held,request,source));
    assert(!s->gpu.hw.timeout_work.delay);
    assert(native_kernel_abort_joint(s,&held,request,source)==-EINVAL);
    if(source==NATIVE_JOINT_SCHEDULER){
        /* A late command timer cannot reissue the scheduler's reset. */
        const u64 sequence=s->gpu.hw.last_fault.sequence;
        const size_t count=native_mmio_state(&s->gpu)->count;
        opengpu_timeout_work(&s->gpu.hw.timeout_work);
        assert(s->gpu.hw.last_fault.sequence==sequence && native_mmio_state(&s->gpu)->count==count);
    }
    assert(s->gpu.hw.reset_pending && dma_fence_is_signaled(record->hardware) &&
        record->hardware->error==reason && !s->gpu.hw.joint_geometry_pending_completion);
    /* Only a timeout assigns guilt. The owner can poll while reset is
     * draining without consuming the peer's notification. */
    assert(s->gpu.hw.last_fault.owner_cookie==s->context.vm.owner_cookie);
    struct drm_opengpu_context_reset query={.context_id=s->alternate_context.id+1};
    assert(native_mmio_context_reset_ioctl(&s->drm,&query,&s->file)==-ENOENT);
    query.context_id=s->context.id;
    assert(!native_mmio_context_reset_ioctl(&s->drm,&query,&s->file));
    assert(query.status==owner && s->gpu.hw.reset_pending);
    assert(native_mmio_context_reset_ioctl(&s->drm,&query,&s->file)==-EINVAL);
    query.status=0;
    assert(!native_mmio_context_reset_ioctl(&s->drm,&query,&s->file) && !query.status);
    assert(s->context.vm.reset_lost && s->alternate_context.vm.reset_status==peer);
    struct native_kernel_reset_receipt ack=held;
    ack.status=GPU_UCMD_STATUS_READY;
    ack.irq=GPU_IRQ_ENABLE|GPU_IRQ_PENDING;ack.irq_asserted=1;ack.external_drained=1;
    s->gpu.hw.last_fault.error=reason==-ETIMEDOUT?-ECANCELED:-ETIMEDOUT;
    assert(native_kernel_drain_joint_reset(s,&ack,retire)==-EINVAL);
    s->gpu.hw.last_fault.error=reason;
    assert(!native_kernel_drain_joint_reset(s,&ack,retire));
    struct native_kernel_reset_receipt retired=ack;
    retired.irq=GPU_IRQ_ENABLE;retired.irq_asserted=0;
    assert(!native_kernel_observe_joint_reset_retired(s,&retired));
    assert(record->job->base.s_fence->finished.signaled && record->job->base.s_fence->finished.error==reason);
    query.context_id=s->alternate_context.id;
    assert(!native_mmio_context_reset_ioctl(&s->drm,&query,&s->file));
    assert(query.status==peer && !s->gpu.hw.reset_pending);
    query.status=0;
    assert(!native_mmio_context_reset_ioctl(&s->drm,&query,&s->file) && !query.status);
    assert(!native_kernel_begin_cleanup(s,cleanup));
    assert(!native_kernel_finish_observed(s,0));
    assert(!native_kernel_end_cleanup(s));
    assert(!s->gpu.hw.reset_contexts);
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
}
#define opengpu_hw_feedback_submit_locked test_feedback_submit_locked
#define opengpu_hw_fence_wait native_mmio_fence_wait
#include "native_mmio_feedback_submit_under_test.inc"
#undef opengpu_hw_fence_wait
#undef opengpu_hw_feedback_submit_locked

#include "../opengpu_visibility_query_features.h"
#include "native_mmio_visibility_command_under_test.inc"
#define opengpu_hw_fence_wait native_mmio_fence_wait
#include "native_mmio_visibility_submit_under_test.inc"
#undef opengpu_hw_fence_wait

static u32 visibility_address = 0xffffffc0u;
static u32 visibility_root = 0x80c71000u;

static void test_visibility_peer(struct native_mmio_state *m)
{
    const u32 *regs = m->regs;
    const u32 opcode = regs[GPU_REG_UCMD_OPCODE / 4];
    const bool end = opcode == GPU_UCMD_OP_QUERY_END;

    assert(opcode == GPU_UCMD_OP_QUERY_BEGIN || end);
    const u64 limit = (u64)visibility_address + OPENGPU_QUERY_RECORD_BYTES;
    assert(regs[GPU_REG_UCMD_SOURCE / 4] == visibility_address);
    assert(regs[GPU_REG_UCMD_DESTINATION / 4] == (u32)limit);
    assert(regs[GPU_REG_UCMD_PATTERN / 4] == ((limit >> 32) | (1u << OPENGPU_QUERY_COUNTED_PATTERN_BIT)));
    assert(regs[GPU_REG_UCMD_BYTES / 4] == OPENGPU_QUERY_RECORD_BYTES);
    assert(regs[GPU_REG_UCMD_WIDTH / 4] == 7 && regs[GPU_REG_UCMD_HEIGHT / 4] == 11);
    assert(regs[GPU_REG_UCMD_VECTOR_SATP / 4] == visibility_root);
    assert(regs[GPU_REG_UCMD_INSTRUCTION_SATP / 4] == regs[GPU_REG_UCMD_VECTOR_SATP / 4]);
    assert(!regs[GPU_REG_UCMD_FLAGS / 4]);

    m->regs[GPU_REG_UCMD_STATUS / 4] = GPU_UCMD_STATUS_COMPLETION | GPU_UCMD_STATUS_VM_BUSY;
    m->regs[GPU_REG_UCMD_COMPLETION / 4] = regs[GPU_REG_UCMD_ID / 4] |
        ((opcode & 7u) << 8) | (1u << OPENGPU_QUERY_OPCODE_HIGH_BIT) | (1u << 15);
    m->regs[GPU_REG_UCMD_COMPLETION_BYTES_LO / 4] = end ? 2 : 0;
    m->regs[GPU_REG_UCMD_COMPLETION_BYTES_HI / 4] = 0;
}

static u32 test_visibility_read_reg(void *context, u32 address)
{
    return opengpu_reg_read(context, address);
}

static void test_visibility_submission(void)
{
    const u32 capabilities[] = {
        OPENGPU_QUERY_CAPABILITY_MAGIC, OPENGPU_QUERY_CAPABILITY_WORDS,
        OPENGPU_QUERY_CAPABILITY_OPCODES, OPENGPU_QUERY_RECORD_MAGIC,
        OPENGPU_QUERY_RECORD_BYTES, OPENGPU_QUERY_ACTIVE_CONTEXTS,
        OPENGPU_QUERY_CAPABILITY_COMPLETION_FORMAT,
        OPENGPU_QUERY_EXACT | OPENGPU_QUERY_CONSERVATIVE | OPENGPU_QUERY_BOUNDED_RECORD |
        OPENGPU_QUERY_CONTEXT_ROOT_COOKIE | OPENGPU_QUERY_ORDERED_PUBLICATION | OPENGPU_QUERY_COUNTED,
    };
    struct opengpu_device gpu = {.hw.capabilities = GPU_CAP_UNIFIED_COMMANDS |
        GPU_CAP_PROTECTED_VM_STATE | GPU_CAP_UNIFIED_RESET};
    const struct opengpu_vm vm = {.enabled = true, .asid = 3, .root.dma = 0x71000000};
    const struct opengpu_visibility_command command = {
        .address = 0xffffffc0u, .context = 7, .cookie = 11,
        .target = OPENGPU_VISIBILITY_QUERY_SAMPLES_PASSED,
    };
    struct native_mmio_state *m = native_mmio_state(&gpu);
    bool accepted;
    u32 root;

    gpu.mmu.enabled = true;
    mutex_lock(&gpu.hw.submit_lock);
    assert(opengpu_hw_visibility_query_locked(&gpu, &vm, &command,
        GPU_UCMD_OP_QUERY_BEGIN, &accepted, &root) == -EOPNOTSUPP && !accepted);
    memcpy(&m->regs[OPENGPU_QUERY_CAPABILITIES / 4], capabilities, sizeof(capabilities));
    assert(opengpu_read_visibility_query_features(true, gpu.hw.capabilities, sizeof(m->regs),
        &gpu, test_visibility_read_reg, &gpu.hw.native_visibility_features));
    assert(gpu.hw.native_visibility_features == capabilities[OPENGPU_QUERY_CAPABILITY_FEATURES_WORD]);
    gpu.hw.native_visibility_features &= ~OPENGPU_QUERY_COUNTED;
    assert(opengpu_hw_visibility_query_locked(&gpu, &vm, &command,
        GPU_UCMD_OP_QUERY_BEGIN, &accepted, &root) == -EOPNOTSUPP && !accepted);
    assert(opengpu_read_visibility_query_features(true, gpu.hw.capabilities, sizeof(m->regs),
        &gpu, test_visibility_read_reg, &gpu.hw.native_visibility_features));
    for (u32 opcode = GPU_UCMD_OP_QUERY_BEGIN; opcode <= GPU_UCMD_OP_QUERY_END; ++opcode) {
        assert(!opengpu_hw_visibility_query_locked(&gpu, &vm, &command, opcode, &accepted, &root));
        assert(accepted && root == 0x80c71000u && !gpu.hw.unified_fence);
    }
    assert(m->pops == 2 && !m->native_submissions);
    mutex_unlock(&gpu.hw.submit_lock);
    free(m->actions);
    free(m);
    puts("GQV1 production MMIO: counted BEGIN and END staged and retired by CPU peer");
}

static void export_mapped_visibility(const char *directory)
{
    struct native_kernel_session *session = native_kernel_session_create(7);
    assert(session);
    struct opengpu_device *gpu = &session->gpu;
    struct opengpu_vm *vm = &session->context.vm;
    struct native_mmio_state *m = native_mmio_state(gpu);
    struct opengpu_snapshot_lease lease = {0};
    struct opengpu_buffer page = {0};
    dma_addr_t address;
    bool accepted;
    u32 root;
    char path[4096];

    gpu->hw.capabilities |= GPU_CAP_UNIFIED_RESET;
    gpu->hw.native_visibility_features = OPENGPU_QUERY_COUNTED;
    assert(!opengpu_buffer_alloc(gpu, &page, OPENGPU_MMU_PAGE_SIZE));
    memset(page.cpu, 0xa5, OPENGPU_MMU_PAGE_SIZE);
    mutex_lock(&gpu->hw.submit_lock);
    assert(!opengpu_mmu_feedback_acquire_locked(gpu, &lease, vm, page.dma));
    mutex_unlock(&gpu->hw.submit_lock);
    assert(!opengpu_mmu_vm_map_feedback_anywhere(gpu, vm, page.dma, &address));

    test_path(path, sizeof(path), directory, "visibility.memory");
    assert(!native_mmio_export_buffers(path, 0));
    visibility_address = address;
    visibility_root = GPU_SATP_ENABLE | (vm->asid << GPU_SATP_ASID_SHIFT) | (vm->root.dma >> 12);
    const struct opengpu_visibility_command command = {
        .address = address, .context = session->context.id, .cookie = 11,
        .target = OPENGPU_VISIBILITY_QUERY_SAMPLES_PASSED,
    };
    const size_t first = m->count;
    mutex_lock(&gpu->hw.submit_lock);
    assert(!opengpu_hw_visibility_query_locked(gpu, vm, &command, GPU_UCMD_OP_QUERY_BEGIN, &accepted, &root));
    assert(accepted && root == visibility_root);
    const size_t after_begin = m->count;
    assert(!opengpu_hw_visibility_query_locked(gpu, vm, &command, GPU_UCMD_OP_QUERY_END, &accepted, &root));
    assert(accepted && root == visibility_root);
    mutex_unlock(&gpu->hw.submit_lock);

    test_path(path, sizeof(path), directory, "visibility.actions");
    FILE *wire = fopen(path, "wb");
    assert(wire && fwrite("OGVQACT3", 1, 8, wire) == 8);
    assert(!native_mmio_le(wire, page.dma, 8) && !native_mmio_le(wire, root, 4));
    assert(!native_mmio_le(wire, after_begin - first, 4));
    assert(!native_mmio_le(wire, m->count - after_begin, 4));
    assert(!native_mmio_actions(wire, m, first) && !fclose(wire));

    assert(!opengpu_mmu_snapshot_unmap(gpu, &lease));
    mutex_lock(&gpu->hw.submit_lock);
    assert(!opengpu_mmu_snapshot_release_locked(gpu, &lease));
    mutex_unlock(&gpu->hw.submit_lock);
    opengpu_buffer_free(gpu, &page);
    assert(!native_kernel_session_destroy(session) && !live_allocations && !fixture_buffers);
}

static u32 feedback_status, feedback_data_high, feedback_id_delta;
static unsigned feedback_kicks;

static void test_feedback_peer(struct native_mmio_state *m)
{
    u32 id = m->regs[GPU_REG_UCMD_ID / 4];

    assert(m->regs[GPU_REG_UCMD_OPCODE / 4] == 12 && !m->regs[GPU_REG_UCMD_FLAGS / 4]);
    assert(m->regs[GPU_REG_UCMD_SOURCE / 4] == 0xfffffe00u &&
           !m->regs[GPU_REG_UCMD_DESTINATION / 4] && m->regs[GPU_REG_UCMD_PATTERN / 4] == 1);
    assert(m->regs[GPU_REG_UCMD_BYTES / 4] == 512 &&
           m->regs[GPU_REG_UCMD_WIDTH / 4] == 7 && m->regs[GPU_REG_UCMD_HEIGHT / 4] == 11 &&
           m->regs[GPU_REG_UCMD_SOURCE_STRIDE / 4] == 19);
    assert(m->regs[GPU_REG_UCMD_VECTOR_SATP / 4] == 0x80c71000u);
    m->regs[GPU_REG_UCMD_STATUS / 4] = GPU_UCMD_STATUS_COMPLETION | GPU_UCMD_STATUS_VM_BUSY;
    m->regs[GPU_REG_UCMD_COMPLETION / 4] = (id ^ feedback_id_delta) | 0x10400u |
        (feedback_status << 11) | (feedback_status ? 0u : 0x8000u);
    m->regs[GPU_REG_UCMD_COMPLETION_BYTES_LO / 4] = 7;
    m->regs[GPU_REG_UCMD_COMPLETION_BYTES_HI / 4] = feedback_data_high;
    ++feedback_kicks;
}

static void test_feedback_completion(void)
{
    const u32 caps[] = {0x47464301, 8, 0x1003010c, 0x47544601, 512, 0x04400408, 69, 255};
    struct opengpu_device gpu = {.hw.capabilities = GPU_CAP_UNIFIED_COMMANDS |
        GPU_CAP_PROTECTED_VM_STATE | GPU_CAP_UNIFIED_RESET};
    const struct opengpu_vm vm = {.enabled = true, .asid = 3, .root.dma = 0x71000000};
    const struct opengpu_feedback_command command = {
        .address = 0xfffffe00u, .limit_hi = 1, .bytes = 512,
        .context = 7, .cookie = 11, .program = 19, .expected_flags = 7,
    };
    struct native_mmio_state *m = native_mmio_state(&gpu);
    bool accepted;

    gpu.mmu.enabled = true;
    mutex_lock(&gpu.hw.submit_lock);
    assert(test_feedback_submit_locked(&gpu, &vm, &command, &accepted) == -EOPNOTSUPP);
    assert(!accepted && !feedback_kicks);
    memcpy(&m->regs[0x260 / 4], caps, sizeof(caps));
    assert(!test_feedback_submit_locked(&gpu, &vm, &command, &accepted));
    assert(accepted && feedback_kicks == 1 && m->pops == 1 && !gpu.hw.unified_fence);
    feedback_data_high = 1;
    assert(test_feedback_submit_locked(&gpu, &vm, &command, &accepted) == -EIO);
    assert(accepted && m->pops == 2 &&
        gpu.hw.last_fault.flags == (OPENGPU_FAULT_VALID | OPENGPU_FAULT_BYTES_MISMATCH));
    feedback_data_high = 0;
    feedback_id_delta = 2;
    assert(test_feedback_submit_locked(&gpu, &vm, &command, &accepted) == -EIO);
    assert(accepted && m->pops == 3 &&
        gpu.hw.last_fault.flags == (OPENGPU_FAULT_VALID | OPENGPU_FAULT_COMMAND_ID_MISMATCH));
    feedback_id_delta = 0;
    feedback_status = 6;
    assert(test_feedback_submit_locked(&gpu, &vm, &command, &accepted) == -ENOSPC);
    assert(accepted && m->pops == 4 &&
        gpu.hw.last_fault.flags == (OPENGPU_FAULT_VALID | OPENGPU_FAULT_COMPLETION_ERROR));
    mutex_unlock(&gpu.hw.submit_lock);
    free(m->actions);
    free(m);
    puts("GTF1 production MMIO: exact staged scope, capability rejection, 64-bit ACK, stale command and control error PASS");
}

static struct native_kernel_record *feedback_capture_record;
static struct drm_gem_object *feedback_capture_target;
static unsigned feedback_draw_steps[5], feedback_draw_step;
static bool feedback_draw_discard, feedback_draw_fault;

static void test_feedback_control_step(struct opengpu_device *gpu, unsigned action)
{
    if (!feedback_capture_record)
        return;
    struct opengpu_sched_job *job = feedback_capture_record->job;

    assert(gpu == job->gpu && feedback_draw_step < 5);
    assert(feedback_capture_target->resv->write == &job->base.s_fence->finished &&
        !dma_fence_is_signaled(feedback_capture_target->resv->write));
    if (action == OPENGPU_TF_ACTION_PAUSE || action == OPENGPU_TF_ACTION_EVICT) {
        assert(!gpu->hw.unified_fence && !gpu->hw.native_pending_owner);
        if (job->joint_geometry_report)
            assert(job->joint_geometry_report->valid);
    }
    feedback_draw_steps[feedback_draw_step++] = action;
}

static void test_feedback_draw_peer(struct opengpu_device *gpu)
{
    struct native_mmio_state *m = native_mmio_state(gpu);
    const struct native_draw_job *joint =
        container_of(feedback_capture_record->job, struct native_draw_job, job);
    const struct opengpu_native_feedback_source *source = &joint->feedback->source;
    assert(feedback_live && gpu->hw.feedback_owner == joint->job.native_owner);
    assert(m->regs[GPU_REG_UCMD_FLAGS / 4] == (GPU_UCMD_FLAG_FEEDBACK_CAPTURE |
        (feedback_draw_discard ? GPU_UCMD_FLAG_RASTER_DISCARD : 0)));
    if (joint->job.type == OPENGPU_SCHED_NATIVE_BINNED) {
        const struct native_kernel_held_receipt held = test_held(running, feedback_capture_record->index);

        assert(m->regs[GPU_REG_UCMD_WIDTH / 4] == joint->job.context->id &&
            m->regs[GPU_REG_UCMD_HEIGHT / 4] == source->program &&
            m->regs[GPU_REG_UCMD_SOURCE_STRIDE / 4] == source->cookie);
        for (unsigned i = 0; i < 12; ++i)
            m->regs[0x180 / 4 + i] = held.gnx[i];
        if (feedback_draw_fault)
            m->regs[0x180 / 4 + 6] ^= 1;
        m->regs[GPU_REG_UCMD_COMPLETION_BYTES_LO / 4] = (u32)held.append_read_bytes;
        m->regs[GPU_REG_UCMD_COMPLETION_BYTES_HI / 4] = (u32)(held.append_read_bytes >> 32);
        test_feedback_control_step(gpu, GPU_UCMD_OP_NATIVE_BINNED_RENDER);
        test_pair_completion(gpu, held.completion, NULL);
    } else {
        const struct native_kernel_held_receipt held = test_joint_geometry_held(running,
            feedback_capture_record->index, feedback_draw_fault ? NATIVE_JOINT_WRITE_FAULT : NATIVE_JOINT_RENDER);

        assert(m->regs[GPU_REG_UCMD_GRID_X / 4] == source->program &&
            m->regs[GPU_REG_UCMD_GRID_Y / 4] == source->cookie &&
            m->regs[GPU_REG_UCMD_HEIGHT / 4] == joint->job.context->id);
        test_feedback_control_step(gpu, GPU_UCMD_OP_TESSELLATION);
        test_pair_completion(gpu, held.completion, &held);
    }
}

static int test_feedback_control(struct native_kernel_session *s, u32 operation, u32 id,
    struct drm_opengpu_joint_feedback *command)
{
    command->version = OPENGPU_JOINT_FEEDBACK_VERSION;
    command->context_id = s->context.id;
    command->operation = operation;
    command->feedback_id = id;
    return opengpu_joint_feedback_ioctl(&s->drm, command, &s->file);
}

static void test_feedback_draw(struct native_kernel_session *s, struct joint_geometry_drm_inputs *inputs,
    struct native_original *target, unsigned primitives, bool discard, bool restore, bool fault)
{
    const unsigned first[] = {OPENGPU_TF_ACTION_BEGIN, GPU_UCMD_OP_TESSELLATION,
        OPENGPU_TF_ACTION_PAUSE, OPENGPU_TF_ACTION_EVICT};
    const unsigned append[] = {OPENGPU_TF_ACTION_RESTORE, OPENGPU_TF_ACTION_RESUME,
        GPU_UCMD_OP_TESSELLATION, OPENGPU_TF_ACTION_PAUSE, OPENGPU_TF_ACTION_EVICT};
    const unsigned *expected = restore ? append : first;
    unsigned count = fault ? 3 : restore ? 5 : 4;
    struct drm_opengpu_joint_feedback query = {0};
    struct drm_opengpu_submit_tessellation_joint_geometry *request = &inputs->request;

    request->feedback_flags = discard ? OPENGPU_TESS_JOINT_GEOMETRY_FEEDBACK_DISCARD : 0;
    int ret = native_kernel_submit_joint_geometry(s, request, NULL, NULL);
    if (ret)
        fprintf(stderr, "GJP4 capture submit failed (%d, restore=%u, fault=%u)\n", ret, restore, fault);
    assert(!ret);
    struct native_kernel_record *record = native_session_record(s, s->record_count - 1);
    assert(record && record->job && record->job->joint_feedback);
    assert(!s->sync[2].fence->signaled && s->sync[2].fence == target->resv.write && target->refs == 3);
    assert(test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_QUERY, request->feedback_id, &query) == -ETIMEDOUT);
    const struct snapshot_feedback *binding = record->job->native_owner->feedback;
    assert(binding && binding->capture.buffers == 2);
    for (unsigned i = 0; i < 2; i++) {
        const struct snapshot_resource *view = snapshot_resource_find(record->job->native_owner,
            binding->capture.targets[i].resource);
        assert(view && view->maps->mapped && view->maps->writable && view->maps->physical == target->gem.dma_addr);
        assert(binding->capture.targets[i].offset == 64 + 16 * i && binding->capture.targets[i].bytes == 16);
    }
    feedback_capture_record = record;
    feedback_capture_target = &target->gem.base;
    feedback_draw_step = 0;
    feedback_draw_discard = discard;
    feedback_draw_fault = fault;
    feedback_primitives = primitives;
    unsigned resets = feedback_resets;
    struct dma_fence *hardware = opengpu_protected_tessellation_job_run(record->job);
    feedback_capture_record = NULL;
    feedback_capture_target = NULL;
    assert(feedback_draw_step == count && !memcmp(feedback_draw_steps, expected, count * sizeof(*expected)));
    assert(!feedback_live && !s->gpu.hw.feedback_owner && feedback_resets == resets + fault);
    assert(!s->sync[2].fence->signaled);
    if (fault)
        assert(IS_ERR(hardware) && PTR_ERR(hardware) == -EIO);
    else {
        assert(!IS_ERR(hardware) && hardware->signaled && !hardware->error);
        dma_fence_put(hardware);
    }
    assert(!native_kernel_retire(s, 0, fault ? -EIO : 0));
    assert(target->refs == 2 && !s->gpu.mmu.snapshot_leases);
    assert(test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_QUERY, request->feedback_id, &query) ==
        (fault ? -EIO : 0));
    if (!fault)
        assert(query.primitives == primitives && query.vertices == primitives &&
            query.offsets[0] == 4 * primitives && query.offsets[1] == 4 * primitives &&
            query.state == OPENGPU_JOINT_FEEDBACK_ACTIVE);
}

static void test_feedback_drm_capture(void)
{
    struct native_kernel_profile_word words[100], registers[5];
    native_test_joint_geometry_profile_words(words, registers);
    registers[1].value |= GPU_CAP_UNIFIED_RESET;
    struct native_kernel_profile *profile = native_kernel_joint_geometry_profile_create(words, 100, registers, 5);
    assert(profile);
    struct native_kernel_session *s = native_kernel_session_create_profile(17, profile);
    assert(s);
    native_kernel_profile_destroy(profile);
    struct drm_opengpu_joint_feedback command = {0};
    assert(test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_CREATE, 0, &command) == -EOPNOTSUPP);
    assert(!native_kernel_session_destroy(s));
    for (unsigned i = 0; i < 100; i++) {
        if (words[i].address == 0x600)
            words[i].value = 0x474a5004;
        if (words[i].address == 0x604)
            words[i].value = 0x807cff;
    }
    profile = native_kernel_joint_geometry_profile_create(words, 100, registers, 5);
    assert(profile && profile->joint_geometry.transform_feedback);
    s = native_kernel_session_create_profile(17, profile);
    assert(s);
    native_kernel_profile_destroy(profile);
    test_next_handle = 0;
    u32 code = test_gem(s, 4096).handle, defaults = test_gem(s, 4096).handle;
    u32 output = test_gem(s, 4096).handle;
    struct native_original *target = original_handle(s, output);
    word(original_handle(s, code)->gem.vaddr, 0, 0x30500073);
    word(original_handle(s, defaults)->gem.vaddr, 4, 0x11223344);
    struct joint_geometry_drm_inputs inputs;
    joint_geometry_drm_inputs_init(s, &inputs, s->context.id, 1, code, defaults);
    struct drm_opengpu_joint_feedback_layout layout = {
        .program = inputs.geometry.program, .kind = 0, .buffers = 2,
        .targets = {{64, defaults, 16}, {80, output, 16}},
        .components = {1, 1}, .selectors = {0, 0, 0, 0, 3},
    };
    struct drm_opengpu_submit_tessellation_joint_geometry *request = &inputs.request;
    request->joint.version = OPENGPU_TESS_JOINT_GEOMETRY_FEEDBACK_VERSION;
    /* A writer rounded to the original default-uniform cache line is illegal. */
    layout.targets[0].offset = 60;
    command.layout = (uintptr_t)&layout;
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_CREATE, 0, &command));
    request->feedback_id = command.feedback_id;
    command.layout = 0;
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_BEGIN, request->feedback_id, &command));
    assert(native_kernel_submit_joint_geometry(s, request, NULL, NULL) == -EINVAL &&
        !s->sync[2].fence && request->joint.fence_seqno == 0xfeed);
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_DESTROY, request->feedback_id, &command));

    layout.targets[0].handle = output;
    layout.targets[0].offset = 64;
    command.layout = (uintptr_t)&layout;
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_CREATE, 0, &command));
    request->feedback_id = command.feedback_id;
    command.layout = 0;
    assert(!native_kernel_original_close(s, output) && target->refs == 2);
    assert(native_kernel_submit_joint_geometry(s, request, NULL, NULL) == -EINVAL);
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_BEGIN, request->feedback_id, &command));
    target->resv.read = calloc(1, sizeof(*target->resv.read));
    assert(target->resv.read);
    target->resv.read->refs = 1;
    assert(native_kernel_submit_joint_geometry(s, request, NULL, NULL) == -ETIMEDOUT &&
        !s->sync[2].fence && target->refs == 2);
    target->resv.read->signaled = true;
    test_feedback_draw(s, &inputs, target, 2, true, false, false);
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_PAUSE, request->feedback_id, &command));
    assert(native_kernel_submit_joint_geometry(s, request, NULL, NULL) == -EINVAL);
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_RESUME, request->feedback_id, &command));
    test_feedback_draw(s, &inputs, target, 4, false, true, false);
    test_feedback_draw(s, &inputs, target, 4, false, true, true);
    assert(s->context.feedback_objects->checkpoint.primitives == 4);
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_END, request->feedback_id, &command));
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_BEGIN, request->feedback_id, &command));
    /* The failed frame is still a failed producer. Keep the same feedback
     * GEM and GS program, with a fresh set of frame and scratch bindings. */
    assert(native_kernel_submit_joint_geometry(s, request, NULL, NULL) == -EIO);
    struct drm_opengpu_native_program_view program = inputs.geometry.program;
    u32 feedback_id = request->feedback_id;
    joint_geometry_drm_inputs_init(s, &inputs, s->context.id, 1, code, defaults);
    inputs.geometry.program = program;
    request->joint.version = OPENGPU_TESS_JOINT_GEOMETRY_FEEDBACK_VERSION;
    request->feedback_id = feedback_id;
    test_feedback_draw(s, &inputs, target, 1, false, false, false);
    unsigned submissions = feedback_submissions;
    assert(!native_kernel_submit_joint_geometry(s, request, NULL, NULL));
    assert(!native_kernel_retire(s, 0, -ECANCELED));
    assert(test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_QUERY, request->feedback_id, &command) ==
        -ECANCELED);
    assert(feedback_submissions == submissions && s->context.feedback_objects->checkpoint.primitives == 1);
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_DESTROY, request->feedback_id, &command));
    assert(!target->refs && !s->context.feedback_objects);
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
    puts("GJP4 feedback DRM: original GEM lifetime, ordering, append, discard, cancellation and fault reuse PASS (CPU peer)");
}

static void test_combined_geometry_sample_words(struct native_kernel_profile_word words[116],
    struct native_kernel_profile_word registers[5], unsigned geometry_version)
{
    struct native_kernel_profile_word base[96];
    native_test_profile_words(base,registers);
    native_test_joint_geometry_profile_words(words,registers);
    memmove(words+80,words+72,24*sizeof(*words));
    memcpy(words+72,base+72,8*sizeof(*words));
    const u32 samples[]={OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_MAGIC,
        OPENGPU_NATIVE_SAMPLE_TRANSPORT_WORDS, OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_VERSION,
        OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_FEATURES, OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_INPUT_VERSIONS,
        OPENGPU_NATIVE_SAMPLE_TRANSPORT_LIMITS, OPENGPU_NATIVE_SAMPLE_TRANSPORT_OUTPUT_CONTROL_MASK,
        OPENGPU_NATIVE_SAMPLE_TRANSPORT_SAMPLE_MODES};
    for (unsigned i=0;i<8;++i)
        words[104+i]=(struct native_kernel_profile_word){OPENGPU_NATIVE_SAMPLE_TRANSPORT_CAPABILITIES+4*i,samples[i]};
    for (unsigned i=0;i<4;++i)
        words[112+i]=(struct native_kernel_profile_word){OPENGPU_JOINT_GEOMETRY_PROFILE_BASE+4*i,
            opengpu_tessellation_joint_geometry_profile_word(geometry_version,true,i)};
    words[2].value=OPENGPU_NATIVE_SAMPLE_JOINT_GEOMETRY_FLAGS;
    registers[1].value|=GPU_CAP_UNIFIED_RESET;
}

static void test_combined_geometry_sample_profile(void)
{
    struct native_kernel_profile_word words[116], registers[5];
    test_combined_geometry_sample_words(words, registers, OPENGPU_JOINT_GEOMETRY_PROFILE_CHECKED_TEXTURE_VERSION);
    struct native_kernel_profile *profile=native_kernel_joint_geometry_profile_create(words,116,registers,5);
    assert(profile && profile->joint_geometry.checked_textures && profile->joint_geometry.advanced_blend);
    u64 value;
    for (unsigned i=0;i<OPENGPU_PARAM_NATIVE_SAMPLE_WORDS;++i) {
        assert(!native_kernel_profile_query(profile,OPENGPU_PARAM_NATIVE_SAMPLE_BASE+i,&value));
        const struct native_kernel_profile_word expected=i<112 ? words[i] : registers[i-112];
        assert(expected.address==opengpu_native_sample_discovery_register(i) && value==expected.value);
    }
    struct native_kernel_session *session=native_kernel_session_create_profile(17,profile);
    assert(session && session->gpu.hw.native_sample_transport && session->gpu.hw.native_layered_transport &&
        session->gpu.hw.joint_geometry.available);
    assert(!native_kernel_session_destroy(session));
    native_kernel_profile_destroy(profile);
    words[107].value^=1;
    assert(!native_kernel_joint_geometry_profile_create(words,116,registers,5));
    words[107].value^=1;
    words[14].value=1024;
    assert(!native_kernel_joint_geometry_profile_create(words,116,registers,5));
}

static void test_native_binned_feedback(void)
{
    struct native_kernel_profile_word words[116], registers[5];
    test_combined_geometry_sample_words(words, registers, OPENGPU_JOINT_GEOMETRY_PROFILE_SAMPLE_INPUT_VERSION);
    struct native_kernel_profile *profile = native_kernel_joint_geometry_profile_create(words, 116, registers, 5);
    assert(profile && profile->joint_geometry.transform_feedback);
    struct native_kernel_session *s = native_kernel_session_create_profile(17, profile);
    assert(s && s->gpu.hw.native_layered_transport && s->gpu.hw.native_sample_transport);
    native_kernel_profile_destroy(profile);

    u32 code = test_gem(s, 4096).handle, defaults = test_gem(s, 4096).handle;
    u32 output = test_gem(s, 4096).handle;
    struct native_original *target = original_handle(s, output);
    word(original_handle(s, code)->gem.vaddr, 0, 0x30500073);
    struct native_test_record input;
    test_record_init(s, &input, code, defaults);
    input.job[0] = OPENGPU_NATIVE_LAYERED_JOB_MAGIC;
    input.job[2] = OPENGPU_NATIVE_LAYERED_JOB_VERSION;
    input.job[OPENGPU_NATIVE_LAYERED_JOB_COMPLETION_WRITABLE_WORD] = 1;
    u32 *frame = input.encoded.frame.words;
    frame[0] = OPENGPU_NATIVE_LAYERED_FRAME_MAGIC;
    frame[2] = OPENGPU_NATIVE_LAYERED_FRAME_VERSION;
    frame[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_VERSION_WORD] = OPENGPU_NATIVE_LAYERED_FRAME_VERSION;
    frame[OPENGPU_NATIVE_LAYERED_FRAME_LAYERED_VERSION_WORD] = 1;
    frame[OPENGPU_NATIVE_LAYERED_FRAME_LAYERED_LAYERS_WORD] = 1;
    frame[OPENGPU_NATIVE_LAYERED_FRAME_LAYERED_SOURCEPITCH0_WORD] = 256;
    struct drm_opengpu_native_layered_draw_plan plan = {.draw = input.plan};
    const struct drm_opengpu_native_completion_view completion = {
        .view = {.handle = test_gem(s, OPENGPU_NATIVE_LAYERED_COMPLETION_BYTES).handle,
            .bytes = OPENGPU_NATIVE_LAYERED_COMPLETION_BYTES},
    };
    struct drm_opengpu_native_layered_feedback capture = {.feedback_id = 1};
    input.submit.version = OPENGPU_NATIVE_LAYERED_FEEDBACK_SUBMIT_VERSION;
    input.submit.plans = (uintptr_t)&plan;
    input.submit.plan_stride = sizeof(plan);
    input.submit.reserved[0] = (uintptr_t)&completion;
    input.submit.reserved[1] = (uintptr_t)&capture;
    assert(native_kernel_submit(s, &input.submit, NULL, NULL) == -ENOENT);

    const struct drm_opengpu_joint_feedback_layout layout = {
        .program = plan.draw.vertex_program, .kind = 0, .buffers = 1,
        .flags = OPENGPU_JOINT_FEEDBACK_INTERLEAVED,
        .targets = {{.handle = output, .offset = 68, .bytes = 64}},
        .components = {1}, .selectors = {3},
    };
    struct drm_opengpu_joint_feedback control = {.layout = (uintptr_t)&layout};
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_CREATE, 0, &control));
    capture.feedback_id = control.feedback_id;
    assert(native_kernel_submit(s, &input.submit, NULL, NULL) == -EINVAL);
    control.layout = 0;
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_BEGIN, capture.feedback_id, &control));
    capture.flags = 2;
    assert(native_kernel_submit(s, &input.submit, NULL, NULL) == -EINVAL);
    capture.flags = 0;

    const u32 texture = test_gem(s, 4096).handle;
    const struct drm_opengpu_joint_texture_binding binding = {
        .stage = OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT,
        .texels = {.handle = texture, .bytes = 64},
        .view = {.format = OPENGPU_TEXTURE_FORMAT_RGBA8, .width = 1, .height = 1,
            .depth = 1, .layers = 1, .level_count = 1,
            .levels = {{.width = 1, .height = 1, .depth = 1, .layers = 1, .row_pitch = 64, .block_bytes = 4}}},
    };
    const struct drm_opengpu_joint_texture_bindings textures = {
        .bindings = (uintptr_t)&binding, .count = 1,
    };
    const unsigned first[] = {OPENGPU_TF_ACTION_BEGIN, GPU_UCMD_OP_NATIVE_BINNED_RENDER,
        OPENGPU_TF_ACTION_PAUSE, OPENGPU_TF_ACTION_EVICT};
    const unsigned later[] = {OPENGPU_TF_ACTION_RESTORE, OPENGPU_TF_ACTION_RESUME,
        GPU_UCMD_OP_NATIVE_BINNED_RENDER, OPENGPU_TF_ACTION_PAUSE, OPENGPU_TF_ACTION_EVICT};
    for (unsigned i = 0; i < 3; ++i) {
        capture.flags = i == 1 ? OPENGPU_NATIVE_LAYERED_FEEDBACK_DISCARD : 0;
        capture.textures = i ? (uintptr_t)&textures : 0;
        const bool fault = i == 2;
        unsigned count = fault ? 3 : i ? 5 : 4;
        const int submitted = native_kernel_submit(s, &input.submit, NULL, NULL);
        if (submitted)
            fprintf(stderr, "ordinary feedback draw %u rejected (%d)\n", i, submitted);
        assert(!submitted);
        struct native_kernel_record *record = native_session_record(s, s->record_count - 1);
        assert(record && record->job->joint_feedback && target->refs == 3);
        assert(test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_QUERY, capture.feedback_id, &control) == -ETIMEDOUT);
        feedback_capture_record = record;
        feedback_capture_target = &target->gem.base;
        feedback_draw_step = 0;
        feedback_draw_discard = i == 1;
        feedback_draw_fault = fault;
        feedback_primitives = i + 1;
        struct dma_fence *fence = opengpu_native_binned_job_run(record->job);
        feedback_capture_record = NULL;
        feedback_capture_target = NULL;
        assert(feedback_draw_step == count && !memcmp(feedback_draw_steps, i ? later : first, count * sizeof(*first)));
        assert(!feedback_live && !s->gpu.hw.feedback_owner);
        if (fault)
            assert(IS_ERR(fence) && PTR_ERR(fence) == -EIO);
        else {
            assert(!IS_ERR(fence) && fence->signaled && !fence->error);
            dma_fence_put(fence);
        }
        assert(!native_kernel_retire(s, 0, fault ? -EIO : 0));
        assert(target->refs == 2 && !s->gpu.mmu.snapshot_leases);
        assert(test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_QUERY, capture.feedback_id, &control) ==
            (fault ? -EIO : 0));
        assert(s->context.feedback_objects->checkpoint.primitives == (fault ? 2 : i + 1));
    }
    assert(!test_feedback_control(s, OPENGPU_JOINT_FEEDBACK_DESTROY, capture.feedback_id, &control));
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
    puts("GSS6 feedback DRM: ordinary render, texture coexistence, raster discard, append and stale retirement recovery PASS (CPU peer)");
}

int main(int argc,char **argv)
{
    assert(argc==2);char memory[4096],capture[2][4096],retire[2][4096];
    test_visibility_submission();
    export_mapped_visibility(argv[1]);
    test_feedback_completion();
    test_feedback_drm_capture();
    test_combined_geometry_sample_profile();
    test_native_binned_feedback();
    unsigned timeout;assert(!unsetenv("OPENGPU_NATIVE_HOST_TIMEOUT"));
    assert(!native_mmio_timeout_seconds(&timeout) && timeout==300);
    const char *valid[]={"1","3600","86400"};const unsigned expected[]={1,3600,86400};
    for(unsigned n=0;n<3;n++){
        assert(!setenv("OPENGPU_NATIVE_HOST_TIMEOUT",valid[n],1));
        assert(!native_mmio_timeout_seconds(&timeout) && timeout==expected[n]);
    }
    const char *invalid[]={"","0","-1","+1"," 1","1 ","1x","86401","999999999999999999999999"};
    for(unsigned n=0;n<sizeof(invalid)/sizeof(invalid[0]);n++){
        assert(!setenv("OPENGPU_NATIVE_HOST_TIMEOUT",invalid[n],1));
        assert(native_mmio_timeout_seconds(&timeout)==-EINVAL);
    }
    assert(!unsetenv("OPENGPU_NATIVE_HOST_TIMEOUT"));
    test_path(memory,sizeof(memory),argv[1],"union.memory");
    for(unsigned n=0;n<2;n++){char name[64];snprintf(name,sizeof(name),"record-%u.capture",n);
        test_path(capture[n],sizeof(capture[n]),argv[1],name);snprintf(name,sizeof(name),"record-%u.retire",n);
        test_path(retire[n],sizeof(retire[n]),argv[1],name);}
    struct native_kernel_profile_word words[96],regs[5];native_test_profile_words(words,regs);
    struct native_kernel_profile *p=native_kernel_profile_create(words,96,regs,5);assert(p);
    struct native_kernel_session *s=native_kernel_session_create_profile(7,p);assert(s);native_kernel_profile_destroy(p);
    u32 code=test_gem(s,4096).handle,defaults=test_gem(s,4096).handle;
    word(original_handle(s,code)->gem.vaddr,0,0x30500073u);
    word(original_handle(s,defaults)->gem.vaddr,4,0x11223344u);
    struct native_test_record first,second;test_record_init(s,&first,code,defaults);test_record_init(s,&second,code,defaults);
    assert(!native_kernel_submit(s,&first.submit,NULL,NULL));
    word(original_handle(s,defaults)->gem.vaddr,4,0x55667788u);
    assert(!native_kernel_submit(s,&second.submit,NULL,NULL));
    assert(test_default_word(s,0)==0x11223344 && test_default_word(s,1)==0x55667788);
    assert(native_kernel_capture(s,0,capture[0],1000000,16)==-EBUSY);
    assert(!native_kernel_export_memory(s,memory));assert(native_kernel_export_memory(s,memory)==-EBUSY);
    assert(native_kernel_capture(s,1,capture[1],1000000,16)==-EBUSY);
    assert(!native_kernel_capture(s,0,capture[0],1000000,16));
    struct native_kernel_record *a=native_session_record(s,0),*b=native_session_record(s,1);
    struct native_mmio_state *m=native_mmio_state(&s->gpu);
    assert(a && b && m->native_submissions==1 && m->invalidates && m->pops==m->invalidates);
    assert(!dma_fence_is_signaled(a->hardware) && !a->job->base.s_fence->finished.signaled);
    assert(native_kernel_capture(s,0,capture[0],1000000,16)==-EINVAL);
    assert(native_kernel_capture(s,1,capture[1],1000000,16)==-EBUSY);
    struct native_kernel_held_receipt h0=test_held(s,0),bad;
#define REJECT_HELD(statement) do {bad=h0;statement;assert(native_kernel_drain_held(s,0,&bad,retire[0])==-EINVAL);assert(!a->drained && !dma_fence_is_signaled(a->hardware));}while(0)
    REJECT_HELD(bad.record_index=1);REJECT_HELD(bad.command_id^=1);REJECT_HELD(bad.completion^=0x8000);
    REJECT_HELD(bad.gnx[0]^=1);REJECT_HELD(bad.gnx[1]=1);REJECT_HELD(bad.gnx[5]=1);
    REJECT_HELD(bad.gnx[6]^=1);REJECT_HELD(bad.gnx[7]^=1);REJECT_HELD(bad.gnx[8]^=1);
    REJECT_HELD(bad.gnx[11]=1);REJECT_HELD(bad.append_read_bytes++);
    REJECT_HELD(bad.append_read_bytes=(1ull<<33)+64);REJECT_HELD(bad.held_status=0);
    REJECT_HELD(bad.held_irq=1);REJECT_HELD(bad.held_irq_asserted=0);
#undef REJECT_HELD
    assert(!native_kernel_drain_held(s,0,&h0,retire[0]));
    assert(a->drained && dma_fence_is_signaled(a->hardware) && !a->hardware->error && !s->gpu.hw.native_pending_owner);
    assert(!a->job->base.s_fence->finished.signaled && native_kernel_capture(s,1,capture[1],1000000,16)==-EBUSY);
    struct native_kernel_observed_receipt o0=test_observed(h0),wrong=o0;wrong.held.held_legacy_status^=1;
    assert(native_kernel_observe_retired(s,0,&wrong)==-EINVAL);wrong=o0;wrong.retired_irq_asserted=1;
    assert(native_kernel_observe_retired(s,0,&wrong)==-EINVAL);wrong=o0;wrong.retired_status|=GPU_UCMD_STATUS_VM_BUSY;
    assert(native_kernel_observe_retired(s,0,&wrong)==-EINVAL);wrong=o0;wrong.external_drained=0;
    assert(native_kernel_observe_retired(s,0,&wrong)==-EINVAL);
    assert(!native_kernel_observe_retired(s,0,&o0));
    assert(a->verified && a->job->native_owner && b->job->native_owner && native_kernel_original_refcount(s,defaults)==3);
    assert(native_kernel_finish_observed(s,0)==-EBUSY);
    assert(!native_kernel_capture(s,1,capture[1],1000000,16));
    assert(test_default_word(s,0)==0x11223344 && test_default_word(s,1)==0x55667788);
    struct native_kernel_held_receipt h1=test_held(s,1);
    assert(!native_kernel_drain_held(s,1,&h1,retire[1]));
    struct native_kernel_observed_receipt o1=test_observed(h1);assert(!native_kernel_observe_retired(s,1,&o1));
    assert(native_kernel_finish_observed(s,0)==-EBUSY);
    /* A wrong sequence, a busy VM, a pending IRQ, missing external
     * drain or an executor error must quarantine the original owners. */
    for(unsigned bad=1;bad<=5;++bad)test_failed_cleanup(s,argv[1],bad);
    size_t before_cleanup=m->count;
    s->gpu.hw.reset_pending=true;
    assert(native_kernel_begin_cleanup(s,argv[1])==-EBUSY);
    s->gpu.hw.reset_pending=false;s->gpu.hw.aborting++;
    assert(native_kernel_begin_cleanup(s,argv[1])==-EBUSY);
    s->gpu.hw.aborting--;
    assert(!m->cleanup_active && !m->cleanup_directory);
    assert(!native_kernel_begin_cleanup(s,argv[1]));
    assert(native_kernel_begin_cleanup(s,argv[1])==-EBUSY);
    s->gpu.hw.reset_pending=true;
    assert(native_kernel_finish_observed(s,0)==-EBUSY);
    s->gpu.hw.reset_pending=false;s->gpu.hw.aborting++;
    assert(native_kernel_finish_observed(s,0)==-EBUSY);
    s->gpu.hw.aborting--;
    assert(a->job && b->job && native_kernel_original_refcount(s,defaults)==3 &&
        before_cleanup==m->count && !m->cleanup_sequence);
    assert(!native_kernel_finish_observed(s,0));assert(a->freed && !a->job && b->job);
    assert(native_session_record(s,1)==b && !native_kernel_finish_observed(s,1));
    test_failed_context_cleanup(s,argv[1],1);test_failed_context_cleanup(s,argv[1],2);
    s->gpu.hw.reset_pending=true;
    assert(native_kernel_end_cleanup(s)==-EBUSY);
    s->gpu.hw.reset_pending=false;s->gpu.hw.aborting++;
    assert(native_kernel_end_cleanup(s)==-EBUSY);
    s->gpu.hw.aborting--;
    assert(!s->context_destroyed && s->context.vm.root.cpu && !test_context_flushes && !test_final_flushes);
    assert(!native_kernel_end_cleanup(s));assert(native_kernel_end_cleanup(s)==-EBUSY);
    assert(s->context_destroyed && !s->context.vm.enabled && !s->context.vm.root.cpu);
    assert(!s->gpu.mmu.enabled && !s->gpu.mmu.root.cpu && !s->gpu.mmu.vms);
    assert(test_context_flushes==1 && test_final_flushes==1);
    size_t actions=native_mmio_state(&s->gpu)->count;
    /* Final session bookkeeping must issue no unobserved MMIO. */
    assert(actions==native_mmio_state(&s->gpu)->cleanup_start);
    assert(!native_kernel_session_destroy(s));assert(!live_allocations && !fixture_buffers);
    test_joint_mmio(argv[1],NATIVE_JOINT_RENDER);
    test_joint_mmio(argv[1],NATIVE_JOINT_WRITE_FAULT);
    test_joint_mmio(argv[1],NATIVE_JOINT_CANCEL);
    test_joint_mmio(argv[1],NATIVE_JOINT_UNIFORM_READ_FAULT);
    test_joint_geometry_mmio(argv[1],false,false,0);
    test_joint_geometry_mmio(argv[1],true,false,0);
    test_joint_geometry_mmio(argv[1],true,true,0);
    test_joint_geometry_mmio(argv[1],true,false,1);
    test_joint_geometry_mmio(argv[1],true,false,2);
    test_joint_geometry_mmio(argv[1],true,false,4);
    test_joint_geometry_first_mmio(argv[1],false);
    test_joint_geometry_first_mmio(argv[1],true);
    test_joint_geometry_write_fault(argv[1]);
    test_joint_geometry_read_fault(argv[1],"joint-geometry-read-fault",NATIVE_JOINT_UNIFORM_READ_FAULT);
    test_joint_geometry_read_fault(argv[1],"joint-geometry-vertex-fault",NATIVE_JOINT_VERTEX_UNIFORM_READ_FAULT);
    test_joint_geometry_read_fault(argv[1],"joint-geometry-fragment-fetch",NATIVE_JOINT_FRAGMENT_FETCH_FAULT);
    test_joint_geometry_read_fault(argv[1],"joint-geometry-fragment-fault",NATIVE_JOINT_FRAGMENT_UNIFORM_READ_FAULT);
    test_joint_geometry_context_switch(argv[1]);
    test_joint_geometry_cancel(argv[1],NATIVE_JOINT_ADMIN);
    char timeout_dir[4096];
    test_path(timeout_dir,sizeof(timeout_dir),argv[1],"timeout");
    assert(!mkdir(timeout_dir,0700));
    test_joint_geometry_cancel(timeout_dir,NATIVE_JOINT_WATCHDOG);
    test_path(timeout_dir,sizeof(timeout_dir),argv[1],"scheduler");
    assert(!mkdir(timeout_dir,0700));
    test_joint_geometry_cancel(timeout_dir,NATIVE_JOINT_SCHEDULER);
    test_joint_geometry_pair(PAIR_COMPUTE_FIRST);
    test_joint_geometry_pair(PAIR_GEOMETRY_FIRST);
    test_joint_geometry_pair(PAIR_QUEUE_FULL);
    test_joint_geometry_pair(PAIR_CANCEL_COMPUTE);
    puts("native, joint and joint-geometry MMIO production composition CPU checks: PASS");return 0;
}
