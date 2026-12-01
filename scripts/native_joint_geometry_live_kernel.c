#define OPENGPU_NATIVE_MMIO 1
#define OPENGPU_NATIVE_FIXTURE_SYNC_SLOTS 512
#define OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN unused_joint_geometry_submit_corpus
#include "../driver/tests/opengpu_native_submit_fixture.c"
#undef OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN
#include "native_sample_live_transport.h"
#include "native_joint_geometry_live_bridge.h"

struct native_kernel_profile *joint_geometry_live_profile(const char *path, bool pixel_mask, bool paired)
{
    struct native_kernel_profile_word words[100],registers[5];
    if(path) {
        FILE *f=fopen(path,"rb");
        live_require(f!=NULL,"joint geometry profile open");
        live_magic(f,"OGNP0004");
        live_require(live_u32(f)==100,"joint geometry discovery count");
        for(unsigned i=0;i<100;++i) {
            words[i].address=live_u32(f);
            words[i].value=live_u32(f);
        }
        live_require(live_u32(f)==5,"joint geometry auxiliary count");
        for(unsigned i=0;i<5;++i) {
            registers[i].address=live_u32(f);
            registers[i].value=live_u32(f);
        }
        live_end(f);
    }else {
        native_test_joint_geometry_profile_words(words,registers);
        if(paired)registers[1].value|=GPU_CAP_UNIFIED_RESET;
        if(pixel_mask) {
            words[96].value=OPENGPU_JOINT_GEOMETRY_PROFILE_PIXEL_MASK_MAGIC;
            words[97].value=OPENGPU_JOINT_GEOMETRY_PROFILE_PIXEL_MASK_FLAGS;
        }
    }
    struct native_kernel_profile *profile=native_kernel_joint_geometry_profile_create(words,100,registers,5);
    live_require(profile!=NULL && profile->joint_geometry.geometry_pixel_mask==pixel_mask,
        "joint geometry production profile rejected");
    if(paired)live_require(profile->capabilities&GPU_CAP_UNIFIED_RESET,"joint geometry pair requires unified reset");
    return profile;
}

struct native_kernel_profile *joint_geometry_feedback_cpu_profile(void)
{
    struct native_kernel_profile_word words[100], registers[5];
    native_test_joint_geometry_profile_words(words, registers);
    words[96].value = OPENGPU_JOINT_GEOMETRY_PROFILE_FEEDBACK_MAGIC;
    words[97].value = OPENGPU_JOINT_GEOMETRY_PROFILE_FEEDBACK_FLAGS;
    registers[1].value |= GPU_CAP_UNIFIED_RESET;
    return native_kernel_joint_geometry_profile_create(words, 100, registers, 5);
}

int joint_geometry_feedback_control(struct native_kernel_session *s, struct drm_opengpu_joint_feedback *command)
{
    running = s;
    return opengpu_joint_feedback_ioctl(&s->drm, command, &s->file);
}

int joint_geometry_feedback_cpu_complete(struct native_kernel_session *s, unsigned syncobj,
    bool restore, bool discard, int error)
{
    struct opengpu_sched_job *job = native_record(s, 0);
    assert(job && job->joint_feedback && job->joint_feedback->restore == restore &&
        job->joint_feedback->raster_discard == discard);
    assert(native_kernel_syncobj_status(s, syncobj) == 0);
    struct native_joint_job *joint = container_of(job, struct native_joint_job, job);
    const struct opengpu_feedback_layout *layout = &joint->feedback->source.layout;
    const struct snapshot_feedback *binding = job->native_owner->feedback;
    assert(binding && binding->capture.buffers == layout->buffers);
    for (unsigned i = 0; i < layout->buffers; i++) {
        const struct drm_gem_object *target = joint->feedback->targets[i];
        assert(target->resv->write == &job->base.s_fence->finished);
        const struct snapshot_resource *view = snapshot_resource_find(job->native_owner, binding->capture.targets[i].resource);
        assert(view && view->maps->writable && view->maps->physical == (layout->views[i].base & ~4095ULL));
    }
    if (!error) {
        /* The CPU peer models one point and the acknowledged checkpoint.
         * The driver fixture still owns the actual BUILD, GEMs and fences. */
        struct opengpu_feedback_checkpoint checkpoint = job->joint_feedback->checkpoint;
        checkpoint.paused = true;
        checkpoint.primitives++;
        checkpoint.vertices++;
        for (unsigned i = 0; i < layout->buffers; i++)
            checkpoint.offsets[i] += layout->components[i] * sizeof(uint32_t);
        joint->feedback->checkpoint = checkpoint;
    }
    return native_kernel_retire(s, 0, error);
}

