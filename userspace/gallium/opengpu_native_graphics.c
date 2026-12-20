/* SPDX-License-Identifier: MIT */
#include "opengpu_native_graphics.h"
#include "opengpu_native_graphics_internal.h"
#include "opengpu_internal.h"
#include "opengpu_native_sample_transport_abi.h"
#include "pipe/p_context.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

struct opengpu_native_graphics_program {
    struct pipe_context *context;
    struct opengpu_native_runtime runtime;
    struct opengpu_native_uniform_layout layout[2];
    struct opengpu_native_uniform_program shader[2];
    struct pipe_opengpu_resource *code[2];
    struct opengpu_native_fragment_buffer_usage buffers;
    uint64_t fragment_flat_mask, fragment_centroid_mask, fragment_linear_mask;
    unsigned fragment_version, fragment_writes_depth, interpolation_version, advanced_blend_modes;
};

void opengpu_native_graphics_program_destroy(struct opengpu_native_graphics_program *program)
{
    if (!program) return;
    for (unsigned stage=0;stage<2;stage++)
        if (program->code[stage]) pipe_opengpu_resource_destroy(
            opengpu_screen_gpu(program->context->screen),program->code[stage]);
    free(program);
}

struct opengpu_native_graphics_program *opengpu_native_graphics_program_create_checked(
    struct pipe_context *pipe, const void *vertex_tokens, const void *fragment_tokens,
    const struct opengpu_native_runtime *runtime, const struct opengpu_native_ordinary_fragment *ordinary,
    bool allow_vertex_textures)
{
    const struct opengpu_native_fragment_program_v2 *fragment=ordinary?&ordinary->program:NULL;
    if (!pipe || !vertex_tokens || (!fragment_tokens && !fragment) || !runtime) { errno=EINVAL;return NULL; }
    if (fragment) {
        const unsigned version=fragment->metadata.abi_version;
        if ((version!=OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE &&
            version!=OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_FRAGMENT_VERSION &&
            version!=OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD) ||
            !(runtime->shader.fragment_versions & (1u<<version)) ||
            fragment->metadata.thread_capacity!=runtime->shader.capacity ||
            !fragment->words || fragment->words>512) { errno=ENOTSUP;return NULL; }
    }
    struct opengpu_native_graphics_program *program=calloc(1,sizeof(*program));
    if (!program) return NULL;
    program->context=pipe;
    struct pipe_opengpu_screen *screen=opengpu_screen_gpu(pipe->screen);
    const void *tokens[2]={vertex_tokens,fragment_tokens};
    bool vertex_textures=false;
    program->runtime=*runtime;
    program->fragment_version=OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTER;
    for (unsigned stage=0;stage<2;stage++) {
        if (stage==1 && fragment) {
            const struct opengpu_native_fragment_metadata_v2 *metadata=&fragment->metadata;
            program->layout[1]=(struct opengpu_native_uniform_layout){.stage=1,.capacity=metadata->thread_capacity,
                .varyings=metadata->varying_slots,.colors=metadata->color_slots};
            program->shader[1].words=fragment->words;
            memcpy(program->shader[1].code,fragment->code,fragment->words*sizeof(uint32_t));
            memcpy(program->shader[1].constant_bytes,metadata->constant_bytes,sizeof(metadata->constant_bytes));
            program->shader[1].varying_mask=metadata->varying_mask;
            program->shader[1].color_mask=metadata->output_color_mask;
            program->shader[1].samplers=ordinary->samplers;
            program->fragment_version=metadata->abi_version;
            program->fragment_writes_depth=metadata->writes_depth;
            program->fragment_centroid_mask=metadata->centroid_mask;
            program->fragment_linear_mask=ordinary->linear_mask;
            program->interpolation_version=ordinary->interpolation_version;
            program->advanced_blend_modes = ordinary->advanced_blend_modes;
        } else if (opengpu_native_uniform_compile(tokens[stage],stage,program->runtime.shader.capacity,
                &program->layout[stage],&program->shader[stage])) {
            if (stage || !allow_vertex_textures ||
                opengpu_native_vertex_uniform_compile_direct_textures(vertex_tokens,program->runtime.shader.capacity,
                    &program->layout[0],&program->shader[0])) { errno=ENOTSUP;goto fail; }
            vertex_textures=true;
        }
        const struct opengpu_native_uniform_layout *layout=&program->layout[stage];
        if (layout->attributes>program->runtime.shader.attributes ||
            layout->varyings>program->runtime.shader.varyings ||
            layout->colors>program->runtime.shader.colors) { errno=ENOTSUP;goto fail; }
    }
    /* Both stages use the same varying prefix. Re-emit with that layout;
     * changing metadata after emission would shift FS color/control arrays. */
    unsigned varyings=program->layout[0].varyings>program->layout[1].varyings ?
        program->layout[0].varyings:program->layout[1].varyings;
    for (unsigned stage=0;stage<2;stage++) if (program->layout[stage].varyings!=varyings) {
        program->layout[stage].varyings=varyings;
        const int error = !stage && vertex_textures
            ? opengpu_native_vertex_uniform_emit_direct_textures(vertex_tokens,&program->layout[0],&program->shader[0])
            : opengpu_native_uniform_emit(tokens[stage],&program->layout[stage],&program->shader[stage]);
        if (error) {
            errno=ENOTSUP;goto fail;
        }
    }
    /* The producer must supply each varying component the fragment program reads. */
    if (program->shader[1].varying_mask & ~program->shader[0].varying_mask) { errno=EINVAL;goto fail; }
    program->fragment_flat_mask=fragment?fragment->metadata.flat_mask:program->shader[1].varying_mask;
    for (unsigned stage=0;stage<2;stage++) {
        unsigned bytes=program->shader[stage].words*4;
        program->code[stage]=pipe_opengpu_resource_create(screen,bytes);
        if (!program->code[stage]) goto fail;
        void *mapping=pipe_opengpu_resource_map(program->code[stage]);
        if (!mapping) goto fail;
        memcpy(mapping,program->shader[stage].code,bytes);
    }
    return program;
fail:
    { int saved=errno;opengpu_native_graphics_program_destroy(program);errno=saved;return NULL; }
}

