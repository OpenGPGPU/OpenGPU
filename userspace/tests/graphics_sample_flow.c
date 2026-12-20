/* Private fixed112 ordinary original-Mesa bridge. The default is CPU capture;
 * the explicit LIVE build waits for independent real execution/cleanup receipts.
 * Reuse callback/linked-source helpers without running the legacy entry. */
#define OPENGPU_GRAPHICS_UNIFORM_ENTRY unused_original_graphics_flow_main
#include "graphics_uniform_flow.c"
#undef OPENGPU_GRAPHICS_UNIFORM_ENTRY
#include "opengpu_native_fs_emit.h"
#include "opengpu_native_sample_program.h"
#include "graphics_sample_kernel.h"
#include "graphics_sample_entry.h"
#include "opengpu_shader_validator.h"
#include "opengpu_texture_image_format_abi.h"
#include "tgsi/tgsi_parse.h"
static struct opengpu_native_sample_runtime sample_cache;
#ifndef OPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE
static void check_static_sample_qualifier(struct pipe_context *pipe,const char *directory,const char *output)
{
    char vs[4096],fs[4096],prefix[4096];
    assert(snprintf(vs,sizeof(vs),"%s/sample-qualifier.vert",directory)>0);
    assert(snprintf(fs,sizeof(fs),"%s/sample-qualifier.frag",directory)>0);
    assert(snprintf(prefix,sizeof(prefix),"%s/sample-qualifier",output)>0);
    void *linked=graphics_uniform_compile(vs,fs,prefix);assert(linked);
    struct opengpu_native_sample_program *program=opengpu_native_sample_program_create(
        pipe,graphics_uniform_tokens(linked,0),graphics_uniform_tokens(linked,1));
    assert(program);
    struct opengpu_native_graphics_sources source;
    assert(!opengpu_native_sample_program_sources(pipe,program,2,&source));
    assert(source.fragment_version==OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE);
    assert(source.layout[0].varyings==16 && source.layout[1].varyings==16);
    assert(source.varying_mask[1]==(UINT64_C(7)<<60));
    assert(!source.uniforms[0].active_mask && !source.uniforms[1].active_mask);
    struct pipe_opengpu_screen *screen=opengpu_screen_gpu(pipe->screen);
    const unsigned scratch_bytes=(7+4*source.layout[0].attributes+4*source.layout[0].varyings)*128*4;
    struct pipe_opengpu_resource *scratch=pipe_opengpu_resource_create(screen,scratch_bytes);
    struct pipe_opengpu_resource *positions=pipe_opengpu_resource_create(screen,48);
    assert(scratch && positions);
    struct opengpu_native_draw_request request={.context=pipe,.sources=&source,.pass=11,.generation=13,
        .state_count=1,.width=4,.height=4,.topology=4,.sample_mode=2,.count=3,.instances=1,
        .vertex_scratch={scratch,0,scratch_bytes}};
    request.attributes[0]=(struct opengpu_native_draw_attribute){.enabled=1,.components=4};
    request.bindings[0]=(struct opengpu_native_draw_binding){.view={positions,0,48},.stride=16};
    request.color_types[0]=graphics_uniform_color_type(linked,0);
    struct opengpu_native_draw_encoding encoded;
    assert(!opengpu_native_sample_draw_encode(&request,&encoded));
    assert(encoded.state.words[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_WORD]==
        OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE);
    const unsigned flat=OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_FLATMASK_WORD;
    assert(!encoded.draw.words[flat] && !encoded.draw.words[flat+1]);
    opengpu_native_sample_program_destroy(program);
    graphics_uniform_destroy(linked);

    assert(snprintf(fs,sizeof(fs),"%s/sample-qualifier-mixed.frag",directory)>0);
    assert(snprintf(prefix,sizeof(prefix),"%s/sample-qualifier-mixed",output)>0);
    linked=graphics_uniform_compile(vs,fs,prefix);assert(linked);
    const void *fragment=graphics_uniform_tokens(linked,1);
    const struct opengpu_native_fs_config config={.abi_version=OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE,
        .thread_capacity=128,.varying_slots=16,.color_slots=4,.sample_transport=1};
    struct opengpu_native_fs_program compiled;
    assert(!opengpu_native_fs_emit(fragment,tgsi_num_tokens(fragment),&config,&compiled));
    assert(compiled.varying_mask==(UINT64_C(0xff)<<56) && compiled.sample_varying_mask==(UINT64_C(0xf)<<60));
    errno=0;
    program=opengpu_native_sample_program_create(pipe,graphics_uniform_tokens(linked,0),fragment);
    if(opengpu_native_sample_fragment_interpolation(&sample_cache.limits)){
        assert(program);
        pipe->set_min_samples(pipe,4);
        assert(!opengpu_native_sample_program_sources(pipe,program,2,&source));
        assert(source.fragment_version==OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE);
        assert(source.interpolation_version==OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_PROGRAM_VERSION);
        assert(!opengpu_native_sample_draw_encode(&request,&encoded));
        assert(encoded.state.words[OPENGPU_TYPED_FRAGMENT_STATE_INTERPOLATIONPROGRAMVERSION_WORD]==
            source.interpolation_version);

        const struct pipe_rasterizer_state ordinary = {0};
        const struct pipe_rasterizer_state raster = {.multisample=1,.force_persample_interp=1};
        void *ordinary_state=pipe->create_rasterizer_state(pipe,&ordinary);
        void *state=pipe->create_rasterizer_state(pipe,&raster);
        assert(ordinary_state && state);
        pipe->bind_rasterizer_state(pipe,state);
        assert(opengpu_native_sample_draw_encode(&request,&encoded) && errno==EAGAIN);
        struct opengpu_native_graphics_sources forced;
        assert(!opengpu_native_sample_program_sources(pipe,program,2,&forced));
        assert(forced.fragment_version==source.fragment_version && !forced.interpolation_version);
        assert(forced.programs[1].handle!=source.programs[1].handle);
        request.sources=&forced;
        assert(!opengpu_native_sample_draw_encode(&request,&encoded));
        pipe->bind_rasterizer_state(pipe,ordinary_state);
        assert(opengpu_native_sample_draw_encode(&request,&encoded) && errno==EAGAIN);
        pipe->delete_rasterizer_state(pipe,state);
        pipe->delete_rasterizer_state(pipe,ordinary_state);
        pipe->set_min_samples(pipe,1);
        opengpu_native_sample_program_destroy(program);
    }else assert(!program && errno==ENOTSUP);
    pipe_opengpu_resource_destroy(screen,positions);
    pipe_opengpu_resource_destroy(screen,scratch);
    graphics_uniform_destroy(linked);
}

