/* Actual version-2 Linux ioctl -> scheduler -> GS/layered private graph.
 * OS primitives and the final hardware kick are modeled: CPU-only scope. */
#include <stdbool.h>
#define CONFIG_COMPAT 1
static bool layered_compat;
static bool in_compat_syscall(void){return layered_compat;}
#define OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN layered_legacy_submit_regression
#include "opengpu_native_submit_fixture.c"
#undef OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN
#include "opengpu_geometry_submit_fixture.h"
static void sample_submit_gate(void)
{
    for(u32 version=6;version<=8;version++)for(u32 profile=0;profile<=3;profile++)
    for(u32 variant=0;variant<(version==6 && profile==0?2u:1u);variant++){
        const bool interpolation=profile>=1, raster_mask=profile>=2;
        struct native_kernel_session *s=native_kernel_session_create(7);assert(s);
        test_next_handle=2;
        u32 *code=native_kernel_original_allocate(s,1,4096);assert(code);code[0]=OPENGPU_SHADER_CEASE;
        u32 *defaults=native_kernel_original_allocate(s,2,4096);assert(defaults);defaults[1]=0x3f123456;
        struct native_test_record *r=calloc(1,sizeof(*r));
        struct drm_opengpu_native_layered_draw_plan *p=calloc(1,sizeof(*p));
        assert(r&&p);test_record_init(s,r,1,2);p->draw=r->plan;
        r->job[0]=0x474e4a02;r->job[2]=2;r->job[54]=1;
        r->encoded.frame.words[0]=0x474e4603;r->encoded.frame.words[2]=3;r->encoded.frame.words[299]=3;
        r->encoded.frame.words[320]=1;r->encoded.frame.words[321]=1;r->encoded.frame.words[322]=4096;
        r->encoded.frame.words[291]=10240;
        for(u32 i=0;i<r->encoded.resource_count;i++)if(r->encoded.resources[i].role==6){
            struct opengpu_native_frame_gem scratch=test_gem(s,10240);
            r->encoded.resources[i].gem_handle=scratch.handle;r->encoded.resources[i].bytes=scratch.bytes;
        }
        if(version==7){
            r->draw[0]=0x474e4402;r->draw[2]=2;r->draw[34]=12;r->draw[311]=6;r->draw[508]=1;
            p->geometry_program=(struct drm_opengpu_native_program_view){.handle=1,.bytes=4};
            p->geometry_uniforms=p->draw.vertex_uniforms;
            const u32 meta[]={0x474e4701,1024,1,7,8,9,6,32,0,256,4,4,0,0,0,1};
            memcpy(p->geometry_metadata,meta,sizeof(meta));
            for(u32 c=0;c<4;c++){p->geometry_metadata[32+c]=c;p->geometry_metadata[96+2*c]=1;p->geometry_metadata[97+2*c]=c;}
        }
        const bool attachmentless = variant != 0;
        if (attachmentless) {
            u32 *frame = r->encoded.frame.words;
            frame[OPENGPU_NATIVE_LAYERED_FRAME_LAYERED_LAYERS_WORD] = 256;
            frame[OPENGPU_NATIVE_LAYERED_FRAME_LAYERED_SOURCEPITCH0_WORD] = 0;
            frame[OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS0_CHANNELMASK_WORD] = 0;
            frame[OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS0_ENABLED_WORD] = 0;
            frame[OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT_WORD] = 0;
            memset(frame + OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_VIEWS0_BASE_WORD, 0, 12 * sizeof(u32));
            assert(r->encoded.resources[0].role == OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE);
            --r->encoded.resource_count;
            memmove(r->encoded.resources, r->encoded.resources + 1,
                    r->encoded.resource_count * sizeof(r->encoded.resources[0]));
            r->submit.resource_count = r->encoded.resource_count;
            r->state[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_COLORMASK_WORD] = 0;
            r->state[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_COLORSLOTS_WORD] = 0;
        }
        r->state[56]=version;
        struct opengpu_native_frame_gem output=test_gem(s,16384);
        struct drm_opengpu_native_completion_view view={.view={.handle=output.handle,.bytes=16384}};
        r->submit.version=2;r->submit.plan_stride=sizeof(*p);r->submit.plans=(uintptr_t)p;
        r->submit.reserved[0]=(uintptr_t)&view;s->gpu.hw.native_layered_transport=true;
        u64 seqno=r->submit.fence_seqno;
        assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && !s->count && r->submit.fence_seqno==seqno);
        /* Explicit CPU test-route cache, not an observed hardware capability. */
        s->gpu.hw.native_sample_transport=true;
        r->state[93]=2;
        const u32 gss1[]={0x47535301u,8,1,31,192,0x4d041004u,0x7ff,7};
        const u32 gss2[]={0x47535302u,8,2,63,192,0x4d041004u,0x7ff,7};
        const u32 gss3[]={0x47535303u,8,3,127,192,0x4d041004u,0x7ff,7};
        const u32 gss4[]={0x47535304u,8,4,255,192,0x4d041004u,0x7ff,7};
        const u32 gss5[]={0x47535305u,8,5,511,448,0x4d041004u,0x7ff,7};
        memcpy(s->gpu.hw.native_sources.sample_words,gss1,sizeof(gss1));
        assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && !s->count && r->submit.fence_seqno==seqno);
        memcpy(s->gpu.hw.native_sources.sample_words,gss2,sizeof(gss2));
        if(interpolation){
            u32 *fragment=native_kernel_original_allocate(s,999,4096);assert(fragment);
            const u32 query=34u<<26|1u<<25|2u<<15|3u<<7|0x2bu;
            fragment[0]=0x01007557u; /* VLMAX, e32 */
            fragment[1]=0x5e003157u; /* vmv.v.i v2, 0 */
            fragment[2]=0x5e003257u; /* vmv.v.i v4, 0 */
            fragment[3]=0x5e0032d7u; /* vmv.v.i v5, 0 */
            for(u32 mode=0;mode<4;mode++)
                fragment[4+mode]=query|(mode>=2?4u<<20:0)|mode<<12;
            fragment[8]=OPENGPU_SHADER_CEASE;
            p->draw.fragment_program.handle=999;p->draw.fragment_program.bytes=36;
            r->state[117]=1;
            assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && !s->count && r->submit.fence_seqno==seqno);
            memcpy(s->gpu.hw.native_sources.sample_words,gss3,sizeof(gss3));
            for(u32 program_version=0;program_version<=2;program_version+=2){
                r->state[117]=program_version;
                assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && !s->count && r->submit.fence_seqno==seqno);
            }
            r->state[117]=1;
            fragment[7]=query|5u<<20|3u<<12;
            assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && !s->count && r->submit.fence_seqno==seqno);
            fragment[7]=query|4u<<20|3u<<12;
        }
        if(raster_mask){
            const u32 word=OPENGPU_TYPED_FRAGMENT_STATE_RASTERMASK_WORD;
            r->state[word]=16;
            assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && !s->count && r->submit.fence_seqno==seqno);
            memcpy(s->gpu.hw.native_sources.sample_words,gss4,sizeof(gss4));
            const u32 invalid_masks[]={1,18,32};
            for(unsigned i=0;i<sizeof(invalid_masks)/sizeof(invalid_masks[0]);i++){
                r->state[word]=invalid_masks[i];
                assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && !s->count && r->submit.fence_seqno==seqno);
            }
            r->state[word]=16;
        }
        if(profile==3){
            memcpy(s->gpu.hw.native_sources.sample_words,gss5,sizeof(gss5));
            r->state[56]=9;
            assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && !s->count && r->submit.fence_seqno==seqno);
            r->state[56]=version;
        }
        if (attachmentless) {
            u32 *layers = &r->encoded.frame.words[OPENGPU_NATIVE_LAYERED_FRAME_LAYERED_LAYERS_WORD];
            *layers = 257;
            assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && !s->count && r->submit.fence_seqno==seqno);
            *layers = 256;
        }
        if(version==8 && profile<3){
            assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && !s->count && r->submit.fence_seqno==seqno);
        }else{
            assert(!native_kernel_submit(s,&r->submit,NULL,NULL) && s->count==1);
            struct opengpu_sched_job *job=native_record(s,0);u32 va;
            assert(job && !opengpu_private_snapshot_native_layered_job_address(job->native_owner,job->native_job_segment,&va));
            u32 frame=test_read_va(s,va+21*4),states=test_read_va(s,frame+292*4);
            assert(test_read_va(s,states+56*4)==version && test_read_va(s,states+93*4)==2 &&
                test_read_va(s,states+117*4)==interpolation &&
                test_read_va(s,states+OPENGPU_TYPED_FRAGMENT_STATE_RASTERMASK_WORD*4)==(raster_mask?16u:0u) &&
                test_read_va(s,frame+291*4)==10240);
            if (attachmentless) {
                assert(test_read_va(s, frame + 4 * OPENGPU_NATIVE_LAYERED_FRAME_LAYERED_LAYERS_WORD) == 256);
                assert(!test_read_va(s, frame + 4 * OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_VIEWS0_BASE_WORD));
            }
            assert(!native_kernel_run(s,0) && !native_kernel_retire(s,0,0));
        }
        assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
        free(p);free(r);
    }
    puts("sample submit: ABI6/7/8, alpha-to-coverage, interpolation and raster mask snapshot gates PASS (CPU only)");
}

