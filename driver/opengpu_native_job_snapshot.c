// SPDX-License-Identifier: GPL-2.0
/* Rebuild a raw GNJ graph using only typed, retained original-GEM sources. */
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include "opengpu_native_job_snapshot.h"
#include "opengpu_native_layered_snapshot.h"
#include "opengpu_native_layered_abi.h"
#include "opengpu_native_geometry_abi.h"
#include "opengpu_geometry_snapshot.h"
#include "opengpu_native_input_snapshot.h"
#include "opengpu_native_graph_alias.h"
#include "opengpu_native_program_snapshot.h"
#include "opengpu_native_uniform_snapshot.h"
#include "opengpu_native_advanced_blend_gfs.h"
#include "opengpu_native_binned_abi.h"
#include "opengpu_typed_fragment_state_abi.h"
#include "opengpu_native_sample_transport_features.h"
#include "opengpu_six_stage_texture_snapshot.h"
#include "opengpu_private_snapshot.h"
#include "opengpu_protected_feedback.h"
#define J(n) OPENGPU_NATIVE_BINNED_JOB_##n##_WORD
#define D(n) OPENGPU_NATIVE_BINNED_DRAW_DRAW_##n##_WORD
#define F(n) OPENGPU_TYPED_FRAGMENT_STATE_##n##_WORD
#define FW(n) OPENGPU_NATIVE_BINNED_FRAME_FRAME_##n##_WORD
static u32 get(const void *record,u32 word)
{
    const unsigned char *p=(const unsigned char *)record+4u*word;
    return (u32)p[0]|((u32)p[1]<<8)|((u32)p[2]<<16)|((u32)p[3]<<24);
}
static void put(void *record,u32 word,u32 value)
{
    unsigned char *p=(unsigned char *)record+4u*word;
    p[0]=value;p[1]=value>>8;p[2]=value>>16;p[3]=value>>24;
}

static int native_job_resolve_texture(void *context,const struct drm_opengpu_compute_uniform_view *view,
    struct opengpu_native_frame_backing *backing)
{
    const struct opengpu_native_job_copy *copy=context;
    return copy->resolve(copy->context,view->handle,backing);
}
static bool header(const void *record,u32 magic,u32 bytes)
{
    const u32 expected[]={magic,bytes,1,16,16,16,4,4};
    u32 i;
    for(i=0;i<8;++i)if(get(record,i)!=expected[i])return false;
    for(;i<16;++i)if(get(record,i))return false;
    return true;
}
static bool layered_header(const void *record,u32 magic,u32 version,u32 bytes,u32 first_reserved)
{
    if(get(record,0)!=magic || get(record,1)!=bytes || get(record,2)!=version)return false;
    for(u32 i=3;i<8;++i)if(get(record,i)!=(i<6?16u:4u))return false;
    for(u32 i=first_reserved;i<16;++i)if(get(record,i))return false;
    return true;
}
static bool all_zero(const void *raw,size_t bytes)
{
    const u8 *p=raw;
    for(size_t i=0;i<bytes;++i)if(p[i])return false;
    return true;
}
static bool identity(const void *record,u32 context_word,u32 pass_word,u32 generation_word,
                     const struct opengpu_native_job_source *s)
{
    return get(record,context_word)==s->context && get(record,pass_word)==s->pass &&
        get(record,generation_word)==s->generation;
}
static int reloc(struct opengpu_private_snapshot *o,u32 from,u64 offset,u32 word,
                 u32 to,u64 addend,bool limit)
{
    if(offset>(u64)(~(size_t)0)-4u*word)return -ERANGE;
    return opengpu_private_snapshot_relocate(o,from,(size_t)offset+4u*word,to,addend,
        limit?OPENGPU_PRIVATE_SNAPSHOT_LIMIT33:OPENGPU_PRIVATE_SNAPSHOT_VA32);
}

#include "opengpu_native_fragment_buffers.inc"