static struct native_kernel_held_receipt joint_geometry_held(FILE *f)
{
    struct native_kernel_held_receipt receipt={0};
    receipt.record_index=live_u32(f);
    receipt.command_id=live_u32(f);
    receipt.completion=live_u32(f);
    for(unsigned i=0;i<OPENGPU_JOINT_GEOMETRY_COMPLETION_WORDS;++i)
        receipt.gnz3[i]=live_u32(f);
    receipt.append_read_bytes=live_u32(f);
    receipt.append_read_bytes|=(u64)live_u32(f)<<32;
    receipt.held_legacy_status=live_u32(f);
    receipt.held_status=live_u32(f);
    receipt.held_irq=live_u32(f);
    receipt.held_irq_asserted=live_u32(f);
    return receipt;
}

static struct native_kernel_reset_receipt joint_geometry_reset_receipt(unsigned index,const char *phase,
    const char *magic)
{
    char name[96];
    snprintf(name,sizeof(name),"record-%u.reset.%s.response",index,phase);
    FILE *f=live_wait(name);
    live_magic(f,magic);
    struct native_kernel_reset_receipt receipt={0};
    receipt.record_index=live_u32(f);
    receipt.command_id=live_u32(f);
    receipt.legacy_status=live_u32(f);
    receipt.status=live_u32(f);
    receipt.irq=live_u32(f);
    receipt.irq_asserted=live_u32(f);
    receipt.external_drained=live_u32(f);
    live_end(f);
    live_require(receipt.record_index==index,"joint geometry reset record identity");
    return receipt;
}
static void joint_geometry_live_cancel(struct native_kernel_session *session,unsigned index)
{
    char name[96],path[4096];
    struct native_kernel_reset_receipt receipt=joint_geometry_reset_receipt(index,"held","OGJCH001");
    snprintf(name,sizeof(name),"record-%u.reset.request",index);
    live_path(path,name);
    live_require(!native_kernel_cancel_joint(session,&receipt,path),"joint geometry command abort");
    receipt=joint_geometry_reset_receipt(index,"ack","OGJCA001");
    snprintf(name,sizeof(name),"record-%u.reset.irq",index);
    live_path(path,name);
    live_require(!native_kernel_drain_joint_reset(session,&receipt,path),"joint geometry reset IRQ drain");
    receipt=joint_geometry_reset_receipt(index,"retired","OGJCV001");
    live_require(!native_kernel_observe_joint_reset_retired(session,&receipt),"joint geometry reset retirement");
}

void joint_geometry_live_export(struct native_kernel_session *session,const char *directory)
{
    char path[4096];
    live_set_directory(directory);
    live_path(path,"union.memory");
    live_require(!native_kernel_export_memory(session,path),"joint geometry union export");
}

static void joint_geometry_live_drain_companion(struct native_kernel_session *session,unsigned index)
{
    char name[96],path[4096];
    snprintf(name,sizeof(name),"record-%u.companion.held.response",index);
    FILE *f=live_wait(name);
    live_magic(f,"OGJPH001");
    struct native_kernel_companion_receipt receipt={0};
    receipt.record_index=live_u32(f);
    receipt.completion=live_u32(f);
    receipt.legacy_status=live_u32(f);
    receipt.status=live_u32(f);
    receipt.irq=live_u32(f);
    receipt.irq_asserted=live_u32(f);
    receipt.bytes=live_u32(f);
    receipt.bytes|=(u64)live_u32(f)<<32;
    live_end(f);
    snprintf(name,sizeof(name),"record-%u.companion.retire",index);
    live_path(path,name);
    live_require(!native_kernel_drain_companion(session,index,&receipt,path),"joint geometry companion IRQ drain");
}