static void check_sample_qualifier_uniforms(struct pipe_context *pipe,const char *directory,const char *output)
{
    char vs[4096],fs[4096],prefix[4096];
    assert(snprintf(vs,sizeof(vs),"%s/sample-qualifier.vert",directory)>0);
    assert(snprintf(fs,sizeof(fs),"%s/sample-qualifier-uniform.frag",directory)>0);
    assert(snprintf(prefix,sizeof(prefix),"%s/sample-qualifier-uniform",output)>0);
    void *linked=graphics_uniform_compile(vs,fs,prefix);assert(linked);
    assert(graphics_uniform_blocks(linked,1)==1 && graphics_uniform_binding(linked,1,0)==2);
    assert(graphics_uniform_components(linked,1)==4);
    struct pipe_resource *resources[36]={0};
    unsigned offsets[36]={0},sizes[36]={0};
    resources[2]=buffer(pipe->screen,64);assert(resources[2]);
    offsets[2]=16;sizes[2]=16;
    graphics_uniform_ubos(linked,pipe,resources,offsets,sizes);
    const unsigned bias[]={0x3f800000,0x40000000,0x40400000,0x40800000};
    graphics_uniform_defaults(linked,pipe,1,bias,4);

    struct opengpu_native_sample_program *program=opengpu_native_sample_program_create(
        pipe,graphics_uniform_tokens(linked,0),graphics_uniform_tokens(linked,1));
    assert(program);
    struct opengpu_native_graphics_sources source;
    assert(!opengpu_native_sample_program_sources(pipe,program,2,&source));
    assert(source.fragment_version==OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE);
    assert(source.fragment_flat_mask==(UINT64_C(0xf)<<52));
    assert(source.varying_mask[1]==((UINT64_C(0xf)<<60)|source.fragment_flat_mask));
    const struct drm_opengpu_native_uniform_stage *uniforms=&source.uniforms[1];
    assert(uniforms->active_mask==1 && uniforms->defaults.bytes==sizeof(bias));
    assert(uniforms->blocks[0].handle==pipe_opengpu_resource_handle(opengpu_resource(resources[2])->gpu));
    assert(uniforms->blocks[0].offset==16 && uniforms->blocks[0].bytes==16);
    assert(!memcmp(bos[uniforms->defaults.handle].data+uniforms->defaults.offset,bias,sizeof(bias)));
    const struct drm_opengpu_native_program_view *view=&source.programs[1];
    const uint32_t *code=(const void *)(bos[view->handle].data+view->offset);
    assert(opengpu_native_shader_validate_words_sample_inputs(code,view->bytes/4,93*512,128,1,6,0,16,4,
        true,true,false,true));
    assert(!opengpu_native_shader_validate_words_sample_inputs(code,view->bytes/4,93*512,128,1,6,0,16,4,
        true,false,false,true));

    opengpu_native_sample_program_destroy(program);
    pipe->set_constant_buffer(pipe,PIPE_SHADER_FRAGMENT,1,false,NULL);
    pipe->set_constant_buffer(pipe,PIPE_SHADER_FRAGMENT,0,false,NULL);
    pipe_resource_reference(&resources[2],NULL);
    graphics_uniform_destroy(linked);
}

static void check_pixel_interpolation(struct pipe_context *pipe,const char *directory,const char *output,
    const char *shader,unsigned varying_components,unsigned centroid_components,bool explicit_centroid,bool requires_program)
{
    const bool program_interpolation=explicit_centroid &&
        opengpu_native_sample_fragment_interpolation(&sample_cache.limits);
    if(program_interpolation)centroid_components=0;
    char vs[4096],fs[4096],prefix[4096];
    assert(snprintf(vs,sizeof(vs),"%s/sample-qualifier.vert",directory)>0);
    assert(snprintf(fs,sizeof(fs),"%s/%s.frag",directory,shader)>0);
    assert(snprintf(prefix,sizeof(prefix),"%s/%s",output,shader)>0);
    void *linked=graphics_uniform_compile(vs,fs,prefix);assert(linked);
    struct opengpu_native_sample_program *program=opengpu_native_sample_program_create(
        pipe,graphics_uniform_tokens(linked,0),graphics_uniform_tokens(linked,1));
    if(requires_program && !program_interpolation){
        assert(!program && errno==ENOTSUP);
        graphics_uniform_destroy(linked);
        return;
    }
    assert(program);
    struct opengpu_native_graphics_sources source;
    assert(!opengpu_native_sample_program_sources(pipe,program,2,&source));
    assert(source.fragment_version==OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD);
    assert(source.varying_mask[1]==((uint64_t)varying_components<<56));
    assert(source.fragment_centroid_mask==((uint64_t)centroid_components<<56) && !source.fragment_flat_mask);
    assert(source.interpolation_version==(unsigned)program_interpolation);
    const struct drm_opengpu_native_program_view *view=&source.programs[1];
    const uint32_t *code=(const void *)(bos[view->handle].data+view->offset);
    assert(opengpu_native_shader_validate_words_primitive_inputs_profile(code,view->bytes/4,90*512,128,1,4,0,16,4,
        true,false,false,true,false,NULL,program_interpolation));

    struct pipe_opengpu_screen *screen=opengpu_screen_gpu(pipe->screen);
    const unsigned scratch_bytes=75*128*4;
    struct pipe_opengpu_resource *scratch=pipe_opengpu_resource_create(screen,scratch_bytes);
    struct pipe_opengpu_resource *positions=pipe_opengpu_resource_create(screen,48);
    assert(scratch&&positions);
    struct opengpu_native_draw_request request={.context=pipe,.sources=&source,.pass=11,.generation=13,
        .state_count=1,.width=4,.height=4,.topology=4,.sample_mode=2,.count=3,.instances=1,
        .vertex_scratch={scratch,0,scratch_bytes}};
    request.attributes[0]=(struct opengpu_native_draw_attribute){.enabled=1,.components=4};
    request.bindings[0]=(struct opengpu_native_draw_binding){.view={positions,0,48},.stride=16};
    request.color_types[0]=graphics_uniform_color_type(linked,0);
    struct opengpu_native_draw_encoding draw;
    assert(!opengpu_native_sample_draw_encode(&request,&draw));
    assert(draw.state.words[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_WORD]==
        OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD);
    const unsigned centroid=OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_CENTROIDMASK_WORD;
    assert(!draw.state.words[centroid] && draw.state.words[centroid+1]==(centroid_components<<24));
    assert(draw.state.words[OPENGPU_TYPED_FRAGMENT_STATE_INTERPOLATIONPROGRAMVERSION_WORD]==
        source.interpolation_version);
    struct opengpu_native_draw_encoding before=draw;
    const bool has_interpolation=opengpu_native_sample_fragment_interpolation(&sample_cache.limits);
    source.interpolation_version=has_interpolation?2:1;
    assert(opengpu_native_sample_draw_encode(&request,&draw)<0 && errno==(has_interpolation?EINVAL:ENOTSUP));
    assert(!memcmp(&draw,&before,sizeof(draw)));
    pipe_opengpu_resource_destroy(screen,positions);
    pipe_opengpu_resource_destroy(screen,scratch);
    opengpu_native_sample_program_destroy(program);
    graphics_uniform_destroy(linked);
}
#endif

static void sample_source_layout(struct graphics_sample_source_plan *proof,
    const struct opengpu_native_graphics_sources *sources)
{
    for(unsigned stage=0;stage<2;stage++){
        const struct opengpu_native_uniform_layout *l=&sources->layout[stage];
        const unsigned layout[5]={l->stage,l->capacity,l->attributes,l->varyings,l->colors};
        memcpy(proof->layout[stage],layout,sizeof(layout));
    }
}

static int minimum_rate_ioctl(unsigned long request,void *argument)
{
    assert(request==DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && native_session);
    const struct drm_opengpu_submit_native_binned *cmd = argument;
    if (cmd->version == OPENGPU_NATIVE_LAYERED_BUFFER_SUBMIT_VERSION) {
        assert(cmd->reserved[0] && cmd->reserved[1]);
        assert(cmd->flags == 0 || cmd->flags == (OPENGPU_FRAGMENT_BUFFER_BOUNDS |
            OPENGPU_VERTEX_ATTRIBUTE_BOUNDS | OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS));
    } else assert(cmd->version == OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION);
    int error=native_kernel_submit(native_session,argument,NULL,NULL);
    if(!error)return 0;
    errno=-error;
    return -1;
}