static void fragment_texture_submit_gate(bool bounded)
{
    struct native_kernel_session *session = native_kernel_session_create(7);
    assert(session);
    test_next_handle = 0;
    const u32 vertex = test_gem(session, 4096).handle;
    ((u32 *)original_handle(session, vertex)->backing.cpu)[0] = OPENGPU_SHADER_CEASE;
    const u32 defaults = test_gem(session, 4096).handle;
    struct native_test_record record;
    test_record_init(session, &record, vertex, defaults);
    record.job[0] = 0x474e4a02;
    record.job[2] = 2;
    record.job[54] = 1;
    record.encoded.frame.words[0] = 0x474e4603;
    record.encoded.frame.words[2] = 3;
    record.encoded.frame.words[299] = 3;
    record.encoded.frame.words[320] = 1;
    record.encoded.frame.words[321] = 1;
    record.encoded.frame.words[322] = 4096;
    record.state[56] = 4;

    struct drm_opengpu_native_layered_draw_plan plan = {.draw = record.plan};
    const u32 fragment = test_gem(session, 4096).handle;
    u32 *code = original_handle(session, fragment)->backing.cpu;
    code[0] = 0x01007557u; /* VLMAX, e32 */
    code[1] = 0x5e01b157u; /* vmv.v.i v2, 3 */
    code[2] = 0x5e003257u; /* vmv.v.i v4, 0 */
    for (u32 pair = 0; pair < 8; ++pair)
        code[3 + pair] = 3u << 26 | 1u << 25 | 4u << 20 | 4u << 15 | pair << 12 | 0x2bu;
    code[11] = 4u << 26 | 1u << 25 | 4u << 20 | 2u << 15 | 3u << 7 | 0x2bu;
    code[12] = OPENGPU_SHADER_CEASE;
    plan.draw.fragment_program = (struct drm_opengpu_native_program_view){.handle = fragment, .bytes = 52};
    const u32 texels = test_gem(session, 4096).handle;
    ((u32 *)original_handle(session, texels)->backing.cpu)[16] = 0x7f443322u;
    struct drm_opengpu_joint_texture_binding texture = {
        .stage = OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT, .unit = 3,
        .texels = {.handle = texels, .offset = 64, .bytes = 64},
        .view = {.format = OPENGPU_TEXTURE_FORMAT_RGBA8, .width = 4, .height = 4,
            .depth = 1, .layers = 1, .level_count = 1,
            .levels = {{.width = 4, .height = 4, .depth = 1, .layers = 1, .row_pitch = 16, .block_bytes = 4}}},
    };
    struct drm_opengpu_joint_texture_bindings list = {.bindings = (uintptr_t)&texture, .count = 1};
    struct drm_opengpu_native_completion_view completion = {
        .view = {.handle = test_gem(session, 16384).handle, .bytes = 16384},
    };
    struct drm_opengpu_submit_native_binned *submit = &record.submit;
    submit->version = OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION;
    submit->plans = (uintptr_t)&plan;
    submit->plan_stride = sizeof(plan);
    submit->reserved[0] = (uintptr_t)&completion;
    submit->reserved[1] = (uintptr_t)&list;
    session->gpu.hw.native_layered_transport = true;
    assert(native_kernel_submit(session, submit, NULL, NULL) == -EOPNOTSUPP);
    session->gpu.hw.native_sample_transport = true;
    const u32 identity = submit->fence_seqno;

    texture.stage = OPENGPU_SIX_STAGE_TEXTURE_STAGE_VERTEX;
    assert(native_kernel_submit(session, submit, NULL, NULL) == -EOPNOTSUPP);
    session->gpu.hw.native_sources.sample_words[0] = OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_MAGIC;
    assert(native_kernel_submit(session, submit, NULL, NULL) == -EINVAL);
    texture.stage = OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT;
    texture.unit = 32;
    assert(native_kernel_submit(session, submit, NULL, NULL) == -EINVAL);
    texture.unit = 3;
    submit->version = OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION;
    submit->reserved[1] = 0;
    assert(native_kernel_submit(session, submit, NULL, NULL) == -EINVAL);
    submit->version = OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION;
    submit->reserved[1] = (uintptr_t)&list;
    texture.texels.handle = completion.view.handle;
    assert(native_kernel_submit(session, submit, NULL, NULL) == -EINVAL);
    texture.texels.handle = texels;
    const u32 fetch = code[11];
    code[11] = (fetch & 0x03ffffffu) | OPENGPU_SIX_STAGE_TEXTURE_ARRAY_SELECT_FUNCTION << 26;
    assert(native_kernel_submit(session, submit, NULL, NULL) == -EINVAL);
    code[11] = fetch;
    assert(!session->count && submit->fence_seqno == identity &&
        native_kernel_original_refcount(session, texels) == 1);

    u32 *vertex_code = original_handle(session, vertex)->backing.cpu;
    vertex_code[0] = 0x00300513u; /* addi a0, zero, 3 */
    for (u32 pair = 0; pair < 8; ++pair)
        vertex_code[1 + pair] = 3u << 25 | pair << 12 | 0x0bu;
    vertex_code[9] = 4u << 25 | 10u << 15 | 3u << 7 | 0x0bu;
    vertex_code[10] = OPENGPU_SHADER_CEASE;
    plan.draw.vertex_program.bytes = 44;
    assert(native_kernel_submit(session, submit, NULL, NULL) == -EINVAL);
    struct drm_opengpu_joint_texture_binding stages[] = {texture, texture};
    stages[0].stage = OPENGPU_SIX_STAGE_TEXTURE_STAGE_VERTEX;
    list.bindings = (uintptr_t)stages;
    list.count = 2;
    stages[0].unit = 2;
    assert(native_kernel_submit(session, submit, NULL, NULL) == -EINVAL);
    stages[0].unit = 3;
    stages[0].texels.handle = completion.view.handle;
    assert(native_kernel_submit(session, submit, NULL, NULL) == -EINVAL);
    stages[0].texels.handle = texels;
    assert(!session->count && submit->fence_seqno == identity &&
           native_kernel_original_refcount(session, texels) == 1);

    if (bounded) {
        submit->flags = OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS;
        assert(native_kernel_submit(session, submit, NULL, NULL) == -EOPNOTSUPP);
        assert(!session->count && submit->fence_seqno == identity && native_kernel_original_refcount(session, texels) == 1);
        session->gpu.hw.native_sources.texel_fetch_bounds = true;
    }
    const u32 marker = bounded ? 0x80u : 0u;
    assert(!native_kernel_submit(session, submit, NULL, NULL) && session->count == 1);
    struct opengpu_sched_job *job = native_record(session, 0);
    assert(opengpu_private_snapshot_texel_fetch_bounds(job->native_owner) == bounded);
    u32 job_va;
    assert(!opengpu_private_snapshot_native_layered_job_address(job->native_owner, job->native_job_segment, &job_va));
    const u32 frame = test_read_va(session, job_va + 21 * 4);
    const u32 state = test_read_va(session, frame + 292 * 4);
    const u32 root = test_read_va(session, state + 127 * 4);
    assert(test_read_va(session, state + 126 * 4) == 1 && test_read_va(session, root) == (0x47585201u | marker) &&
        test_read_va(session, root + 8) == (1u | marker) &&
        test_read_va(session, root + 6 * 4) == 1 && test_read_va(session, root + 7 * 4) == 4);
    const u32 table = test_read_va(session, root + 8 * 4);
    assert(!test_read_va(session, table) && test_read_va(session, table + 3 * 64) == 0x47584201u);
    const u32 images = test_read_va(session, root + 11 * 4);
    const u32 address = test_read_va(session, images + 3 * 128 + 15 * 4);
    const struct opengpu_buffer *l1 = vm_live_l1(&session->context.vm, address / MMU_SUPERPAGE_SIZE);
    assert(l1 && (((u32 *)l1->cpu)[(address % MMU_SUPERPAGE_SIZE) / 4096] & 14u) == 2u &&
        test_read_va(session, address) == 0x7f443322u);

    const u32 draw = test_read_va(session, job_va + OPENGPU_NATIVE_BINNED_JOB_JOB_DRAWBASE_WORD * 4);
    const u32 vertex_root = test_read_va(session, draw + OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_RESOURCES_ADDRESS_WORD * 4);
    assert(test_read_va(session, draw + OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_RESOURCES_VERSION_WORD * 4) == 1 &&
           vertex_root != root && test_read_va(session, vertex_root) == (0x47585201u | marker) &&
           test_read_va(session, vertex_root + 8) == (1u | marker) &&
           test_read_va(session, vertex_root + 6 * 4) == 0 && test_read_va(session, vertex_root + 7 * 4) == 4);
    const u32 vertex_images = test_read_va(session, vertex_root + 11 * 4);
    const u32 vertex_texels = test_read_va(session, vertex_images + 3 * 128 + 15 * 4);
    const struct opengpu_buffer *vertex_l1 = vm_live_l1(&session->context.vm, vertex_texels / MMU_SUPERPAGE_SIZE);
    assert(vertex_l1 && (((u32 *)vertex_l1->cpu)[(vertex_texels % MMU_SUPERPAGE_SIZE) / 4096] & 14u) == 2u &&
           test_read_va(session, vertex_texels) == 0x7f443322u);
    assert(!native_kernel_original_close(session, texels) && native_kernel_original_refcount(session, texels));
    assert(!native_kernel_run(session, 0) && !native_kernel_retire(session, 0, 0));
    assert(!native_kernel_original_refcount(session, texels));
    assert(!native_kernel_session_destroy(session) && !live_allocations && !fixture_buffers);
    puts("layered vertex and fragment texture submit: stage slots, completion isolation, read-only GEM and retire PASS");
}