void joint_geometry_live_run(struct native_kernel_session *session,unsigned count,bool cpu_preflight,
    enum joint_geometry_live_recipe recipe)
{
    char name[96],path[4096];
    const bool paired=recipe==JOINT_GEOMETRY_LIVE_MESA_PAIRED;
    if(cpu_preflight) {
        live_path(path,"record-0.capture");
        live_require(!native_kernel_capture(session,0,path,100000000,32),"joint geometry preflight capture");
#ifdef OPENGPU_MESA_JOINT_GEOMETRY
        puts("Original Mesa private geometry DRM and Sv32 preflight PASS. DUT=false; fence=pending");
#else
        puts("Synthetic private geometry DRM and Sv32 preflight PASS. DUT=false; fence=pending");
#endif
        fflush(stdout);
        _Exit(0);
    }
    const bool recovery=recipe==JOINT_GEOMETRY_LIVE_RECOVERY;
    const bool vertex_recovery=recipe==JOINT_GEOMETRY_LIVE_MESA_VERTEX_RECOVERY;
    const bool fragment_recovery=recipe==JOINT_GEOMETRY_LIVE_MESA_FRAGMENT_RECOVERY;
    const bool mesa_recovery=recipe==JOINT_GEOMETRY_LIVE_MESA_RECOVERY || vertex_recovery || fragment_recovery;
    int (*capture_read_fault)(struct native_kernel_session *,unsigned,const char *,uint64_t,uint32_t)=
        native_kernel_capture_joint_uniform_read_fault;
    if(vertex_recovery)capture_read_fault=native_kernel_capture_joint_vertex_uniform_read_fault;
    if(fragment_recovery)capture_read_fault=native_kernel_capture_joint_fragment_uniform_read_fault;
    for(unsigned i=0;i<count;++i) {
        const unsigned position=i%JOINT_GEOMETRY_LIVE_RECOVERY_PER_DOMAIN;
        const unsigned mesa_position=i%JOINT_GEOMETRY_MESA_RECOVERY_PER_DOMAIN;
        const bool cancel=(recovery && position==3) || (mesa_recovery && (mesa_position==3 || mesa_position==7));
        const bool read_fault=(recovery && position==2) || (mesa_recovery && (mesa_position==1 || mesa_position==5));
        const bool write_fault=recovery && position==1;
        snprintf(name,sizeof(name),"record-%u.capture",i);
        live_path(path,name);
        int error;
        if(cancel)error=native_kernel_capture_joint_cancel(session,i,path,100000000,32);
        else if(read_fault)error=capture_read_fault(session,i,path,100000000,32);
        else if(write_fault)error=native_kernel_capture_joint_write_fault(session,i,path,100000000,32);
        else error=native_kernel_capture(session,i,path,paired?1000000:100000000,32);
        live_require(!error,"joint geometry capture enqueue");
        if(cancel) {
            joint_geometry_live_cancel(session,i);
            continue;
        }
        if(paired)joint_geometry_live_drain_companion(session,i);
        snprintf(name,sizeof(name),"record-%u.held.response",i);
        FILE *f=live_wait(name);
        live_magic(f,"OGJH0001");
        const struct native_kernel_held_receipt held=joint_geometry_held(f);
        live_end(f);
        snprintf(name,sizeof(name),"record-%u.retire",i);
        live_path(path,name);
        live_require(!native_kernel_drain_held(session,i,&held,path),"joint geometry IRQ drain");
        snprintf(name,sizeof(name),"record-%u.retired.response",i);
        f=live_wait(name);
        live_magic(f,"OGJR0001");
        struct native_kernel_observed_receipt observed={.held=joint_geometry_held(f)};
        observed.retired_status=live_u32(f);
        observed.retired_irq=live_u32(f);
        observed.retired_irq_asserted=live_u32(f);
        observed.external_drained=live_u32(f);
        live_end(f);
        live_require(!native_kernel_observe_retired(session,i,&observed),"joint geometry retired observation");
    }
    FILE *f=live_wait("oracle-authorized.response");
    live_magic(f,"OGJBA001");
    live_require(live_u32(f)==count,"joint geometry oracle record count");
    live_end(f);
    live_require(!native_kernel_begin_cleanup(session,live_directory),"joint geometry cleanup begin");
    for(unsigned i=0;i<count;++i)
        live_require(!native_kernel_finish_observed(session,i),"joint geometry acknowledged owner retirement");
    live_require(!native_kernel_end_cleanup(session),"joint geometry acknowledged context cleanup");
    f=live_wait("final-authorized.response");
    live_magic(f,"OGJOK001");
    live_require(live_u32(f)==count,"joint geometry final record count");
    live_end(f);
}