static int fragment_image_permissions(const struct opengpu_native_job_source *s, u32 state,
    struct opengpu_native_program_profile *profile)
{
    const u32 features=s->fragment_image_features;
    if(!s->fragment_resources)return 0;
    profile->fragment_image_readable=opengpu_native_job_image_mask(s,state,OPENGPU_COMPUTE_IMAGE_READ);
    profile->fragment_image_writable=opengpu_native_job_image_mask(s,state,OPENGPU_COMPUTE_IMAGE_WRITE);
    for(unsigned i=0;i<OPENGPU_COMPUTE_IMAGE_UNITS;i++){
        const struct drm_opengpu_compute_image_view *v=&s->fragment_resources[state].images[i];
        const u32 bit=1u<<i;
        if(!v->slot)continue;
        if(v->target==OPENGPU_TEXTURE_BUFFER_TARGET){
            if(!(features&OPENGPU_COMPUTE_RESOURCE_BUFFER_IMAGE_SIZE_V1))return -EOPNOTSUPP;
            profile->fragment_buffer_images|=bit;
        }
        if(v->target!=OPENGPU_TEXTURE_BUFFER_TARGET && (features&OPENGPU_COMPUTE_RESOURCE_IMAGE_DIMENSIONS_V1))
            profile->fragment_image_dimensions|=bit;
        if(!(features&OPENGPU_COMPUTE_RESOURCE_IMAGE_ATOMICS) ||
           !(profile->fragment_image_readable & profile->fragment_image_writable & bit))continue;
        if(v->image_format==OPENGPU_TEXTURE_FORMAT_R32UI || v->image_format==OPENGPU_TEXTURE_FORMAT_R32I)
            profile->fragment_image_atomics|=bit;
        if(v->image_format==OPENGPU_TEXTURE_FORMAT_R32F && (features&OPENGPU_COMPUTE_RESOURCE_IMAGE_FLOAT_EXCHANGE))
            profile->fragment_float_exchange|=bit;
    }
    return 0;
}

static int validate_draw_feedback(const struct opengpu_native_feedback_source *feedback,
    const struct drm_opengpu_native_program_view *program, const void *draw,
    const struct opengpu_native_job_copy *copy)
{
    struct opengpu_native_frame_backing backing;
    const u32 topology = get(draw, D(VERTEX_GEOMETRY_TOPOLOGY));
    const u32 varyings = get(draw, D(VERTEX_GEOMETRY_VERTEX_VARYINGSLOTS));
    /* GND1 groups point, line and triangle topology values in that order. */
    const u32 kind = !topology ? 0 : topology <= 3 ? 1 : 2;

    if (get(draw, 0) != OPENGPU_NATIVE_BINNED_DRAW_MAGIC ||
        topology > 6 || kind != feedback->layout.kind || varyings > 16)
        return -EINVAL;
    int ret = copy->resolve(copy->context, program->handle, &backing);
    if (ret)
        return ret;
    if (program->offset > backing.bytes || program->bytes > backing.bytes - program->offset ||
        backing.physical + program->offset != feedback->program_physical ||
        program->bytes != feedback->program_bytes || program->entry_offset != feedback->program_entry)
        return -EINVAL;
    for (unsigned i = 0; i < OPENGPU_TF_INTERLEAVED_COMPONENTS; i++) {
        const u32 selector = feedback->layout.selectors[i];
        if (selector >= 4 + 4 * varyings && selector != OPENGPU_FEEDBACK_SOURCE_WORDS - 1)
            return -EINVAL;
    }
    return 0;
}