static void compiled_geometry_submit(const char *const paths[4])
{
    const struct opengpu_native_binned_host_caps caps = {{
        0x474e4305, 8, 0x474e4a02, 0x08000200, 0xc2100800, 0x08000800, 0xe4908000, 0x8813db02}};
    struct native_kernel_session *s = native_kernel_session_create(GEOMETRY_CONTEXT);
    assert(s);
    struct geometry_submit_fixture *fixture = geometry_prepare_draw(s, &caps, paths);
    struct drm_opengpu_submit_native_binned *submit = &fixture->record.submit;
    s->gpu.hw.native_layered_transport = true;
    assert(native_kernel_submit(s, submit, NULL, NULL) == -EINVAL && !s->count &&
        submit->fence_seqno == 0xfeed);
    /* The CPU fixture populates the sample discovery cache for admission. */
    s->gpu.hw.native_sample_transport = true;
    memset(fixture->source_code[2], 0xff, 4);
    assert(native_kernel_submit(s, submit, NULL, NULL) == -EINVAL && !s->count &&
        submit->fence_seqno == 0xfeed);
    memcpy(fixture->source_code[2], fixture->original_code[2], 4);
    assert(!native_kernel_submit(s, submit, NULL, NULL) && s->count == 1 &&
        submit->fence_seqno != 0xfeed);

    memset(fixture->plan.geometry_metadata, 0xa5, sizeof(fixture->plan.geometry_metadata));
    for (unsigned stage = 0; stage < 3; stage++) {
        const struct drm_opengpu_native_program_view *program = fixture->programs[stage];
        memset(fixture->source_code[stage], 0xa5, program->bytes);
        assert(native_kernel_original_refcount(s, program->handle) > 1);
        assert(!native_kernel_original_close(s, program->handle) &&
            native_kernel_original_refcount(s, program->handle) > 0);
    }
    geometry_check_publication(s, fixture);
    assert(!native_kernel_run(s, 0) && !native_kernel_retire(s, 0, 0));
    for (unsigned stage = 0; stage < 3; stage++)
        assert(!native_kernel_original_refcount(s, fixture->programs[stage]->handle));
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
    free(fixture);
    puts("Original Mesa VS/GS/ABI7 FS on the protected version-2 ioctl, RX code and GNG1 flat mask PASS (CPU only)");
}

