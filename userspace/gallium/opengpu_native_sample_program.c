/* SPDX-License-Identifier: MIT */
#include "opengpu_native_sample_program.h"
#include "opengpu_native_graphics_internal.h"
#include "opengpu_internal.h"
#include "pipe/p_context.h"
#include "tgsi/tgsi_parse.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

struct opengpu_native_sample_variant {
    struct opengpu_native_ordinary_fragment fragment;
    bool allow_vertex_textures;
    struct tgsi_token vertex_tokens[];
};

struct opengpu_native_sample_program {
    struct pipe_context *context;
    struct opengpu_native_graphics_program *pixel, *sample, *sample_with_center_inputs;
    struct opengpu_native_sample_variant *pending_sample;
};

enum sample_input_location {
    sample_input_location_fixed,
    sample_input_location_center,
    sample_input_location_sample,
};
static struct opengpu_native_runtime compiler_runtime(const struct opengpu_native_sample_runtime *r)
{
    const unsigned pixel_mask = opengpu_native_sample_pixel_mask(&r->limits)
        ? (1u << OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_FRAGMENT_VERSION) : 0;
    return (struct opengpu_native_runtime){.frame=r->limits.frame,.shader={
        .capacity=r->limits.capacity,.attributes=16,.bindings=16,
        .varyings=opengpu_native_sample_varying_slots(r),.colors=4,
        .vertex_versions=OPENGPU_NATIVE_LAYOUT_VERTEX_VERSIONS,
        .fragment_versions=OPENGPU_NATIVE_LAYOUT_FRAGMENT_VERSIONS |
            (1u<<OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE) | pixel_mask}};
}
int opengpu_native_sample_runtime_query(int fd, struct opengpu_native_sample_runtime *runtime)
{
    uint32_t values[OPENGPU_NATIVE_SAMPLE_OBSERVATIONS];
    struct opengpu_native_sample_word words[OPENGPU_NATIVE_SAMPLE_OBSERVATIONS];
    if (!runtime) { errno = EINVAL; return -1; }
    if (opengpu_native_sample_caps(fd, values))
        return -1;
    for (unsigned i = 0; i < OPENGPU_NATIVE_SAMPLE_OBSERVATIONS; ++i)
        words[i] = (struct opengpu_native_sample_word){opengpu_native_sample_discovery_register(i), values[i]};
    int error = opengpu_native_sample_runtime_decode(words, OPENGPU_NATIVE_SAMPLE_OBSERVATIONS, runtime);
    if (!error)
        return 0;
    errno = -error;
    return -1;
}
int opengpu_native_sample_context_bootstrap(struct pipe_context *pipe,const struct opengpu_native_sample_runtime *runtime)
{
    if(!pipe || opengpu_native_sample_runtime_validate(runtime)){errno=EPROTO;return -1;}
    struct opengpu_native_runtime c=compiler_runtime(runtime);
    return opengpu_native_sample_cache_install(pipe,runtime,sizeof(*runtime),&c.shader);
}
int opengpu_native_sample_context_runtime(struct pipe_context *pipe,struct opengpu_native_sample_runtime *out,unsigned *id)
{
    struct opengpu_native_sample_runtime value;unsigned context;
    if(!out || !id){errno=EINVAL;return -1;}
    if(opengpu_native_sample_cache_read(pipe,&value,sizeof(value),&context))return -1;
    if(!context || opengpu_native_sample_runtime_validate(&value)){errno=EPROTO;return -1;}
    *out=value;*id=context;return 0;
}
void opengpu_native_sample_program_destroy(struct opengpu_native_sample_program *program)
{
    if(!program)return;
    opengpu_native_graphics_program_destroy(program->pixel);
    opengpu_native_graphics_program_destroy(program->sample);
    opengpu_native_graphics_program_destroy(program->sample_with_center_inputs);
    free(program->pending_sample);
    free(program);
}

enum fragment_resources {
    fragment_uniforms,
    fragment_textures,
    fragment_buffers,
};

static int compile_fragment(const void *fs,unsigned words,unsigned version,bool interpolation,uint64_t center,
    enum fragment_resources resources,const struct opengpu_native_tess_texture_link *arrays,
    struct opengpu_native_ordinary_fragment *out)
{
    if(resources==fragment_buffers) return opengpu_native_fragment_uniform_compile_buffers(fs,words,version,interpolation,center,out);
    if(resources==fragment_textures)
        return opengpu_native_fragment_uniform_compile_direct_textures(fs,words,version,interpolation,center,arrays,out);
    return opengpu_native_fragment_uniform_compile_ordinary(fs,words,version,interpolation,center,out);
}

