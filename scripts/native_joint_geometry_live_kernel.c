#define OPENGPU_NATIVE_MMIO 1
#define OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN unused_joint_geometry_submit_corpus
#include "../driver/tests/opengpu_native_submit_fixture.c"
#undef OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN
#include "native_sample_live_transport.h"
#include "native_joint_geometry_live_bridge.h"

struct native_kernel_profile *joint_geometry_live_profile(const char *path, bool pixel_mask)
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
        if(pixel_mask) {
            words[96].value=OPENGPU_JOINT_GEOMETRY_PROFILE_PIXEL_MASK_MAGIC;
            words[97].value=OPENGPU_JOINT_GEOMETRY_PROFILE_PIXEL_MASK_FLAGS;
        }
    }
    struct native_kernel_profile *profile=native_kernel_joint_geometry_profile_create(words,100,registers,5);
    live_require(profile!=NULL && profile->joint_geometry.geometry_pixel_mask==pixel_mask,
        "joint geometry production profile rejected");
    return profile;
}

#ifdef OPENGPU_MESA_JOINT_GEOMETRY
#define opengpu_buffer userspace_buffer_declaration
#include "opengpu_native_joint_build_source.h"
#undef opengpu_buffer

int joint_geometry_live_frame_caps(const struct native_kernel_profile *profile,
    struct opengpu_native_binned_host_caps *caps)
{
    if (!profile || !caps ||
        !opengpu_protected_tessellation_joint_geometry_profile_valid(&profile->joint_geometry))
        return -EINVAL;
    *caps = profile->limits.frame;
    return 0;
}

/* The qualification submits one original draw, invocation and range per
 * owner. The internal driver entry owns admission and the use of its profile. */
int joint_geometry_live_submit_original(struct native_kernel_session *s,
    const struct opengpu_native_joint_build_description *d)
{
    if (!d || !d->geometry || d->draw_count != 1 || d->invocation_count != 1 ||
        d->range_count != 1 || d->state_count != 1) return -EINVAL;
    const struct opengpu_native_joint_range *r = d->ranges;
    struct opengpu_tessellation_vertex_outer_invocation_v2 invocation = {
        .invocation_id = d->invocations->invocation_id,
        .original_draw_index = d->invocations->draw_index,
        .input_patch_vertices = d->invocations->patch_vertices,
    };
    struct opengpu_tessellation_vertex_outer_range_v2 range = {
        .sequence_index = r->sequence_index, .invocation_index = r->invocation_index,
        .original_draw_index = r->original_draw_index, .range_ordinal = r->range_ordinal,
        .flags = r->flags, .task_id_base = r->task_id_base, .patch_count = r->patch_count,
        .slice = {r->slice_version, r->first_ordinal, r->patches_per_instance,
            r->first_instance, r->instances},
        .layout = {r->layout.input_vertices, r->layout.input_components,
            r->layout.output_vertices, r->layout.output_components, r->layout.patch_components},
    };
    for (unsigned i = 0; i < 64; i++) {
        range.components[i].kind = r->components[i].kind;
        range.components[i].component = r->components[i].component;
    }
    struct opengpu_protected_tessellation_joint_geometry_plan plan = {
        .sequence_index = d->plans->sequence_index, .state_handle = d->plans->state_handle,
        .control_program = d->plans->control_program, .evaluation_program = d->plans->evaluation_program,
        .control_uniforms = d->plans->control_uniforms, .evaluation_uniforms = d->plans->evaluation_uniforms,
    };
    struct opengpu_protected_tessellation_state_plan state = {
        .state_handle = d->state_plans->state_handle,
        .fragment_program = d->state_plans->fragment_program,
        .fragment_uniforms = d->state_plans->fragment_uniforms,
    };
    struct opengpu_joint_geometry_plan geometry = {
        .sequence_index = plan.sequence_index, .state_handle = plan.state_handle,
        .command_id = 3, .gs_task_id_base = 100,
        .program = d->geometry->program, .uniforms = d->geometry->uniforms,
    };
    memcpy(geometry.gng, d->geometry->gng, sizeof(geometry.gng));
    memcpy(geometry.evaluation_components, d->geometry->evaluation_components,
        sizeof(geometry.evaluation_components));
    const struct opengpu_protected_tessellation_joint_geometry_source source = {
        .job = d->job, .frame = &d->frame->frame, .sequences = d->sequences, .sequences_bytes = 2048,
        .states = d->states, .states_bytes = 512, .draws = d->draws, .draws_bytes = 2048,
        .draw_plans = d->draw_plans, .draw_count = 1, .draw_plan_count = 1,
        .invocations = &invocation, .invocation_count = 1, .ranges = &range, .range_count = 1,
        .plans = &plan, .plan_count = 1, .state_plans = &state, .state_plan_count = 1,
        .resources = d->frame->resources, .resource_count = d->frame->resource_count,
        .context = d->context, .pass = d->pass, .generation = d->generation,
        .geometry_plans = &geometry, .geometry_plan_count = 1,
    };
    return native_kernel_submit_joint_geometry(s, &source, NULL, NULL);
}
#endif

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