static void layered_buffer_submit(struct native_kernel_session *s,struct native_test_record *r,
    struct drm_opengpu_native_layered_draw_plan *plan,u32 completion)
{
    struct drm_opengpu_submit_native_binned args=r->submit;
    struct drm_opengpu_native_program_view previous=plan->draw.fragment_program;
    u32 counter=test_gem(s,4096).handle;
    struct drm_opengpu_native_fragment_buffers b={
        .counter={.handle=counter,.offset=4092,.bytes=4}};
    args.reserved[1]=(uintptr_t)&b;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EINVAL);
    args.version=6;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EOPNOTSUPP);
    s->gpu.hw.native_sources.fragment_buffers=true;
    args.reserved[1]=0;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EINVAL);
    args.reserved[1]=(uintptr_t)&b;
    b.counter.handle=completion;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EINVAL);
    b.counter.handle=1;b.counter.offset=4;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EINVAL);
    b.counter.handle=counter;b.counter.offset=4092;
    assert(!s->count && args.fence_seqno==0xfeed && !s->sync[args.out_syncobj].fence);
    u32 code=test_gem(s,4096).handle;
    const u32 program[]={0x010072d7,0x5e003157,0x4a01062b,0x30500073};
    for(unsigned i=0;i<sizeof(program)/4;i++)word(original_handle(s,code)->gem.vaddr,4*i,program[i]);
    plan->draw.fragment_program=(struct drm_opengpu_native_program_view){.handle=code,.bytes=sizeof(program)};
    word(original_handle(s,counter)->gem.vaddr,4092,123);
    assert(!native_kernel_submit(s,&args,NULL,NULL) && s->count==1 && args.fence_seqno!=0xfeed);
    assert(!native_kernel_original_close(s,counter) && native_kernel_original_refcount(s,counter)==1);
    struct opengpu_sched_job *job=native_record(s,0);
    u32 va;
    assert(!opengpu_private_snapshot_native_layered_job_address(job->native_owner,job->native_job_segment,&va));
    u32 frame=test_read_va(s,va+21*4),state=test_read_va(s,frame+292*4);
    u32 root=test_read_va(s,state+14*4),table=test_read_va(s,root+14*4);
    assert(test_read_va(s,state+13*4)==2 && test_read_va(s,root)==0x47495202);
    assert(!test_read_va(s,root+11*4) && !test_read_va(s,root+12*4));
    assert(test_read_va(s,root+13*4)==1 && test_read_va(s,test_read_va(s,table+40))==123);
    assert(!native_kernel_run(s,0) && !native_kernel_retire(s,0,0));
    assert(!native_kernel_original_refcount(s,counter));
    plan->draw.fragment_program=previous;
    s->gpu.hw.native_sources.fragment_buffers=false;
}