static void submit_minimum_rate(const struct opengpu_native_draw_request *request,
    const struct opengpu_native_draw_encoding *encoded,unsigned version,unsigned sync,
    const struct graphics_sample_entry *live)
{
    struct pipe_context *pipe=request->context;
    struct pipe_opengpu_screen *screen=opengpu_screen_gpu(pipe->screen);
    struct opengpu_native_sample_runtime runtime;
    unsigned context;
    assert(!opengpu_native_sample_context_runtime(pipe,&runtime,&context));
    enum { color, primitives, directory, pool, scratch0, scratch1, scratch2, scratch3, completion, count };
    const bool buffered = request->sources->fragment_buffers.readable != 0;
    const unsigned row=request->width*OPENGPU_TEXTURE_FORMAT_RGBA32F_BYTES*(1u<<request->sample_mode);
    const unsigned bytes[count]={[color]=64+row*request->height+64,[primitives]=4096,
        [directory]=64,[pool]=4096,[scratch0]=49152,[scratch1]=49152,[scratch2]=49152,[scratch3]=49152,
        [completion]=OPENGPU_NATIVE_LAYERED_COMPLETION_BYTES};
    struct pipe_opengpu_resource *objects[count];
    struct opengpu_native_frame_gem gem[count];
    for(unsigned i=0;i<count;i++){
        objects[i]=pipe_opengpu_resource_create(screen,bytes[i]);
        assert(objects[i]);
        gem[i]=(struct opengpu_native_frame_gem){.handle=pipe_opengpu_resource_handle(objects[i]),.bytes=bytes[i]};
    }
    void *backing=pipe_opengpu_resource_map(objects[color]);
    assert(backing);
    memset(backing,0xa5,bytes[color]);
    struct opengpu_native_sample_frame_request frame_request={.runtime=&runtime,.source_pitch={4096},.frame={
        .caps=&runtime.limits.frame,.width=request->width,.height=request->height,.samples=1u<<request->sample_mode,
        .color_mask=1,.context=context,.pass=request->pass,.generation=request->generation,.state_count=1,
        .scratch_stride=bytes[scratch0],.primitives=gem[primitives],.directory=gem[directory]}};
    frame_request.frame.attachments[0]=(struct opengpu_native_frame_attachment){
        .format=buffered ? OPENGPU_TEXTURE_FORMAT_RGBA32UI : OPENGPU_TEXTURE_FORMAT_RGBA32F,.load_op=1,.channel_mask=15,
        .image={.gem={.handle=gem[color].handle,.offset=64,.bytes=row*request->height},.row_pitch=row,.store=1}};
    frame_request.frame.pool[0]=gem[pool];
    for(unsigned engine=0;engine<4;engine++)frame_request.frame.scratch[engine]=gem[scratch0+engine];
    struct opengpu_native_frame_encoding frame;
    assert(!opengpu_native_sample_frame_encode(&frame_request,&frame));
    struct drm_opengpu_native_layered_draw_plan plan;
    assert(!opengpu_native_sample_ordinary_plan(&runtime,&encoded->plan,&plan));
    const struct drm_opengpu_compute_uniform_view lease={.handle=gem[completion].handle,.bytes=gem[completion].bytes};
    struct opengpu_native_sample_job_encoding job;
    assert(!opengpu_native_sample_job_encode(&runtime,context,request->pass,request->generation,1,&lease,&job));
    const struct opengpu_native_sample_submit_sources submission={.runtime=&runtime,.job=&job,.frame=&frame,
        .draws=&encoded->draw,.states=&encoded->state,.plans=&plan,.draw_count=1,.state_count=1,.out_syncobj=sync,
        .fragment_buffers=buffered ? &request->sources->fragment_buffers : NULL,
        .fragment_buffer_bounds=buffered && version==6};
    const unsigned fragment=request->sources->programs[1].handle;
    assert(native_original_references(fragment)==1);
    uint64_t sequence=0;
    resource_ioctl=minimum_rate_ioctl;
    if (buffered) {
        struct opengpu_native_sample_submit_sources bad = submission;
        bad.feedback_id = 1;
        assert(opengpu_native_sample_graphics_submit(pipe,&bad,&sequence)<0 && errno==EINVAL && !sequence);
        native_fragment_buffer_reply = 0;
        assert(opengpu_native_sample_graphics_submit(pipe,&submission,&sequence)<0 && errno==EOPNOTSUPP && !sequence);
        native_fragment_buffer_reply = 1;
    }
    const int error=opengpu_native_sample_graphics_submit(pipe,&submission,&sequence);
    resource_ioctl=NULL;
    if(error)fprintf(stderr,"minimum sample rate submit failed (ABI %u, %ux): %s\n",
        version,1u<<request->sample_mode,strerror(errno));
    assert(!error && sequence);
    assert(native_original_references(fragment)>1);
    assert(native_kernel_syncobj_status(native_session,sync)==0);
    assert(!graphics_sample_private_code(native_session,0,request->sources->programs,version,request->sample_mode));
#ifdef OPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE
    assert(live && live->minimum_samples);
    struct graphics_sample_source_plan proof={.draw=plan.draw,.completion=job.completion,
        .resource_count=frame.resource_count,.minimum_samples=live->minimum_samples};
    memcpy(proof.resources,frame.resources,frame.resource_count*sizeof(frame.resources[0]));
    sample_source_layout(&proof,request->sources);
    char proof_path[4096];
    assert(snprintf(proof_path,sizeof(proof_path),"%s/minimum-rate.source.json",live->output)>0);
    assert(!graphics_sample_source_plan_write(native_session,0,proof_path,&proof));
#else
    assert(!live);
    if (buffered)
        graphics_sample_check_buffers(native_session, submission.fragment_buffers, version == 6 ? 2 : 1);
    /* Release the checked owner through the modeled CPU fixture. A successful
     * fence lets successive cases reuse the same original scratch GEM. */
    assert(!native_kernel_retire(native_session,0,0));
    assert(native_original_references(fragment)==1);
    assert(native_kernel_syncobj_status(native_session,sync)==1);
#endif
    for(unsigned i=0;i<count;i++)pipe_opengpu_resource_destroy(screen,objects[i]);
}

static struct opengpu_native_sample_program *minimum_rate_program(struct pipe_context *pipe,
    const char *directory,const char *output)
{
    char vs[4096],fs[4096],prefix[4096];
    assert(snprintf(vs,sizeof(vs),"%s/sample-qualifier.vert",directory)>0);
    assert(snprintf(fs,sizeof(fs),"%s/minimum-sample-rate.frag",directory)>0);
    assert(snprintf(prefix,sizeof(prefix),"%s/minimum-sample-rate",output)>0);
    void *linked=graphics_uniform_compile(vs,fs,prefix);assert(linked);
    struct opengpu_native_sample_program *program=opengpu_native_sample_program_create(
        pipe,graphics_uniform_tokens(linked,0),graphics_uniform_tokens(linked,1));assert(program);
    assert(graphics_uniform_color_type(linked,0)==0);
    graphics_uniform_destroy(linked);
    return program;
}

static struct opengpu_native_draw_request minimum_rate_request(struct pipe_context *pipe)
{
    struct pipe_opengpu_screen *screen=opengpu_screen_gpu(pipe->screen);
    const unsigned scratch_bytes=75*128*4;
    const float triangle[12]={-1,-1,0,1,1,-1,0,1,-1,0,0,1};
    struct pipe_opengpu_resource *scratch=pipe_opengpu_resource_create(screen,scratch_bytes);
    struct pipe_opengpu_resource *positions=pipe_opengpu_resource_create(screen,sizeof(triangle));
    assert(scratch&&positions);
    void *vertices=pipe_opengpu_resource_map(positions);assert(vertices);
    memcpy(vertices,triangle,sizeof(triangle));
    struct opengpu_native_draw_request request={.context=pipe,.pass=11,.generation=13,
        .state_count=1,.width=4,.height=4,.topology=4,.count=3,.instances=1,
        .vertex_scratch={scratch,0,scratch_bytes}};
    request.attributes[0]=(struct opengpu_native_draw_attribute){.enabled=1,.components=4};
    request.bindings[0]=(struct opengpu_native_draw_binding){.view={positions,0,sizeof(triangle)},.stride=16};
    return request;
}