int opengpu_native_job_snapshot_build(struct opengpu_private_snapshot *owner,
    const struct opengpu_native_job_source *s,const struct opengpu_native_job_copy *copy,u32 *out)
{
    const struct drm_opengpu_native_draw_plan **plans=NULL;
    u32 *first=NULL,count,stride,state_count,i,draw_segment=0,state_segment,frame_segment,job_segment;
    const u32 vertex=OPENGPU_SIX_STAGE_TEXTURE_STAGE_VERTEX;
    const u32 fragment=OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT;
    struct opengpu_six_stage_texture_snapshot_roots texture_roots={0};
    unsigned char *draws=NULL,*states=NULL;
    int ret=-EINVAL;
    if(!owner || !s || !copy || !copy->copy || !copy->resolve || !out ||
        !s->job || !s->frame || !s->states || !s->states_bytes || (s->states_bytes%512) ||
        (u64)s->states_bytes>(1ULL<<32) || !s->capacity || s->capacity>255 || !s->engines || s->engines>4 ||
        (s->layered ? !layered_header(s->job,OPENGPU_NATIVE_LAYERED_JOB_MAGIC,2,512,8) :
         !header(s->job,OPENGPU_NATIVE_BINNED_JOB_MAGIC,512)))return -EINVAL;
    if((s->sample_inputs && !s->layered) ||
       (s->alpha_to_coverage && !s->sample_inputs) ||
       (s->fragment_interpolation && !s->alpha_to_coverage) ||
       (s->screen_linear && !s->fragment_interpolation) ||
       (s->raster_sample_mask && !s->fragment_interpolation) ||
       (s->fragment_pixel_mask && !s->raster_sample_mask) ||
       (s->raster_center_coverage && !s->fragment_pixel_mask) ||
       (s->ordered_dither && !s->raster_center_coverage) ||
       (s->direct_textures && (!s->layered || !s->sample_inputs || !s->plan_count)) ||
       (s->feedback && (!s->layered || !s->plan_count || !s->feedback->program || !s->feedback->cookie)) ||
       (s->layered && (s->plans || !s->completion.handle)) ||
       (!s->layered && (s->layered_plans || !all_zero(&s->completion,sizeof(s->completion)))))return -EINVAL;
    count=get(s->job,J(JOB_DRAWCOUNT));stride=get(s->job,J(JOB_DRAWSTRIDE));
    state_count=s->states_bytes/512;
    if(stride<2048 || (stride&63) || s->plan_count!=count ||
        (count && (!s->draws || (s->layered ? !s->layered_plans : !s->plans) || (u64)(count-1)*stride+2048>s->draws_bytes)) ||
        (!count && s->draws_bytes) || (u64)s->draws_bytes>(1ULL<<32) ||
        !identity(s->job,J(JOB_IDENTITY_CONTEXT),J(JOB_IDENTITY_PASS),J(JOB_IDENTITY_GENERATION),s))return -EINVAL;
    for(i=16;i<128;++i)
        if(i!=J(JOB_DRAWCOUNT) && i!=J(JOB_DRAWSTRIDE) && i!=J(JOB_IDENTITY_CONTEXT) &&
           i!=J(JOB_IDENTITY_PASS) && i!=J(JOB_IDENTITY_GENERATION) &&
           !(s->layered && i==OPENGPU_NATIVE_LAYERED_JOB_COMPLETION_WRITABLE_WORD) && get(s->job,i))return -EINVAL;
    if(s->layered && get(s->job,OPENGPU_NATIVE_LAYERED_JOB_COMPLETION_WRITABLE_WORD)!=1)return -EINVAL;
    if(s->layered){
        ret=opengpu_native_layered_completion_check(s,copy->resolve,copy->context);
        if(ret)return ret;
    }
    ret=opengpu_native_graph_alias_check(s,copy->resolve,copy->context);
    if(ret)return ret;
    ret=-EINVAL;
    if((u64)count*sizeof(*plans)>(u64)(~(size_t)0) ||
        (u64)state_count*sizeof(*first)>(u64)(~(size_t)0))return -ERANGE;
    states=kvzalloc(s->states_bytes,GFP_KERNEL);
    first=kvzalloc((size_t)state_count*sizeof(*first),GFP_KERNEL);
    if(!states || !first){ret=-ENOMEM;goto done;}
    memcpy(states,s->states,s->states_bytes);
    if(count){
        draws=kvzalloc(s->draws_bytes,GFP_KERNEL);
        plans=kvzalloc((size_t)count*sizeof(*plans),GFP_KERNEL);
        if(!draws || !plans){ret=-ENOMEM;goto done;}
        memcpy(draws,s->draws,s->draws_bytes);
    }
    for(i=0;i<state_count;++i){
        unsigned char *f=states+(size_t)i*512;
        u32 tests_version=get(f,F(TESTS_VERSION));
        u32 interpolation_version=get(f,F(INTERPOLATIONPROGRAMVERSION));
        const bool pixel_mask=get(f,F(FRAGMENT_VERSION))==OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_FRAGMENT_VERSION;
        if(get(f,0)!=OPENGPU_TYPED_FRAGMENT_STATE_MAGIC || get(f,1)!=512 || get(f,2)!=1 ||
            get(f,3)!=4 || get(f,F(HEADER_HANDLE))!=i ||
            !identity(f,F(HEADER_CONTEXT),F(HEADER_PASS),F(HEADER_GENERATION),s) ||
            !identity(f,F(FRAGMENT_IDENTITY_CONTEXT),F(FRAGMENT_IDENTITY_PASS),F(FRAGMENT_IDENTITY_GENERATION),s) ||
            get(f,F(FRAGMENT_SHADERPC)) || get(f,F(FRAGMENT_SAMPLER_BASE)) ||
            get(f,F(FRAGMENT_UNIFORMS_VERSION)) || get(f,F(FRAGMENT_UNIFORMS_ADDRESS)) ||
            get(f,F(FRAGMENT_RESOURCES_VERSION)) || get(f,F(FRAGMENT_RESOURCES_ADDRESS)) ||
            get(f,F(IMAGE_VERSION)) || get(f,F(IMAGE_ADDRESS)) ||
            (pixel_mask && !s->fragment_pixel_mask) ||
            tests_version>OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_ORDERED_DITHER_COVERAGE ||
            (tests_version>=OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_ORDERED_DITHER && !s->ordered_dither) ||
            (tests_version==OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_ALPHA_TO_COVERAGE && !s->alpha_to_coverage) ||
            !opengpu_native_raster_mask_legal(get(f,F(RASTERMASK)), get(f,F(FRAGMENT_SAMPLEMODE)),
                s->raster_sample_mask, s->raster_center_coverage) ||
            (interpolation_version && (!s->fragment_interpolation ||
             interpolation_version!=OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_PROGRAM_VERSION)) ||
            !opengpu_native_advanced_blend_gfs_precheck(s->frame,2048,f,512,s->advanced_blend))goto done;
    }
    for(i=0;i<count;++i){
        const struct drm_opengpu_native_draw_plan *p=opengpu_native_job_draw_plan(s,i);
        unsigned char *d,*f;
        if(p->draw_index>=count || plans[p->draw_index] || p->state_handle>=state_count)goto done;
        plans[p->draw_index]=p;d=draws+(size_t)p->draw_index*stride;f=states+(size_t)p->state_handle*512;
        const bool gs=s->layered && get(d,0)==OPENGPU_NATIVE_GEOMETRY_DRAW_MAGIC;
        const bool pixel_mask=get(f,F(FRAGMENT_VERSION))==OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_FRAGMENT_VERSION;
        const u32 linear_word=OPENGPU_NATIVE_BINNED_DRAW_LINEARMASK_WORD;
        const u64 linear=get(d,linear_word)|((u64)get(d,linear_word+1)<<32);
        const u32 slots=get(f,F(FRAGMENT_VARYINGSLOTS));
        const void *link=gs?(const void *)s->layered_plans[i].geometry_metadata:d;
        const u32 flat_word=gs?OPENGPU_NATIVE_GEOMETRY_PROGRAM_FLATMASK_WORD:D(VERTEX_GEOMETRY_FLATMASK);
        const u64 flat=get(link,flat_word)|((u64)get(link,flat_word+1)<<32);
        if(gs && (pixel_mask || s->direct_textures))goto done;
        if(!layered_header(d,gs?OPENGPU_NATIVE_GEOMETRY_DRAW_MAGIC:OPENGPU_NATIVE_BINNED_DRAW_MAGIC,
                gs?2:1,2048,s->screen_linear?linear_word+2:8) ||
            (linear && (slots>16 || (slots<16 && (linear>>(slots*4))) || (linear&flat))) ||
            get(d,D(STATE))!=p->state_handle ||
            !identity(d,D(VERTEX_GEOMETRY_VERTEX_INPUT_IDENTITY_CONTEXT),D(VERTEX_GEOMETRY_VERTEX_INPUT_IDENTITY_PASS),
                D(VERTEX_GEOMETRY_VERTEX_INPUT_IDENTITY_GENERATION),s) ||
            get(d,D(VERTEX_GEOMETRY_VERTEX_SHADERPC)) || get(d,D(VERTEX_GEOMETRY_VERTEX_SAMPLER_BASE)) ||
            get(d,D(VERTEX_GEOMETRY_VERTEX_UNIFORMS_VERSION)) || get(d,D(VERTEX_GEOMETRY_VERTEX_UNIFORMS_ADDRESS)) ||
            get(d,D(VERTEX_GEOMETRY_VERTEX_RESOURCES_VERSION)) || get(d,D(VERTEX_GEOMETRY_VERTEX_RESOURCES_ADDRESS)) ||
            (!gs && (get(d,D(VERTEX_GEOMETRY_VERTEX_VARYINGSLOTS))!=get(f,F(FRAGMENT_VARYINGSLOTS)) ||
                     get(f,F(FRAGMENT_VERSION))==5 || get(f,F(FRAGMENT_VERSION))==7)))goto done;
        if (s->feedback) {
            const int feedback_status = validate_draw_feedback(s->feedback, &p->vertex_program, d, copy);
            if (feedback_status) {
                ret = feedback_status;
                goto done;
            }
        }
        if(gs){
            if(get(d,OPENGPU_NATIVE_GEOMETRY_DRAW_GEOMETRY_VERSION_WORD)!=1 ||
               get(d,OPENGPU_NATIVE_GEOMETRY_DRAW_GEOMETRY_BASE_WORD) ||
               get(d,OPENGPU_NATIVE_GEOMETRY_DRAW_GEOMETRY_LIMIT_WORD) ||
               get(d,OPENGPU_NATIVE_GEOMETRY_DRAW_GEOMETRY_LIMIT_WORD+1))goto done;
        }else{
            for(u32 word=508;word<512;++word)if(get(d,word))goto done;
            if(s->layered){
                const struct drm_opengpu_native_layered_draw_plan *g=&s->layered_plans[i];
                if(!all_zero(&g->geometry_program,sizeof(g->geometry_program)) ||
                   !all_zero(&g->geometry_uniforms,sizeof(g->geometry_uniforms)) ||
                   !all_zero(g->geometry_metadata,sizeof(g->geometry_metadata)))goto done;
            }
        }
        if(first[p->state_handle]){
            const struct drm_opengpu_native_draw_plan *previous=opengpu_native_job_draw_plan(s,first[p->state_handle]-1);
            if(memcmp(&previous->fragment_program,&p->fragment_program,sizeof(p->fragment_program)) ||
                memcmp(&previous->fragment_uniforms,&p->fragment_uniforms,sizeof(p->fragment_uniforms)))goto done;
        }else first[p->state_handle]=i+1;
        if(p->vertex_uniforms.active_mask || p->vertex_uniforms.defaults.handle)
            put(d,D(VERTEX_GEOMETRY_VERTEX_UNIFORMS_VERSION),1);
        if(p->fragment_uniforms.active_mask || p->fragment_uniforms.defaults.handle)
            put(f,F(FRAGMENT_UNIFORMS_VERSION),1);
    }
    if(s->fragment_buffer_count){
        bool used=false,images_used=false;
        for(i=0;i<state_count;++i){
            unsigned char *f=states+(size_t)i*512;
            const bool buffers=opengpu_native_fragment_buffers_active(opengpu_native_job_fragment_buffers(s,i));
            const bool images=opengpu_native_job_image_mask(s,i,OPENGPU_COMPUTE_IMAGE_READ|OPENGPU_COMPUTE_IMAGE_WRITE);
            if(!buffers && !images)continue;
            if(!first[i] || get(f,F(FRAGMENT_EARLYDEPTHSAFE)))goto done;
            put(f,F(IMAGE_VERSION),buffers?OPENGPU_FRAGMENT_PUBLICATION_VERSION:1);
            used=true;
            images_used|=images;
        }
        if(!used || (s->fragment_resources && !images_used))goto done;
    }
    if(s->direct_textures){
        struct opengpu_native_job_copy callbacks=*copy;
        ret=opengpu_native_draw_texture_snapshot_append(owner,s->direct_textures,
            s->context,s->pass,s->generation,native_job_resolve_texture,&callbacks,&texture_roots);
        if(ret)goto done;
    }
    const bool vertex_textures=texture_roots.stage_mask&(1u<<vertex);
    const bool fragment_textures=texture_roots.stage_mask&(1u<<fragment);
    if(vertex_textures)
        for(i=0;i<count;++i)
            put(draws+(size_t)i*stride,D(VERTEX_GEOMETRY_VERTEX_RESOURCES_VERSION),1);
    if(fragment_textures)
        for(i=0;i<state_count;++i)
            if(first[i])put(states+(size_t)i*512,F(FRAGMENT_RESOURCES_VERSION),1);
    ret=opengpu_private_snapshot_append(owner,states,s->states_bytes,&state_segment);
    if(ret)goto done;
    if(count){ret=opengpu_private_snapshot_append(owner,draws,s->draws_bytes,&draw_segment);if(ret)goto done;}
    for(i=0;i<count;++i){
        const struct drm_opengpu_native_draw_plan *p=plans[i];
        const unsigned char *d=draws+(size_t)i*stride,*f=states+(size_t)p->state_handle*512;
        struct drm_opengpu_native_uniform_stage stages[2]={p->vertex_uniforms,p->fragment_uniforms};
        struct opengpu_native_uniform_roots roots;
        struct opengpu_native_program_snapshot program;
        struct opengpu_native_program_profile profile={.capacity=s->capacity,.scalar_fpu=s->scalar_fpu};
        ret=opengpu_native_uniform_snapshot_append(owner,stages,s->context,s->pass,s->generation,copy->copy,copy->context,&roots);
        if(ret)goto done;
        profile.stage=0;profile.version=get(d,D(VERTEX_GEOMETRY_VERTEX_VERSION));
        profile.attributes=get(d,D(VERTEX_GEOMETRY_VERTEX_ATTRIBUTESLOTS));
        profile.varyings=get(d,D(VERTEX_GEOMETRY_VERTEX_VARYINGSLOTS));
        profile.staging_bytes=p->vertex_scratch.bytes;profile.owned_uniforms=roots.present[0];
        if(vertex_textures){
            profile.direct_texture_root=true;
            profile.texture_units[0]=s->direct_textures->maps[vertex].active_mask;
        }
        ret=opengpu_native_program_snapshot_append(owner,&p->vertex_program,&profile,copy->copy,copy->context,&program);
        if(!ret)ret=reloc(owner,draw_segment,(u64)i*stride,D(VERTEX_GEOMETRY_VERTEX_SHADERPC),program.segment,program.entry_offset,false);
        if(!ret && roots.present[0])ret=reloc(owner,draw_segment,(u64)i*stride,
            D(VERTEX_GEOMETRY_VERTEX_UNIFORMS_ADDRESS),roots.segment,roots.root_offset[0],false);
        if(!ret && vertex_textures)ret=reloc(owner,draw_segment,(u64)i*stride,
            D(VERTEX_GEOMETRY_VERTEX_RESOURCES_ADDRESS),texture_roots.segments[vertex],0,false);
        if(ret)goto done;
        /* The input patch verifies these exact CPU bytes already in the array. */
        const bool gs=s->layered && get(d,0)==OPENGPU_NATIVE_GEOMETRY_DRAW_MAGIC;
        if(gs){
            /* draw is the ABI's first member. p already points to that
             * checked extended record, including with shuffled draw ordinals. */
            const struct drm_opengpu_native_layered_draw_plan *g=(const void *)p;
            struct opengpu_geometry_source geometry;
            u32 geometry_segment;
            geometry=(struct opengpu_geometry_source){.metadata=g->geometry_metadata,.metadata_bytes=1024,
                .program=&g->geometry_program,.uniforms=&g->geometry_uniforms,
                .context=s->context,.pass=s->pass,.generation=s->generation,.geometry_enabled=true,
                .scalar_fpu=s->scalar_fpu,.topology=get(d,D(VERTEX_GEOMETRY_TOPOLOGY)),
                .vertex_varyings=get(d,D(VERTEX_GEOMETRY_VERTEX_VARYINGSLOTS)),
                .fragment_varyings=get(f,F(FRAGMENT_VARYINGSLOTS))};
            ret=opengpu_geometry_snapshot_append(owner,&geometry,copy->copy,copy->context,&geometry_segment);
            if(!ret)ret=reloc(owner,draw_segment,(u64)i*stride,OPENGPU_NATIVE_GEOMETRY_DRAW_GEOMETRY_BASE_WORD,geometry_segment,0,false);
            if(!ret)ret=reloc(owner,draw_segment,(u64)i*stride,OPENGPU_NATIVE_GEOMETRY_DRAW_GEOMETRY_LIMIT_WORD,geometry_segment,1024,true);
            if(ret)goto done;
        }
        ret=gs?opengpu_native_input_snapshot_patch_geometry(owner,draw_segment,(u64)i*stride,d,p,s->capacity,copy->resolve,copy->context):
            opengpu_native_input_snapshot_patch(owner,draw_segment,(u64)i*stride,d,p,s->capacity,copy->resolve,copy->context);
        if(ret)goto done;
        if(opengpu_native_job_draw_plan(s,first[p->state_handle]-1)!=p)continue;
        profile.stage=1;profile.version=get(f,F(FRAGMENT_VERSION));profile.attributes=0;
        profile.varyings=get(f,F(FRAGMENT_VARYINGSLOTS));profile.colors=get(f,F(FRAGMENT_COLORSLOTS));
        profile.staging_bytes=get(s->frame,FW(SCRATCHSTRIDE));profile.owned_uniforms=roots.present[1];profile.geometry_inputs=gs;
        profile.sample_inputs=s->sample_inputs;
        profile.primitive_inputs=profile.version==OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_FRAGMENT_VERSION;
        profile.fragment_interpolation=get(f,F(INTERPOLATIONPROGRAMVERSION))==
            OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_PROGRAM_VERSION;
        if(s->fragment_buffer_count){
            const struct drm_opengpu_native_fragment_buffers *b=opengpu_native_job_fragment_buffers(s,p->state_handle);
            ret=fragment_image_permissions(s,p->state_handle,&profile);
            if(ret)goto done;
            profile.fragment_readable=b->readable;
            profile.fragment_writable=b->writable;
            profile.fragment_counter=b->counter.handle!=0;
        }
        profile.direct_texture_root=fragment_textures;
        profile.fragment_sampler_arrays=fragment_textures && s->fragment_sampler_arrays;
        profile.texture_units[0]=fragment_textures?s->direct_textures->maps[fragment].active_mask:0;
        ret=opengpu_native_program_snapshot_append(owner,&p->fragment_program,&profile,copy->copy,copy->context,&program);
        if(!ret)ret=reloc(owner,state_segment,(u64)p->state_handle*512,F(FRAGMENT_SHADERPC),program.segment,program.entry_offset,false);
        if(!ret && roots.present[1])ret=reloc(owner,state_segment,(u64)p->state_handle*512,
            F(FRAGMENT_UNIFORMS_ADDRESS),roots.segment,roots.root_offset[1],false);
        if(!ret && fragment_textures)ret=reloc(owner,state_segment,(u64)p->state_handle*512,
            F(FRAGMENT_RESOURCES_ADDRESS),texture_roots.segments[fragment],0,false);
        if(!ret && get(f,F(IMAGE_VERSION)))
            ret=native_fragment_buffers_append(owner,copy,s,p->state_handle,state_segment);
        if(ret)goto done;
    }
    ret=(s->layered?opengpu_native_frame_snapshot_append_layered_complete:opengpu_native_frame_snapshot_append_complete)(owner,s->frame,state_segment,s->states_bytes,
        s->resources,s->resource_count,s->engines,s->context,s->pass,s->generation,
        copy->resolve,copy->context,&frame_segment);
    if(ret)goto done;
    ret=opengpu_private_snapshot_append(owner,s->job,512,&job_segment);
    if(!ret && count)ret=reloc(owner,job_segment,0,J(JOB_DRAWBASE),draw_segment,0,false);
    if(!ret && count)ret=reloc(owner,job_segment,0,J(JOB_DRAWLIMIT),draw_segment,s->draws_bytes,true);
    if(!ret)ret=reloc(owner,job_segment,0,J(JOB_FRAMEBASE),frame_segment,0,false);
    if(!ret)ret=reloc(owner,job_segment,0,J(JOB_FRAMELIMIT),frame_segment,2048,true);
    if(!ret && s->layered)ret=opengpu_native_layered_completion_patch(owner,job_segment,s,copy->resolve,copy->context);
    if(!ret && s->feedback)ret=opengpu_private_snapshot_bind_feedback(owner,s->feedback);
    if(!ret)*out=job_segment;
done:
    kvfree(plans);kvfree(first);kvfree(states);kvfree(draws);
    return ret;
}
#undef J
#undef D
#undef F
#undef FW