static struct opengpu_native_sample_program *sample_program_create(struct pipe_context *pipe,
    const void *vs,const void *fs,enum fragment_resources resources,
    const struct opengpu_native_tess_texture_link *arrays,bool allow_vertex_textures)
{
    struct opengpu_native_sample_runtime r;unsigned id;
    if(!vs||!fs){errno=EINVAL;return NULL;}
    if(opengpu_native_sample_context_runtime(pipe,&r,&id))return NULL;
    const bool buffers = resources==fragment_buffers;
    if(buffers && (!r.limits.fragment_buffers ||
        !opengpu_has_native_fragment_buffers(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen))))) {
        errno=EOPNOTSUPP;
        return NULL;
    }
    struct opengpu_native_runtime c=compiler_runtime(&r);
    const unsigned sample_builtins=OPENGPU_FRAGMENT_SAMPLE_ID|OPENGPU_FRAGMENT_SAMPLE_POSITION;
    const unsigned fs_words=tgsi_num_tokens(fs);
    const bool interpolation=opengpu_native_sample_fragment_interpolation(&r.limits);
    struct opengpu_native_ordinary_fragment sampled;
    const bool can_sample=!compile_fragment(fs,fs_words,OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE,
        interpolation,0,resources,arrays,&sampled);
    const bool static_sample=can_sample&&
        (sampled.sample_varyings||(sampled.program.metadata.used_sysvals&sample_builtins));
    struct opengpu_native_sample_program *program=calloc(1,sizeof(*program));
    if(!program)return NULL;
    program->context=pipe;
    const bool checked_resources=buffers || (can_sample && sampled.samplers.used);
    if(static_sample&&!sampled.center_varyings){
        program->sample=opengpu_native_graphics_program_create_checked(pipe,vs,fs,&c,&sampled,allow_vertex_textures);
        if(!program->sample)goto fail;
        return program;
    }
    if(static_sample){
        /* Static sample execution and explicit per-sample raster state can
         * select distinct locations for the ordinary smooth inputs. */
        struct opengpu_native_ordinary_fragment centered;
        if(compile_fragment(fs,fs_words,OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE,
            interpolation,sampled.center_varyings,resources,arrays,&centered)){
            errno=ENOTSUP;
            goto fail;
        }
        program->sample_with_center_inputs=opengpu_native_graphics_program_create_checked(pipe,vs,fs,&c,&centered,allow_vertex_textures);
        if(!program->sample_with_center_inputs)goto fail;
    }else{
        if (!checked_resources)
            program->pixel=opengpu_native_graphics_program_create_checked(pipe,vs,fs,&c,NULL,allow_vertex_textures);
        if(!program->pixel&&(checked_resources||errno==ENOTSUP)){
            struct opengpu_native_ordinary_fragment pixel;
            bool compiled=!compile_fragment(fs,fs_words,OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD,
                interpolation,0,resources,arrays,&pixel);
            if(!compiled && opengpu_native_sample_pixel_mask(&r.limits))
                compiled=!compile_fragment(fs,fs_words,OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_FRAGMENT_VERSION,
                    interpolation,0,resources,arrays,&pixel) &&
                    pixel.program.metadata.writes_sample_mask;
            if(compiled) {
                program->pixel=opengpu_native_graphics_program_create_checked(pipe,vs,fs,&c,&pixel,allow_vertex_textures);
            } else
                errno = ENOTSUP;
        }
        if(!program->pixel)goto fail;
    }
    if(can_sample){
        /* Retain the linked VS for lazy publication of the ABI6 variant. */
        size_t bytes=tgsi_num_tokens(vs)*sizeof(struct tgsi_token);
        struct opengpu_native_sample_variant *variant=malloc(sizeof(*variant)+bytes);
        if(!variant)goto fail;
        variant->fragment=sampled;
        variant->allow_vertex_textures=allow_vertex_textures;
        memcpy(variant->vertex_tokens,vs,bytes);
        program->pending_sample=variant;
    }
    return program;
fail:
    { int saved=errno;opengpu_native_sample_program_destroy(program);errno=saved;return NULL; }
}

struct opengpu_native_sample_program *opengpu_native_sample_program_create(struct pipe_context *pipe,
    const void *vs,const void *fs)
{
    return sample_program_create(pipe,vs,fs,fragment_uniforms,NULL,false);
}

struct opengpu_native_sample_program *opengpu_native_sample_program_create_buffers(struct pipe_context *pipe,
    const void *vs,const void *fs)
{
    return sample_program_create(pipe,vs,fs,fragment_buffers,NULL,false);
}

struct opengpu_native_sample_program *opengpu_native_sample_program_create_textured(struct pipe_context *pipe,
    const void *vs,const void *fs,const struct opengpu_native_tess_texture_link *arrays,bool allow_vertex_textures)
{
    return sample_program_create(pipe,vs,fs,fragment_textures,arrays,allow_vertex_textures);
}