#ifndef OPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE
static void check_sample_fragment_buffers(struct pipe_context *original, const char *directory)
{
    struct opengpu_native_sample_word words[OPENGPU_NATIVE_SAMPLE_OBSERVATIONS];
    memcpy(words, sample_cache.observed, sizeof words);
    for (unsigned i = 0; i < OPENGPU_NATIVE_SAMPLE_OBSERVATIONS; ++i) {
        if (words[i].address == OPENGPU_COMPUTE_RESOURCE_REG_FLAGS)
            words[i].value |= OPENGPU_COMPUTE_RESOURCE_BUFFER_BOUNDS_V1 |
                OPENGPU_COMPUTE_RESOURCE_TEXEL_FETCH_BOUNDS_V1;
        if (words[i].address == OPENGPU_NATIVE_PREFLIGHT_REG_FEATURES)
            words[i].value |= OPENGPU_NATIVE_PREFLIGHT_FRAGMENT_BUFFERS | OPENGPU_NATIVE_PREFLIGHT_VERTEX_BOUNDS |
                OPENGPU_NATIVE_PREFLIGHT_TEXEL_FETCH_BOUNDS;
    }
    struct opengpu_native_sample_runtime runtime;
    assert(!opengpu_native_sample_runtime_decode(words, OPENGPU_NATIVE_SAMPLE_OBSERVATIONS, &runtime));
    assert(runtime.limits.fragment_buffers && runtime.limits.vertex_bounds && runtime.limits.texel_fetch_bounds);
    struct pipe_context *pipe = original->screen->context_create(original->screen, NULL, 0);
    assert(pipe && !opengpu_native_sample_context_bootstrap(pipe, &runtime));
    unsigned context;
    assert(!opengpu_native_sample_context_runtime(pipe, &runtime, &context));
    struct native_kernel_session *saved = native_session;
    native_session = graphics_sample_session_create(context, &runtime);
    assert(native_session);
    char vs[4096], fs[4096];
    snprintf(vs, sizeof vs, "%s/buffers.vert", directory);
    snprintf(fs, sizeof fs, "%s/buffers.frag", directory);
    void *linked = graphics_uniform_compile_buffers(vs, fs, NULL);
    assert(linked);
    const void *vertex = graphics_uniform_tokens(linked, 0), *fragment = graphics_uniform_tokens(linked, 1);
    assert(!opengpu_native_sample_program_create_buffers(pipe, vertex, fragment) && errno == EOPNOTSUPP);
    native_fragment_buffer_reply = 1;
    if (!sample_cache.limits.fragment_buffers)
        assert(!opengpu_native_sample_program_create_buffers(original, vertex, fragment) && errno == EOPNOTSUPP);
    struct opengpu_native_sample_program *program =
        opengpu_native_sample_program_create_buffers(pipe, vertex, fragment);
    assert(program);
    graphics_uniform_destroy(linked);
    struct pipe_resource *data[4];
    for (unsigned i = 0; i < 4; i++) {
        data[i] = buffer(pipe->screen, 4096);
        assert(data[i]);
        uint32_t *map = pipe_opengpu_resource_map(opengpu_resource(data[i])->gpu);
        assert(map);
        for (unsigned j = 0; j < 1024; ++j) map[j] = (i + 1) * 1000 + j;
        if (i == 2) map[7] = 0;
    }
    struct pipe_shader_buffer views[] = {{data[0], 256, 4}, {data[1], 512, 20}};
    struct pipe_shader_buffer counter = {data[2], 16, 32};
    pipe->set_shader_buffers(pipe, PIPE_SHADER_FRAGMENT, 0, 2, views, 2);
    pipe->set_hw_atomic_buffers(pipe, 0, 1, &counter);
    struct opengpu_native_draw_request request = minimum_rate_request(pipe);
    request.sample_mode = 2;
    request.color_types[0] = 1;
    struct pipe_opengpu_screen *screen = opengpu_screen_gpu(pipe->screen);
    int fd = pipe_opengpu_screen_fd(screen);
    unsigned sync;
    assert(!opengpu_sync_create(fd, &sync) && !native_kernel_syncobj_register(native_session, sync));
    unsigned handles[3];
    for (unsigned i = 0; i < 3; ++i) {
        struct opengpu_native_graphics_sources source;
        pipe->set_min_samples(pipe, i == 1 ? 2 : 1);
        views[0].buffer = data[i ? 3 : 0];
        pipe->set_shader_buffers(pipe, PIPE_SHADER_FRAGMENT, 0, 1, views, 0);
        assert(!opengpu_native_sample_program_sources(pipe, program, 2, &source));
        const unsigned version = i == 1 ? 6 : 4;
        assert(source.fragment_version == version && source.dynamic_sample_rate == (i == 1));
        const struct drm_opengpu_native_fragment_buffers *b = &source.fragment_buffers;
        assert(b->readable == 3 && b->writable == 2 && b->counter.bytes == 32);
        assert(b->storage[0].handle == pipe_opengpu_resource_handle(opengpu_resource(views[0].buffer)->gpu));
        handles[i] = source.programs[1].handle;
        request.sources = &source;
        struct opengpu_native_draw_encoding draw;
        if (i == 1) {
            request.bindings[0].view.bytes = 43;
            assert(opengpu_native_sample_draw_encode(&request, &draw) < 0 && errno == EINVAL);
            graphics_texel_bounds_reply = 1;
            assert(!opengpu_pipe_set_graphics_texel_fetch_bounds(pipe, 1));
            vertex_bounds_reply = 1;
            assert(!opengpu_pipe_set_vertex_attribute_bounds(pipe, 1));
        }
        assert(!opengpu_native_sample_draw_encode(&request, &draw));
        assert(draw.draw.words[327] == 2 && draw.plan.bindings[0].bytes == (i == 1 ? 43 : 48));
        submit_minimum_rate(&request, &draw, version, sync, NULL);
        if (i == 1) {
            graphics_texel_bounds_reply = 0;
            assert(!opengpu_pipe_set_graphics_texel_fetch_bounds(pipe, 0));
            vertex_bounds_reply = 0;
            assert(!opengpu_pipe_set_vertex_attribute_bounds(pipe, 0));
            assert(opengpu_native_sample_draw_encode(&request, &draw) < 0 && errno == EINVAL);
            request.bindings[0].view.bytes = 48;
        }
    }
    assert(handles[0] != handles[1] && handles[0] == handles[2]);
    assert(!opengpu_sync_destroy(fd, sync));
    pipe_opengpu_resource_destroy(screen, request.bindings[0].view.resource);
    pipe_opengpu_resource_destroy(screen, request.vertex_scratch.resource);
    opengpu_native_sample_program_destroy(program);
    for (unsigned i = 0; i < 4; ++i) pipe_resource_reference(&data[i], NULL);
    pipe->destroy(pipe);
    native_fragment_buffer_reply = 0;
    assert(!native_kernel_session_destroy(native_session));
    native_session = saved;
    puts("Layered fragment buffer submissions passed ABI4 to ABI6 to ABI4 with storage rebinding");
}