static void layered_image_submit(struct native_kernel_session *s,struct native_test_record *r,u32 completion)
{
    struct drm_opengpu_submit_native_binned args=r->submit;
    u32 data=test_gem(s,8192).handle;
    struct drm_opengpu_native_fragment_resources res={
        .buffers={.counter={.handle=data,.offset=128,.bytes=32},
                  .readable=1,.storage={{.handle=data,.offset=256,.bytes=64}}},
        .images={[2]={.slot=data,.flags=OPENGPU_COMPUTE_IMAGE_READ|OPENGPU_COMPUTE_IMAGE_WRITE,
            .offset=4096,.target=OPENGPU_TEXTURE_BUFFER_TARGET,
            .storage_format=14,.image_format=14,.buffer_bytes=4096,.buffer_texels=1024,
            .height=1,.depth=1,.layers=1}}};
    struct drm_opengpu_compute_image_view *v=&res.images[2];
    args.version=8;
    args.reserved[1]=(uintptr_t)&res;
    args.flags=OPENGPU_FRAGMENT_BUFFER_BOUNDS;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EOPNOTSUPP);
    s->gpu.hw.native_sources.fragment_buffers=true;
    v->slot=completion;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EINVAL);
    v->slot=data;
    v->offset=128;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EINVAL);
    v->offset=256;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EINVAL);
    v->offset=4096;
    v->buffer_texels--;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EINVAL);
    v->buffer_texels++;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EOPNOTSUPP);
    s->gpu.hw.compute_resource_flags=OPENGPU_COMPUTE_RESOURCE_BUFFER_IMAGE_SIZE_V1;
    args.flags|=OPENGPU_VERTEX_ATTRIBUTE_BOUNDS;
    assert(native_kernel_submit(s,&args,NULL,NULL)==-EOPNOTSUPP);
    s->gpu.hw.native_sources.vertex_bounds=true;
    word(original_handle(s,data)->gem.vaddr,128,21);
    word(original_handle(s,data)->gem.vaddr,256,34);
    word(original_handle(s,data)->gem.vaddr,8188,55);
    assert(!s->count && args.fence_seqno==0xfeed);
    assert(!native_kernel_submit(s,&args,NULL,NULL) && s->count==1 && args.fence_seqno!=0xfeed);
    assert(!native_kernel_original_close(s,data) && native_kernel_original_refcount(s,data)==1);
    struct opengpu_sched_job *job=native_record(s,0);
    u32 va;
    assert(!opengpu_private_snapshot_native_layered_job_address(job->native_owner,job->native_job_segment,&va));
    u32 frame=test_read_va(s,va+21*4),state=test_read_va(s,frame+292*4);
    u32 draw=test_read_va(s,va+16*4);
    assert(test_read_va(s,draw+327*4)==0x82 && r->draw[327]==2);
    u32 root=test_read_va(s,state+14*4),table=test_read_va(s,root+8*4);
    u32 storage=test_read_va(s,root+12*4),counter=test_read_va(s,root+14*4);
    assert(test_read_va(s,state+13*4)==2 && test_read_va(s,root)==0x47495202);
    assert(test_read_va(s,root+7*4)==1 && test_read_va(s,root+9*4)==table+1024);
    assert(test_read_va(s,root+11*4)==2 && test_read_va(s,root+13*4)==2);
    assert(test_read_va(s,test_read_va(s,storage+40))==34);
    assert(test_read_va(s,test_read_va(s,counter+40))==21);
    assert(test_read_va(s,table+512+38*4)==1024);
    assert(test_read_va(s,test_read_va(s,table+512+25*4)+4092)==55);
    assert(!native_kernel_run(s,0) && !native_kernel_retire(s,0,0));
    assert(!native_kernel_original_refcount(s,data));
    s->gpu.hw.compute_resource_flags=0;
    s->gpu.hw.native_sources.vertex_bounds=false;
    s->gpu.hw.native_sources.fragment_buffers=false;
}