int opengpu_native_graphics_program_sources_checked(struct pipe_context *pipe,
    const struct opengpu_native_graphics_program *program, const struct opengpu_native_runtime *runtime,
    int (*uniforms)(struct pipe_context *,const unsigned [2][13],struct drm_opengpu_native_uniform_stage [2]),
    struct opengpu_native_graphics_sources *output)
{
    struct opengpu_native_graphics_sources result={0};
    unsigned required[2][13];
    if (!pipe || !program || !output || !runtime || !uniforms || pipe!=program->context) { errno=EINVAL;return -1; }
    result.runtime=*runtime;
    if (memcmp(&result.runtime,&program->runtime,sizeof(result.runtime))) { errno=EPROTO;return -1; }
    for (unsigned stage=0;stage<2;stage++) {
        result.layout[stage]=program->layout[stage];
        result.programs[stage].handle=pipe_opengpu_resource_handle(program->code[stage]);
        result.programs[stage].bytes=program->shader[stage].words*4;
        memcpy(required[stage],program->shader[stage].constant_bytes,sizeof(required[stage]));
        result.varying_mask[stage]=program->shader[stage].varying_mask;
        result.samplers[stage]=program->shader[stage].samplers;
    }
    result.color_mask=program->shader[1].color_mask;
    result.fragment_flat_mask=program->fragment_flat_mask;
    result.fragment_centroid_mask=program->fragment_centroid_mask;
    result.fragment_linear_mask=program->fragment_linear_mask;
    result.fragment_version=program->fragment_version;
    result.fragment_writes_depth=program->fragment_writes_depth;
    result.interpolation_version=program->interpolation_version;
    result.advanced_blend_modes = program->advanced_blend_modes;
    if ((program->buffers.reads || program->buffers.writes || program->buffers.counter_reads) &&
        opengpu_native_fragment_buffer_sources(pipe, &program->buffers, &result.fragment_buffers)) return -1;
    if (uniforms(pipe,required,result.uniforms)) return -1;
    *output=result;
    return 0;
}

struct opengpu_native_graphics_program *opengpu_native_graphics_program_create_buffers(
    struct pipe_context *pipe, const void *vs, const void *fs, unsigned words)
{
    struct opengpu_native_runtime runtime;
    struct opengpu_native_ordinary_fragment fragment;
    struct opengpu_native_fragment_buffer_usage usage;
    if (!pipe || !vs || !fs || !words) { errno = EINVAL; return NULL; }
    int fd = pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen));
    if (!opengpu_has_native_fragment_buffers(fd)) { errno = EOPNOTSUPP; return NULL; }
    if (opengpu_native_runtime_query(fd, &runtime)) return NULL;
    if (opengpu_native_fragment_uniform_compile_buffers(fs, words,
            OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD,
            false, 0, &fragment, &usage)) {
        errno = ENOTSUP;
        return NULL;
    }
    struct opengpu_native_graphics_program *program =
        opengpu_native_graphics_program_create_checked(pipe, vs, fs, &runtime, &fragment, false);
    if (program) program->buffers = usage;
    return program;
}

struct opengpu_native_graphics_program *opengpu_native_graphics_program_create(
    struct pipe_context *pipe,const void *vs,const void *fs)
{
    struct opengpu_native_runtime runtime;
    if(!pipe || !vs || !fs){errno=EINVAL;return NULL;}
    if(opengpu_native_runtime_query(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen)),&runtime))return NULL;
    return opengpu_native_graphics_program_create_checked(pipe,vs,fs,&runtime,NULL,false);
}
int opengpu_native_graphics_program_sources(struct pipe_context *pipe,
    const struct opengpu_native_graphics_program *program,struct opengpu_native_graphics_sources *out)
{
    struct opengpu_native_runtime runtime;
    if(!pipe || !program || !out || pipe!=program->context){errno=EINVAL;return -1;}
    if(opengpu_native_runtime_query(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen)),&runtime))return -1;
    return opengpu_native_graphics_program_sources_checked(pipe,program,&runtime,opengpu_native_graphics_uniform_sources,out);
}