static void check_minimum_sample_rate(struct pipe_context *pipe,const char *directory,const char *output)
{
    struct opengpu_native_sample_program *program=minimum_rate_program(pipe,directory,output);
    const unsigned pixel_version=OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD;
    const unsigned sample_version=OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE;
    struct opengpu_native_graphics_sources pixel,sampled,current;
    assert(!opengpu_native_sample_program_sources(pipe,program,2,&pixel));
    assert(pixel.fragment_version==pixel_version);
    assert(!pixel.dynamic_sample_rate && !pixel.fragment_centroid_mask);

    struct pipe_opengpu_screen *screen=opengpu_screen_gpu(pipe->screen);
    const int fd=pipe_opengpu_screen_fd(screen);
    unsigned sync;
    assert(!opengpu_sync_create(fd,&sync));
    assert(!native_kernel_syncobj_register(native_session,sync));
    struct opengpu_native_draw_request request=minimum_rate_request(pipe);
    request.sample_mode=2;request.sources=&pixel;
    struct opengpu_native_draw_encoding draw,before;
    assert(!opengpu_native_sample_draw_encode(&request,&draw));before=draw;
    submit_minimum_rate(&request,&draw,pixel_version,sync,NULL);
    assert(pipe->set_min_samples);
    pipe->set_min_samples(pipe,2);
    assert(opengpu_native_sample_draw_encode(&request,&draw)<0 && errno==EAGAIN &&
        !memcmp(&before,&draw,sizeof(draw)));
    assert(!opengpu_native_sample_program_sources(pipe,program,2,&sampled));
    assert(sampled.fragment_version==sample_version);
    assert(sampled.dynamic_sample_rate && !sampled.fragment_centroid_mask);
    assert(sampled.programs[1].handle!=pixel.programs[1].handle);
    request.sources=&sampled;
    assert(!opengpu_native_sample_draw_encode(&request,&draw));
    submit_minimum_rate(&request,&draw,sample_version,sync,NULL);

    pipe->set_min_samples(pipe,3);
    request.sample_mode=1;request.sources=&current;
    assert(!opengpu_native_sample_program_sources(pipe,program,1,&current));
    assert(!memcmp(current.programs,sampled.programs,sizeof(current.programs)));
    assert(!opengpu_native_sample_draw_encode(&request,&draw));
    submit_minimum_rate(&request,&draw,sample_version,sync,NULL);
    request.sample_mode=0;
    assert(!opengpu_native_sample_program_sources(pipe,program,0,&current));
    assert(!memcmp(current.programs,pixel.programs,sizeof(current.programs)));
    assert(!opengpu_native_sample_draw_encode(&request,&draw));
    submit_minimum_rate(&request,&draw,pixel_version,sync,NULL);
    pipe->set_min_samples(pipe,1);
    request.sample_mode=2;request.sources=&sampled;
    before=draw;
    assert(opengpu_native_sample_draw_encode(&request,&draw)<0 && errno==EAGAIN &&
        !memcmp(&before,&draw,sizeof(draw)));
    assert(!opengpu_native_sample_program_sources(pipe,program,2,&current));
    assert(!memcmp(current.programs,pixel.programs,sizeof(current.programs)));
    request.sources=&current;
    assert(!opengpu_native_sample_draw_encode(&request,&draw));
    submit_minimum_rate(&request,&draw,pixel_version,sync,NULL);
    assert(!opengpu_sync_destroy(fd,sync));
    pipe_opengpu_resource_destroy(screen,request.bindings[0].view.resource);
    pipe_opengpu_resource_destroy(screen,request.vertex_scratch.resource);
    opengpu_native_sample_program_destroy(program);
    puts("ACTUAL_MINIMUM_SAMPLE_RATE_SUBMIT_PASS records=5 samples=1,2,4 originalMesaABI4And6=true GPU=false");
}

static void check_explicit_sample_offset(struct pipe_context *pipe,const char *directory,const char *output)
{
    char vs[4096],fs[4096],prefix[4096];
    assert(snprintf(vs,sizeof(vs),"%s/sample-qualifier.vert",directory)>0);
    assert(snprintf(fs,sizeof(fs),"%s/explicit-sample-offset.frag",directory)>0);
    assert(snprintf(prefix,sizeof(prefix),"%s/explicit-sample-offset",output)>0);
    void *linked=graphics_uniform_compile(vs,fs,prefix);assert(linked);
    struct opengpu_native_sample_program *program=opengpu_native_sample_program_create(
        pipe,graphics_uniform_tokens(linked,0),graphics_uniform_tokens(linked,1));
    if(!opengpu_native_sample_fragment_interpolation(&sample_cache.limits)){
        assert(!program && errno==ENOTSUP);
        graphics_uniform_destroy(linked);
        return;
    }
    assert(program);
    uint32_t defaults[16]={0};
    unsigned count=graphics_uniform_components(linked,1);
    assert(count>=3 && count<=16);
    graphics_uniform_defaults(linked,pipe,1,defaults,count);
    graphics_uniform_destroy(linked);
    for(unsigned sampled=0;sampled<=1;sampled++){
        pipe->set_min_samples(pipe,1+sampled);
        struct opengpu_native_graphics_sources source;
        assert(!opengpu_native_sample_program_sources(pipe,program,2,&source));
        const unsigned version=sampled?6:4;
        assert(source.fragment_version==version && source.dynamic_sample_rate==sampled);
        assert(source.varying_mask[1]==(UINT64_C(15)<<56));
        assert(!source.fragment_centroid_mask && !source.fragment_flat_mask);
        assert(source.interpolation_version==OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_PROGRAM_VERSION);
        const struct drm_opengpu_native_program_view *view=&source.programs[1];
        const uint32_t *code=(const void *)(bos[view->handle].data+view->offset);
        const unsigned words=view->bytes/4, bytes=(sampled?93:90)*512;
        assert(opengpu_native_shader_validate_words_primitive_inputs_profile(code,words,bytes,128,1,version,
            0,16,4,true,true,false,true,false,NULL,true));
        assert(!opengpu_native_shader_validate_words_primitive_inputs_profile(code,words,bytes,128,1,version,
            0,16,4,true,true,false,true,false,NULL,false));
        unsigned modes[4]={0};
        for(unsigned i=0;i<words;i++){
            if((code[i]&0xfc00007f)!=0x8800002b)continue;
            const unsigned mode=(code[i]>>12)&7;
            assert(mode>=1 && mode<=3);
            if(mode==3)assert(((code[i]>>20)&31)==28);
            modes[mode]++;
        }
        /* Mesa retains xy, xyz and xyzw destination masks in these TGSI ops. */
        assert(modes[1]==2 && modes[2]==3 && modes[3]==4);
    }
    pipe->set_min_samples(pipe,1);
    pipe->set_constant_buffer(pipe,PIPE_SHADER_FRAGMENT,0,false,NULL);
    opengpu_native_sample_program_destroy(program);
}
#else
static void prepare_minimum_rate_live(struct pipe_context *pipe,const struct graphics_sample_entry *entry)
{
    struct opengpu_native_sample_program *program=minimum_rate_program(pipe,entry->sources,entry->output);
    struct opengpu_native_draw_request request=minimum_rate_request(pipe);
    request.sample_mode=entry->samples==4?2:entry->samples==2?1:0;
    struct opengpu_native_graphics_sources sources;
    assert(pipe->set_min_samples);
    pipe->set_min_samples(pipe,entry->minimum_samples);
    assert(!opengpu_native_sample_program_sources(pipe,program,request.sample_mode,&sources));
    const bool sampled=entry->samples>1 && entry->minimum_samples>1;
    const unsigned abi=sampled?OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE:
        OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD;
    assert(sources.fragment_version==abi && sources.dynamic_sample_rate==sampled);
    request.sources=&sources;
    struct opengpu_native_draw_encoding draw;
    assert(!opengpu_native_sample_draw_encode(&request,&draw));
    native_program_inputs(&sources,"minimum-rate",entry->output);
    struct pipe_opengpu_screen *screen=opengpu_screen_gpu(pipe->screen);
    const int fd=pipe_opengpu_screen_fd(screen);
    unsigned sync;
    assert(!opengpu_sync_create(fd,&sync));
    assert(!native_kernel_syncobj_register(native_session,sync));
    submit_minimum_rate(&request,&draw,abi,sync,entry);
    assert(!opengpu_sync_destroy(fd,sync));
    pipe_opengpu_resource_destroy(screen,request.bindings[0].view.resource);
    pipe_opengpu_resource_destroy(screen,request.vertex_scratch.resource);
    opengpu_native_sample_program_destroy(program);
    for(unsigned stage=0;stage<2;stage++)assert(native_original_references(sources.programs[stage].handle)==1);
}
#endif
/* Separate compiler observation, written before private-plan construction.
 * Uses the unchanged actual Mesa linked-reflection accessors. */