int main(int argc,char **argv)
{
    assert(argc==1 || argc==5);
    struct native_kernel_session *s=native_kernel_session_create(7);assert(s);
    test_next_handle=2;
    u32 *code=native_kernel_original_allocate(s,1,4096);assert(code);code[0]=0x30500073;
    u32 *defaults=native_kernel_original_allocate(s,2,4096);assert(defaults);defaults[1]=0x3f123456;
    struct native_test_record *r=calloc(1,sizeof(*r));
    struct drm_opengpu_native_layered_draw_plan *plan=calloc(1,sizeof(*plan));
    struct drm_opengpu_native_completion_view view={0};
    assert(r && plan);test_record_init(s,r,1,2);plan->draw=r->plan;
    r->job[0]=0x474e4a02;r->job[2]=2;r->job[54]=1;
    r->encoded.frame.words[0]=0x474e4603;r->encoded.frame.words[2]=3;r->encoded.frame.words[299]=3;
    r->encoded.frame.words[320]=1;r->encoded.frame.words[321]=256;r->encoded.frame.words[322]=4096;
    struct opengpu_native_frame_gem layered=test_gem(s,1024*1024+16384),output=test_gem(s,16384);
    for(u32 i=0;i<r->encoded.resource_count;i++)if(r->encoded.resources[i].role==1){
        r->encoded.resources[i].gem_handle=layered.handle;r->encoded.resources[i].bytes=1024*1024;
    }
    r->draw[0]=0x474e4402;r->draw[2]=2;r->draw[34]=12;r->draw[311]=6;r->draw[508]=1;
    r->state[56]=5;
    plan->geometry_program=(struct drm_opengpu_native_program_view){.handle=1,.bytes=4};
    plan->geometry_uniforms=plan->draw.vertex_uniforms;
    const u32 meta[]={0x474e4701,1024,1,7,8,9,6,32,0,256,4,4,0,0,0,1};
    memcpy(plan->geometry_metadata,meta,sizeof(meta));
    for(u32 c=0;c<4;c++){plan->geometry_metadata[32+c]=c;plan->geometry_metadata[96+2*c]=1;plan->geometry_metadata[97+2*c]=c;}
    view.view=(struct drm_opengpu_compute_uniform_view){.handle=output.handle,.bytes=16384};
    r->submit.version=2;r->submit.plan_stride=sizeof(*plan);r->submit.plans=(uintptr_t)plan;
    r->submit.reserved[0]=(uintptr_t)&view;
    u64 seqno=r->submit.fence_seqno;
    assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EOPNOTSUPP && s->count==0 && r->submit.fence_seqno==seqno);
    /* Explicit CPU test-route enable, not hardware discovery qualification. */
    s->gpu.hw.native_layered_transport=true;
    layered_compat=true;
    assert(native_pointer_valid(0x1234) && !native_pointer_valid(0x100001234ULL));
    assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && !s->count && r->submit.fence_seqno==seqno);
    layered_compat=false;
    layered_buffer_submit(s,r,plan,output.handle);
    layered_image_submit(s,r,output.handle);
    view.reserved[1]=1;
    assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && s->count==0 && r->submit.fence_seqno==seqno);view.reserved[1]=0;
    r->submit.plan_stride=792;
    assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && s->count==0);r->submit.plan_stride=sizeof(*plan);
    r->submit.version=1;
    assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL && s->count==0);r->submit.version=2;
    assert(!native_kernel_submit(s,&r->submit,NULL,NULL) && s->count==1 && r->submit.fence_seqno!=seqno);
    struct opengpu_sched_job *job=native_record(s,0);u32 va;assert(job && job->native_owner);
    assert(!opengpu_private_snapshot_native_layered_job_address(job->native_owner,job->native_job_segment,&va));
    assert(test_read_va(s,va)==0x474e4a02 && test_read_va(s,va+8)==2);
    u32 completion=test_read_va(s,va+48*4),draw=test_read_va(s,va+16*4),node=test_read_va(s,draw+509*4);
    assert(test_read_va(s,va+49*4)==completion+16384 && test_read_va(s,node)==0x474e4701);
    u32 root=test_read_va(s,node+24*4);assert(test_read_va(s,root)==0x47555202 && test_read_va(s,root+24)==3);
    assert(native_kernel_original_refcount(s,1)>1 && native_kernel_original_refcount(s,output.handle)>1);
    assert(!native_kernel_original_close(s,1) && !native_kernel_original_close(s,output.handle));
    assert(native_kernel_original_refcount(s,1)>0 && native_kernel_original_refcount(s,output.handle)>0);
    assert(!native_kernel_run(s,0) && !native_kernel_retire(s,0,0));
    assert(native_kernel_original_refcount(s,1)==0 && native_kernel_original_refcount(s,output.handle)==0);
    assert(!native_kernel_session_destroy(s));assert(!live_allocations && !fixture_buffers);free(plan);free(r);
    sample_submit_gate();
    fragment_texture_submit_gate(false);
    fragment_texture_submit_gate(true);
    if(argc==5)compiled_geometry_submit((const char *const *)(argv+1));
    puts("layered submit: actual version2 ioctl/scheduler/GS GUR2/RX/GNY lease, strict legacy/version/view gates and original GEM close refs PASS (CPU only; modeled hardware kick)");
    return 0;
}