static bool dynamic_sample_rate(struct pipe_context *pipe,unsigned sample_mode)
{
    return sample_mode && opengpu_native_sample_min_samples(pipe)>1;
}

static unsigned sample_input_location(struct pipe_context *pipe,unsigned sample_mode)
{
    return sample_mode && opengpu_native_sample_force_interpolation(pipe)
        ? sample_input_location_sample : sample_input_location_center;
}

int opengpu_native_sample_program_sources(struct pipe_context *pipe,struct opengpu_native_sample_program *program,
    unsigned sample_mode,struct opengpu_native_graphics_sources *out)
{
    struct opengpu_native_sample_runtime r;unsigned id;
    if(!program||pipe!=program->context||sample_mode>2||!out){errno=EINVAL;return -1;}
    if(opengpu_native_sample_context_runtime(pipe,&r,&id))return -1;
    struct opengpu_native_runtime c=compiler_runtime(&r);
    const bool dynamic=program->pixel&&dynamic_sample_rate(pipe,sample_mode);
    const unsigned location=program->sample_with_center_inputs ? sample_input_location(pipe,sample_mode)
                                                               : sample_input_location_fixed;
    const bool sampled=dynamic||!program->pixel;
    if(sampled&&location!=sample_input_location_center&&!program->sample){
        struct opengpu_native_sample_variant *variant=program->pending_sample;
        if(!variant){errno=ENOTSUP;return -1;}
        program->sample=opengpu_native_graphics_program_create_checked(pipe,
            variant->vertex_tokens,NULL,&c,&variant->fragment,variant->allow_vertex_textures);
        if(!program->sample)return -1;
        free(variant);
        program->pending_sample=NULL;
    }
    const struct opengpu_native_graphics_program *selected=location==sample_input_location_center
        ? program->sample_with_center_inputs : sampled ? program->sample : program->pixel;
    if(opengpu_native_graphics_program_sources_checked(pipe,selected,&c,opengpu_native_sample_uniform_sources,out))return -1;
    out->dynamic_sample_rate=dynamic;
    out->sample_input_location=location;
    return 0;
}
int opengpu_native_sample_draw_encode(const struct opengpu_native_draw_request *request,struct opengpu_native_draw_encoding *out)
{
    struct opengpu_native_sample_runtime r;unsigned id;
    if(!request||!request->sources||request->sample_mode>2){errno=EINVAL;return -1;}
    if(opengpu_native_sample_context_runtime(request->context,&r,&id))return -1;
    if(request->center_coverage && (!request->sample_mode || !opengpu_native_sample_center_coverage(&r.limits))){
        errno=ENOTSUP;return -1;
    }
    const unsigned raster_mode=request->center_coverage?0:request->sample_mode;
    const struct opengpu_native_graphics_sources *source=request->sources;
    const bool sampled=source->fragment_version==OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE;
    if(source->dynamic_sample_rate>1||(!sampled&&source->dynamic_sample_rate)){errno=EINVAL;return -1;}
    if((!sampled||source->dynamic_sample_rate)&&sampled!=dynamic_sample_rate(request->context,raster_mode)){
        errno=EAGAIN;return -1;
    }
    if(source->sample_input_location){
        if(!sampled||source->dynamic_sample_rate||source->sample_input_location>sample_input_location_sample){
            errno=EINVAL;return -1;
        }
        if(source->sample_input_location!=sample_input_location(request->context,raster_mode)){
            errno=EAGAIN;return -1;
        }
    }
    const bool alpha_to_coverage=raster_mode &&
        opengpu_native_sample_alpha_to_coverage_enabled(request->context);
    if(alpha_to_coverage && !opengpu_native_sample_alpha_to_coverage(&r.limits)){errno=ENOTSUP;return -1;}
    struct opengpu_native_runtime c=compiler_runtime(&r);
    if(opengpu_native_draw_encode_checked(request,&c,id,alpha_to_coverage,
            opengpu_native_sample_fragment_interpolation(&r.limits),out))return -1;
    if(request->center_coverage)
        out->state.words[OPENGPU_TYPED_FRAGMENT_STATE_RASTERMASK_WORD]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_WORD;
    return 0;
}
int opengpu_native_sample_graphics_submit(struct pipe_context *pipe,const struct opengpu_native_sample_submit_sources *s,uint64_t *sequence)
{
    struct opengpu_native_sample_runtime r;unsigned id;
    if(!pipe || !s || !sequence || !s->runtime || !s->job || !s->frame || !s->states ||
        !s->state_count || !s->out_syncobj || (s->draw_count && (!s->draws || !s->plans)) ||
        (s->textures && (!s->draw_count || !s->textures->count)) ||
        (s->fragment_buffers && s->fragment_resources) ||
        ((s->fragment_buffers || s->fragment_resources) && (!s->draw_count || s->textures || s->feedback_id)) ||
        (s->fragment_buffer_bounds && !s->fragment_buffers && !s->fragment_resources) ||
        (s->feedback_id && !s->draw_count) || (s->feedback_flags && !s->feedback_id) ||
        (s->feedback_flags & ~OPENGPU_NATIVE_LAYERED_FEEDBACK_DISCARD) ||
        (uint64_t)s->draw_count*2048>UINT32_MAX || (uint64_t)s->state_count*512>UINT32_MAX ||
        s->frame->resource_count>OPENGPU_NATIVE_FRAME_MAX_RESOURCES){errno=EINVAL;return -1;}
    if(opengpu_native_sample_context_runtime(pipe,&r,&id))return -1;
    if(opengpu_native_sample_runtime_validate(s->runtime) ||
        memcmp(r.observed,s->runtime->observed,sizeof(r.observed))){errno=EPROTO;return -1;}
    const uint32_t *job=s->job->job.words;
    struct opengpu_native_sample_job_encoding canonical;
    if(opengpu_native_sample_job_encode(&r,id,job[OPENGPU_NATIVE_LAYERED_JOB_JOB_IDENTITY_PASS_WORD],job[OPENGPU_NATIVE_LAYERED_JOB_JOB_IDENTITY_GENERATION_WORD],s->draw_count,&s->job->completion.view,&canonical) ||
        memcmp(&canonical,s->job,sizeof(canonical)) || s->frame->frame.words[0]!=OPENGPU_NATIVE_LAYERED_FRAME_MAGIC ||
        s->frame->frame.words[2]!=3){errno=EINVAL;return -1;}
    for(unsigned i=0;i<s->draw_count;i++){
        struct drm_opengpu_native_layered_draw_plan ordinary;
        if(opengpu_native_sample_ordinary_plan(&r,&s->plans[i].draw,&ordinary) ||
            memcmp(&ordinary,&s->plans[i],sizeof(ordinary))){errno=EINVAL;return -1;}
    }
    const struct drm_opengpu_native_layered_feedback feedback = {
        .textures = (uintptr_t)s->textures, .feedback_id = s->feedback_id, .flags = s->feedback_flags,
    };
    uint32_t flags=0;
    if(s->draw_count && opengpu_native_graphics_flags(pipe,&flags))return -1;
    if(((flags & OPENGPU_GRAPHICS_UNIFORM_BOUNDS) && !r.limits.uniform_bounds) ||
        ((flags & OPENGPU_VERTEX_ATTRIBUTE_BOUNDS) && !r.limits.vertex_bounds) ||
        ((flags & OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS) && !r.limits.texel_fetch_bounds)){
        errno=EOPNOTSUPP;return -1;
    }
    if (s->fragment_resources && !opengpu_has_native_fragment_images(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen)))) {
        errno = EOPNOTSUPP; return -1;
    }
    if (s->fragment_buffers || s->fragment_resources) {
        if (!r.limits.fragment_buffers) { errno = EOPNOTSUPP; return -1; }
        if (opengpu_native_fragment_buffer_flags(pipe, s->fragment_buffer_bounds, &flags)) return -1;
    }
    const struct drm_opengpu_submit_native_binned command={
        .flags=flags,
        .version=s->fragment_resources ? OPENGPU_NATIVE_LAYERED_IMAGE_SUBMIT_VERSION :
            s->fragment_buffers ? OPENGPU_NATIVE_LAYERED_BUFFER_SUBMIT_VERSION :
            s->feedback_id ? OPENGPU_NATIVE_LAYERED_FEEDBACK_SUBMIT_VERSION :
            s->textures ? OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION : OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION,
        .context_id=id,
        .in_syncobj=s->in_syncobj,.out_syncobj=s->out_syncobj,.job=(uintptr_t)&s->job->job,
        .frame=(uintptr_t)&s->frame->frame,.draws=(uintptr_t)s->draws,.draws_bytes=(uint64_t)s->draw_count*2048,
        .states=(uintptr_t)s->states,.states_bytes=(uint64_t)s->state_count*512,
        .plans=(uintptr_t)s->plans,.plan_count=s->draw_count,.plan_stride=sizeof(*s->plans),
        .resources=(uintptr_t)s->frame->resources,.resource_count=s->frame->resource_count,
        .resource_stride=sizeof(*s->frame->resources),
        .reserved={(uintptr_t)&s->job->completion,
            s->fragment_resources ? (uintptr_t)s->fragment_resources :
            s->fragment_buffers ? (uintptr_t)s->fragment_buffers :
            s->feedback_id ? (uintptr_t)&feedback : (uintptr_t)s->textures}};
    return opengpu_native_submit(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen)),&command,sequence);
}