static int sample_compiler_reflection(void *linked,const char *path)
{
    FILE *f=fopen(path,"wx");if(!f)return -1;
    fputs("{\"schema\":\"opengpu-linked-graphics-reflection-v1\",\"stages\":[",f);
    for(unsigned stage=0;stage<2;stage++){
        fprintf(f,"%s{\"stage\":%u,\"defaultComponents\":%u,\"bindings\":[",stage?",":"",stage,graphics_uniform_components(linked,stage));
        for(unsigned block=0;block<graphics_uniform_blocks(linked,stage);block++)fprintf(f,"%s%u",block?",":"",graphics_uniform_binding(linked,stage,block));
        fputs("]}",f);
    }
    fputs("]}\n",f);int e=ferror(f)?-1:0;
    if(fclose(f))e=-1;
    if(e)remove(path);
    return e;
}

#ifndef OPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE
/* Inspect flags at the ioctl boundary without sending the synthetic profile
 * to the ordinary owner or changing the original source capture. */
static uint32_t sample_expected_bounds;
static unsigned sample_bounds_calls;
static int sample_flags_ioctl(unsigned long request,void *argument)
{
    const struct drm_opengpu_submit_native_binned *command=argument;
    assert(request==DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && command->version==2);
    assert(command->flags==sample_expected_bounds);
    sample_bounds_calls++;
    return 0;
}
static void sample_uniform_policy(struct pipe_context *pipe,
    const struct opengpu_native_sample_submit_sources *source)
{
    struct opengpu_native_sample_word words[OPENGPU_NATIVE_SAMPLE_OBSERVATIONS];
    struct opengpu_native_sample_runtime runtime;
    memcpy(words,source->runtime->observed,sizeof(words));
    for(unsigned i=0;i<OPENGPU_NATIVE_SAMPLE_OBSERVATIONS;i++) {
        if(words[i].address==0x3ac)words[i].value=255;
        if(words[i].address==OPENGPU_NATIVE_PREFLIGHT_REG_FEATURES)
            words[i].value|=OPENGPU_NATIVE_PREFLIGHT_VERTEX_BOUNDS | OPENGPU_NATIVE_PREFLIGHT_TEXEL_FETCH_BOUNDS;
    }
    assert(!opengpu_native_sample_runtime_decode(words,OPENGPU_NATIVE_SAMPLE_OBSERVATIONS,&runtime));
    struct pipe_context *other=pipe->screen->context_create(pipe->screen,NULL,0);
    assert(other && !opengpu_native_sample_context_bootstrap(other,&runtime));
    unsigned context;
    assert(!opengpu_native_sample_context_runtime(other,&runtime,&context) && runtime.limits.uniform_bounds);
    struct opengpu_native_sample_job_encoding job;
    assert(!opengpu_native_sample_job_encode(&runtime,context,11,13,1,&source->job->completion.view,&job));
    struct opengpu_native_sample_submit_sources copy=*source;
    copy.runtime=&runtime;
    copy.job=&job;
    int (*saved)(unsigned long,void *)=resource_ioctl;
    resource_ioctl=sample_flags_ioctl;
    unsigned calls=sample_bounds_calls;
    uint64_t sequence=0xabcd;
    graphics_bounds_reply=1;
    assert(!opengpu_pipe_set_graphics_uniform_bounds(other,1));
    if(!source->runtime->limits.uniform_bounds){
        assert(!opengpu_pipe_set_graphics_uniform_bounds(pipe,1));
        assert(opengpu_native_sample_graphics_submit(pipe,source,&sequence)<0 && errno==EOPNOTSUPP);
        assert(sequence==0xabcd && sample_bounds_calls==calls);
        assert(!opengpu_pipe_set_graphics_uniform_bounds(pipe,0));
    }
    sample_expected_bounds=1;
    assert(!opengpu_native_sample_graphics_submit(other,&copy,&sequence));
    vertex_bounds_reply=1;
    assert(runtime.limits.vertex_bounds && !opengpu_pipe_set_vertex_attribute_bounds(other,1));
    if(!source->runtime->limits.vertex_bounds){
        assert(!opengpu_pipe_set_vertex_attribute_bounds(pipe,1));
        assert(opengpu_native_sample_graphics_submit(pipe,source,&sequence)<0 && errno==EOPNOTSUPP);
        assert(sample_bounds_calls==calls+1);
        assert(!opengpu_pipe_set_vertex_attribute_bounds(pipe,0));
    }
    sample_expected_bounds=5;
    assert(!opengpu_native_sample_graphics_submit(other,&copy,&sequence));
    graphics_texel_bounds_reply=1;
    assert(runtime.limits.texel_fetch_bounds && !opengpu_pipe_set_graphics_texel_fetch_bounds(other,1));
    if(!source->runtime->limits.texel_fetch_bounds){
        assert(!opengpu_pipe_set_graphics_texel_fetch_bounds(pipe,1));
        assert(opengpu_native_sample_graphics_submit(pipe,source,&sequence)<0 && errno==EOPNOTSUPP);
        assert(sample_bounds_calls==calls+2);
        assert(!opengpu_pipe_set_graphics_texel_fetch_bounds(pipe,0));
    }
    sample_expected_bounds|=OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS;
    assert(!opengpu_native_sample_graphics_submit(other,&copy,&sequence));
    graphics_texel_bounds_reply=0;
    sequence=0xabcd;
    assert(opengpu_native_sample_graphics_submit(other,&copy,&sequence)<0 && errno==EOPNOTSUPP);
    assert(sequence==0xabcd && sample_bounds_calls==calls+3);
    assert(!opengpu_pipe_set_graphics_texel_fetch_bounds(other,0));
    vertex_bounds_reply=0;
    assert(opengpu_native_sample_graphics_submit(other,&copy,&sequence)<0 && errno==EOPNOTSUPP);
    assert(!opengpu_pipe_set_vertex_attribute_bounds(other,0));
    sample_expected_bounds=0;
    assert(!opengpu_native_sample_graphics_submit(pipe,source,&sequence));
    graphics_bounds_reply=0;
    assert(opengpu_native_sample_graphics_submit(other,&copy,&sequence)<0 && errno==EOPNOTSUPP);
    assert(sample_bounds_calls==calls+4);
    resource_ioctl=saved;
    other->destroy(other);
}
#endif

static void sample_metadata(struct pipe_context *pipe,const struct opengpu_native_graphics_sources *sources,
    struct pipe_resource *input,unsigned color_type,const char *directory,const char *prefix,
    struct native_graphics_source_record *record,const unsigned reflection[2][12])
{
    struct pipe_opengpu_screen *screen=opengpu_screen_gpu(pipe->screen);unsigned context;
    struct opengpu_native_sample_runtime actual;assert(!opengpu_native_sample_context_runtime(pipe,&actual,&context));
    assert(!memcmp(actual.observed,sample_cache.observed,sizeof(actual.observed)));
    struct pipe_opengpu_resource *scratch=pipe_opengpu_resource_create(screen,15*128*4);assert(scratch);
    struct opengpu_native_draw_request request={.context=pipe,.sources=sources,.pass=11,.generation=13,
        .state_count=1,.token=0x12345678,.width=4,.height=4,.topology=4,.count=3,.instances=1,
        .vertex_scratch={scratch,0,15*128*4}};
    request.attributes[0]=(struct opengpu_native_draw_attribute){.enabled=1,.components=4};
    request.bindings[0]=(struct opengpu_native_draw_binding){.view={opengpu_resource(input)->gpu,4,48},.stride=16};
    request.color_types[0]=color_type;
    struct opengpu_native_draw_encoding encoded,before;assert(!opengpu_native_sample_draw_encode(&request,&encoded));before=encoded;
    const struct pipe_blend_state coverage={.alpha_to_coverage=1};
    void *blend=pipe->create_blend_state(pipe,&coverage);assert(blend);
    pipe->bind_blend_state(pipe,blend);
    assert(!opengpu_native_sample_draw_encode(&request,&encoded) && !memcmp(&encoded,&before,sizeof(before)));
    request.sample_mode=1;
    if(opengpu_native_sample_alpha_to_coverage(&actual.limits)){
        assert(!opengpu_native_sample_draw_encode(&request,&encoded));
        assert(encoded.state.words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_WORD]==
            OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_ALPHA_TO_COVERAGE);
    }else{
        assert(opengpu_native_sample_draw_encode(&request,&encoded)<0 && errno==ENOTSUP &&
            !memcmp(&encoded,&before,sizeof(before)));
    }
    pipe->bind_blend_state(pipe,NULL);pipe->delete_blend_state(pipe,blend);
    request.sample_mode=0;encoded=before;
    assert(!memcmp(&encoded.plan.vertex_uniforms,&sources->uniforms[0],sizeof(sources->uniforms[0])) &&
        !memcmp(&encoded.plan.fragment_uniforms,&sources->uniforms[1],sizeof(sources->uniforms[1])));
    struct drm_opengpu_native_layered_draw_plan plan;assert(!opengpu_native_sample_ordinary_plan(&actual,&encoded.plan,&plan));
    const unsigned allocation_bytes[8]={384,65536,4096,4096,8192,8192,8192,8192};
    struct pipe_opengpu_resource *objects[9];struct opengpu_native_frame_gem windows[8];
    for(unsigned i=0;i<9;i++){
        unsigned bytes=i==8?16384:allocation_bytes[i];objects[i]=pipe_opengpu_resource_create(screen,bytes);assert(objects[i]);
        void *map=pipe_opengpu_resource_map(objects[i]);assert(map);memset(map,i?0:0x5a,bytes);
        if(i<8)windows[i]=(struct opengpu_native_frame_gem){.handle=pipe_opengpu_resource_handle(objects[i]),.bytes=bytes};
    }
    struct opengpu_native_sample_frame_request frame_request={.runtime=&actual,.source_pitch={256},.frame={
        .caps=&actual.limits.frame,.width=4,.height=4,.samples=1,.color_mask=1,.context=context,.pass=11,.generation=13,
        .state_count=1,.scratch_stride=8192,.primitives=windows[1],.directory=windows[2]}};
    frame_request.frame.attachments[0]=(struct opengpu_native_frame_attachment){.format=26,.load_op=1,.channel_mask=15,
        .image={.gem={.handle=windows[0].handle,.offset=64,.bytes=256},.row_pitch=64,.store=1}};
    frame_request.frame.pool[0]=windows[3];for(unsigned i=0;i<4;i++)frame_request.frame.scratch[i]=windows[4+i];
    struct opengpu_native_frame_encoding frame;assert(!opengpu_native_sample_frame_encode(&frame_request,&frame));
    struct opengpu_native_sample_job_encoding job;
    const struct drm_opengpu_compute_uniform_view completion={.handle=pipe_opengpu_resource_handle(objects[8]),.bytes=16384};
    assert(!opengpu_native_sample_job_encode(&actual,context,11,13,1,&completion,&job));
    const float triangle[12]={-1,-1,0,1,3,-1,0,1,-1,3,0,1};
    memcpy((uint8_t *)pipe_opengpu_resource_map(opengpu_resource(input)->gpu)+4,triangle,sizeof(triangle));
    const void *records[]={&job.job,&encoded.draw,&encoded.state,&frame.frame};
    const unsigned sizes[]={512,2048,512,2048};const char *names[]={"gnj","gnd","gfs","gnf"};
    for(unsigned i=0;i<4;i++){char path[4096];assert(snprintf(path,sizeof(path),"%s/%s.%s",directory,prefix,names[i])>0);
        FILE *f=fopen(path,"wx");assert(f && fwrite(records[i],1,sizes[i],f)==sizes[i] && !fclose(f));}
    unsigned sync;assert(!opengpu_sync_create(pipe_opengpu_screen_fd(screen),&sync));
    assert(!native_kernel_syncobj_register(native_session,sync));
    struct opengpu_native_sample_submit_sources submission={.runtime=&actual,.job=&job,.frame=&frame,
        .draws=&encoded.draw,.states=&encoded.state,.plans=&plan,.draw_count=1,.state_count=1,.out_syncobj=sync};
#ifndef OPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE
    sample_uniform_policy(pipe,&submission);
#endif
    uint64_t sequence=0x53535353;native_source_record=record;resource_ioctl=native_actual_transport;
    struct opengpu_native_sample_job_encoding bad=job;bad.job.words[127]=1;submission.job=&bad;
    assert(opengpu_native_sample_graphics_submit(pipe,&submission,&sequence)<0 && sequence==0x53535353);
    submission.job=&job;
    record->width=record->height=4;record->color_handle=windows[0].handle;record->color_offset=64;record->color_bytes=256;record->row_pitch=64;
    assert(!opengpu_native_sample_graphics_submit(pipe,&submission,&sequence) && sequence);
    assert(!graphics_sample_private_code(native_session,native_kernel_records-1,sources->programs,
        OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTER,0));
    struct graphics_sample_source_plan proof={.draw=plan.draw,.completion=job.completion,.resource_count=frame.resource_count};
    memcpy(proof.resources,frame.resources,frame.resource_count*sizeof(frame.resources[0]));
    memcpy(proof.bindings,reflection,sizeof(proof.bindings));
    sample_source_layout(&proof,sources);
    char proof_path[4096];assert(snprintf(proof_path,sizeof(proof_path),"%s/record-%u.source-plan.json",directory,native_kernel_records-1)>0);
    assert(!graphics_sample_source_plan_write(native_session,native_kernel_records-1,proof_path,&proof));
    resource_ioctl=NULL;native_source_record=NULL;
    assert(!opengpu_sync_destroy(pipe_opengpu_screen_fd(screen),sync));
    request.attributes[1].enabled=1;
    assert(opengpu_native_sample_draw_encode(&request,&encoded)<0 && !memcmp(&encoded,&before,sizeof(before)));
    for(unsigned i=0;i<9;i++)pipe_opengpu_resource_destroy(screen,objects[i]);
    pipe_opengpu_resource_destroy(screen,scratch);
}

static void close_sample_session(void)
{
    for(unsigned h=1;h<next_bo;h++)if(bos[h].native_owned)maybe_free(h);
    assert(!native_kernel_session_destroy(native_session));native_session=NULL;
    native_original_allocate=NULL;native_original_close=NULL;native_original_refcount=NULL;
    no_leaks();
}

int main(int argc,char **argv)
{
    struct graphics_sample_entry entry;
    if(graphics_sample_entry_options(argc,argv,&entry)){
        fputs("ordinary112 entry requires its explicit CPU or LIVE argument/environment contract\n",stderr);return 2;
    }
    if(graphics_sample_profile_read(entry.profile,&sample_cache)){
        fputs("ordinary112 entry requires an exact protected112 profile\n",stderr);return 2;
    }
    uint64_t oldfeatures=features;features&=~OPENGPU_DRIVER_FEATURE_NATIVE_BINNED;
    struct pipe_screen *screen=opengpu_drm_screen_create(7,NULL);assert(screen);
    struct pipe_context *pipe=screen->context_create(screen,NULL,0);assert(pipe);
    assert(!opengpu_native_graphics_context_id(pipe));
    struct opengpu_native_runtime legacy;assert(opengpu_native_runtime_query(pipe_opengpu_screen_fd(opengpu_screen_gpu(screen)),&legacy)<0 && errno==ENOTSUP);
    assert(!opengpu_native_sample_context_bootstrap(pipe,&sample_cache));
    assert(opengpu_native_sample_context_bootstrap(pipe,&sample_cache)<0 && errno==EBUSY);
    struct opengpu_native_sample_runtime runtime;unsigned context;
    assert(!opengpu_native_sample_context_runtime(pipe,&runtime,&context) && context);
    assert(!opengpu_native_graphics_context_id(pipe)); /* private bootstrap never authorizes old route */
    native_session=graphics_sample_session_create(context,&runtime);assert(native_session);
    native_original_allocate=native_allocate_original;native_original_close=native_close_original;native_original_refcount=native_original_references;
#ifdef OPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE
    if(entry.minimum_samples){
        prepare_minimum_rate_live(pipe,&entry);
        pipe->destroy(pipe);
        screen->destroy(screen);features=oldfeatures;
        if(graphics_sample_minimum_rate_host_execute(native_session,entry.output))return 1;
        close_sample_session();
        printf("ACTUAL_MINIMUM_RATE_LIVE_RETIRED samples=%u minimum=%u originalMesa=true observed=true\n",
            entry.samples,entry.minimum_samples);
        return 0;
    }
#endif
    char vertex[4096],fragment[4096],prefix[4096];
    assert(snprintf(vertex,sizeof(vertex),"%s/full.vert",entry.sources)>0);
    assert(snprintf(fragment,sizeof(fragment),"%s/full.frag",entry.sources)>0);
    assert(snprintf(prefix,sizeof(prefix),"%s/full",entry.output)>0);
    void *linked=graphics_uniform_compile(vertex,fragment,prefix);assert(linked && graphics_uniform_color_type(linked,0)==1);
    unsigned reflection[2][12];
    for(unsigned stage=0;stage<2;stage++)for(unsigned slot=0;slot<12;slot++)reflection[stage][slot]=graphics_uniform_binding(linked,stage,slot);
    char reflection_path[4096];assert(snprintf(reflection_path,sizeof(reflection_path),"%s/compiler-reflection.json",entry.output)>0);
    assert(!sample_compiler_reflection(linked,reflection_path));
#ifndef OPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE
    check_minimum_sample_rate(pipe,entry.sources,entry.output);
    assert(!native_kernel_session_destroy(native_session));
    native_session=graphics_sample_session_create(context,&runtime);assert(native_session);
    check_static_sample_qualifier(pipe,entry.sources,entry.output);
    check_sample_qualifier_uniforms(pipe,entry.sources,entry.output);
    check_pixel_interpolation(pipe,entry.sources,entry.output,"pixel-sample-mask",7,7,false,false);
    check_pixel_interpolation(pipe,entry.sources,entry.output,"explicit-centroid",15,3,true,false);
    check_pixel_interpolation(pipe,entry.sources,entry.output,"explicit-centroid-conflict",15,0,true,true);
    check_explicit_sample_offset(pipe,entry.sources,entry.output);
#endif
    struct pipe_resource *resources[36];unsigned offsets[36],sizes[36];
    for(unsigned binding=0;binding<36;binding++){
        resources[binding]=buffer(screen,20480);assert(resources[binding]);offsets[binding]=4+64*(binding%16);sizes[binding]=16384;
        uint32_t *data=pipe_opengpu_resource_map(opengpu_resource(resources[binding])->gpu);assert(data);
        for(unsigned word=0;word<5120;word++)data[word]=0x3eadbeef;
        for(unsigned word=0;word<4096;word++)data[offsets[binding]/4+word]=value(binding,word);
    }
    graphics_uniform_ubos(linked,pipe,resources,offsets,sizes);
    uint32_t defaults[1024];
    for(unsigned stage=0;stage<2;stage++){
        for(unsigned word=0;word<1024;word++)defaults[word]=value(40+stage,word);
        graphics_uniform_defaults(linked,pipe,stage,defaults,1024);memset(defaults,0x77,sizeof(defaults));
    }
    assert(!opengpu_native_graphics_program_create(pipe,graphics_uniform_tokens(linked,0),graphics_uniform_tokens(linked,1)));
    struct opengpu_native_sample_program *program=opengpu_native_sample_program_create(pipe,
        graphics_uniform_tokens(linked,0),graphics_uniform_tokens(linked,1));assert(program);
    struct opengpu_native_graphics_sources sources,first;
    struct native_graphics_source_record observations[2];
    for(unsigned index=0;index<2;index++){
        if(index){
            /* Rebind a true original UBO and default, retaining first-owner snapshots. */
            struct pipe_resource *old=resources[35];resources[35]=buffer(screen,20480);assert(resources[35]);offsets[35]=68;
            uint32_t *data=(uint32_t *)((uint8_t *)pipe_opengpu_resource_map(opengpu_resource(resources[35])->gpu)+68);
            for(unsigned word=0;word<4096;word++)data[word]=value(35,word);
            data[0]^=0x12345678;
            graphics_uniform_ubos(linked,pipe,resources,offsets,sizes);pipe_resource_reference(&old,NULL);
            for(unsigned word=0;word<1024;word++)defaults[word]=value(40,word);
            defaults[0]^=0xfedc1234;
            graphics_uniform_defaults(linked,pipe,0,defaults,1024);memset(defaults,0x77,sizeof(defaults));
        }
        assert(!opengpu_native_sample_program_sources(pipe,program,0,&sources));
        assert(sources.programs[0].bytes==294*4 && sources.programs[1].bytes==286*4);
        if(!index)first=sources;else assert(!memcmp(first.programs,sources.programs,sizeof(first.programs)));
        for(unsigned stage=0;stage<2;stage++){
            assert(sources.uniforms[stage].active_mask==4095 && sources.uniforms[stage].defaults.bytes==4096);
            for(unsigned slot=0;slot<12;slot++)assert(sources.uniforms[stage].blocks[slot].bytes==16384);
        }
        native_original_inputs(&observations[index],resources,offsets,sources.uniforms);
        sample_metadata(pipe,&sources,resources[12],graphics_uniform_color_type(linked,0),entry.output,index?"native-next":"native",&observations[index],reflection);
        if(!index)native_program_inputs(&sources,"real",entry.output);
    }
    assert(native_kernel_records==2);
#ifndef OPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE
    /* Leave the original two owner captures and their sync IDs unchanged. */
    check_sample_fragment_buffers(pipe,entry.sources);
#endif
    unsigned codes[2]={sources.programs[0].handle,sources.programs[1].handle};
    opengpu_native_sample_program_destroy(program);pipe->destroy(pipe);
    for(unsigned binding=0;binding<36;binding++)pipe_resource_reference(&resources[binding],NULL);
    screen->destroy(screen);features=oldfeatures;
    assert(native_original_references(codes[0])==2 && native_original_references(codes[1])==2);
#ifdef OPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE
    /* Both original program views are still retained by the two protected
     * jobs after Gallium release. This call never supplies a CPU control peer. */
    if(graphics_sample_graphics_host_execute(native_session,entry.output,sources.programs)){
        fputs("ordinary112 LIVE owner exchange failed; no cleanup or success inferred\n",stderr);return 1;
    }
#else
    assert(!graphics_sample_cpu_capture(native_session,entry.output,observations));
#endif
    graphics_uniform_destroy(linked);
    close_sample_session();
#ifdef OPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE
    puts("ACTUAL_SAMPLE_GRAPHICS_LIVE_RETIRED records=2 originalMesaABI1=true originalGUR=true completionBytes=16384 observed=true");
#else
    puts("ACTUAL_SAMPLE_GRAPHICS_CPU_CAPTURE_PASS records=2 originalMesaABI1=true originalGUR=true completionBytes=16384 GPU=false hardwareKick=modeled");
#endif
    return 0;
}
