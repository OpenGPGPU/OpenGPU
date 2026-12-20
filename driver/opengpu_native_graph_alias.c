// SPDX-License-Identifier: GPL-2.0
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/string.h>
#include "opengpu_native_graph_alias.h"
#include "opengpu_image_view_descriptor.h"
#include "opengpu_six_stage_texture_snapshot.h"
#include "opengpu_protected_feedback.h"

enum alias_role { ALIAS_INPUT,ALIAS_VERTEX_SCRATCH,ALIAS_FRONTEND,ALIAS_IMAGE,
                  ALIAS_READ_IMAGE,ALIAS_FRAGMENT_SCRATCH,ALIAS_TEXTURE,ALIAS_COMPLETION,ALIAS_FEEDBACK,
                  ALIAS_FRAGMENT_READ,ALIAS_FRAGMENT_WRITE,ALIAS_ROLES };
struct alias_span {u64 first,end;enum alias_role role;};
static int alias_view(struct alias_span *spans,size_t *count,u32 handle,u64 offset,u64 bytes,
    enum alias_role role,opengpu_native_frame_resolve resolve,void *context)
{
    struct opengpu_native_frame_backing backing={0};
    u64 first,end;
    int ret;
    if(!handle)return offset || bytes?-EINVAL:0;
    if(!bytes || offset>~(u64)0-bytes)return -EINVAL;
    ret=resolve(context,handle,&backing);if(ret)return ret;
    if(!backing.bytes || ((backing.physical|backing.bytes)&4095u) ||
       backing.bytes>(1ULL<<32) || backing.physical>(1ULL<<32)-backing.bytes ||
       offset+bytes>backing.bytes)return -EINVAL;
    first=backing.physical+offset;end=first+bytes;
    spans[(*count)++]=(struct alias_span){first&~63ULL,(end+63u)&~63ULL,role};
    return 0;
}
static void alias_swap(struct alias_span *a,struct alias_span *b)
{struct alias_span temporary=*a;*a=*b;*b=temporary;}
static void alias_sift(struct alias_span *spans,size_t root,size_t count)
{
    while(root<count/2){
        size_t child=root*2+1;
        if(child+1<count && spans[child].first<spans[child+1].first)child++;
        if(spans[root].first>=spans[child].first)break;
        alias_swap(&spans[root],&spans[child]);root=child;
    }
}
static void alias_sort(struct alias_span *spans,size_t count)
{
    for(size_t i=count/2;i;i--)alias_sift(spans,i-1,count);
    for(size_t i=count;i>1;i--){alias_swap(&spans[0],&spans[i-1]);alias_sift(spans,0,i-1);}
}
static bool alias_conflict(enum alias_role a,enum alias_role b)
{
    /* A writable fragment cache line must have one owner through the
     * entire pass. Shared read-only storage may alias immutable inputs. */
    if(a==ALIAS_FRAGMENT_WRITE || b==ALIAS_FRAGMENT_WRITE)return true;
    if(a==ALIAS_FRAGMENT_READ || b==ALIAS_FRAGMENT_READ){
        enum alias_role other=a==ALIAS_FRAGMENT_READ?b:a;
        return other!=ALIAS_FRAGMENT_READ && other!=ALIAS_INPUT &&
            other!=ALIAS_READ_IMAGE && other!=ALIAS_TEXTURE;
    }
    if(a==ALIAS_FEEDBACK || b==ALIAS_FEEDBACK)return a!=b;
    if(a==ALIAS_TEXTURE || b==ALIAS_TEXTURE){
        const enum alias_role other=a==ALIAS_TEXTURE?b:a;
        return other!=ALIAS_INPUT && other!=ALIAS_READ_IMAGE && other!=ALIAS_TEXTURE;
    }
    if(a==ALIAS_COMPLETION || b==ALIAS_COMPLETION)return false;
    /* Component frame validation handles all GNF-to-GNF pairs. Draw sources
     * are fully consumed before fragment replay: WindowPrimitiveBinReplayPass
     * never seals an early tile and ends bins only after producer completion.
     * VertexBinPipeline drains its source before the next draw completion.
     * Preserve those legal reuse cases; GNC2 separately forbids VS/image alias. */
    if(a>=ALIAS_FRONTEND && b>=ALIAS_FRONTEND)return false;
    if(a==ALIAS_FRONTEND || b==ALIAS_FRONTEND)return true;
    if((a==ALIAS_VERTEX_SCRATCH && (b==ALIAS_INPUT || b==ALIAS_IMAGE || b==ALIAS_READ_IMAGE)) ||
       (b==ALIAS_VERTEX_SCRATCH && (a==ALIAS_INPUT || a==ALIAS_IMAGE || a==ALIAS_READ_IMAGE)))return true;
    return false;
}
int opengpu_native_graph_alias_check(const struct opengpu_native_job_source *s,
                                    opengpu_native_frame_resolve resolve,void *context)
{
    struct alias_span *spans;
    u64 maximum,end[ALIAS_ROLES]={0};
    size_t count=0;
    u32 i,j;
    int ret=0;
    if(!s || !resolve || (s->plan_count && (s->layered ? !s->layered_plans : !s->plans)) ||
       (s->resource_count && !s->resources))return -EINVAL;
    const bool buffers=s->fragment_buffers || s->fragment_resources;
    if((s->fragment_buffers && s->fragment_resources) || buffers!=!!s->fragment_buffer_count ||
       (buffers && (!s->plan_count || (u64)s->fragment_buffer_count*512u!=s->states_bytes)) ||
       (!buffers && s->fragment_buffer_bounds))return -EINVAL;
    const struct opengpu_six_stage_texture_source *textures=s->direct_textures;
    const struct opengpu_feedback_layout *feedback=s->feedback?&s->feedback->layout:NULL;
    u32 texture_count=0;
    if(textures){
        for(u32 stage=0;stage<=OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT;++stage){
            const struct opengpu_six_stage_texture_stage_source *views=&textures->stages[stage];
            if(views->binding_count>OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE ||
               (!!views->binding_count!=!!views->bindings))return -EINVAL;
            texture_count+=views->binding_count;
        }
        if(!texture_count)return -EINVAL;
    }
    if(feedback && !opengpu_feedback_layout_valid(feedback))return -EINVAL;
    maximum=(u64)s->plan_count*19u+s->resource_count+texture_count+
        ((textures || feedback || buffers)?1u:0u)+(u64)s->fragment_buffer_count*(s->fragment_resources?9u:5u);
    const u32 stages=buffers && s->layered?3u:2u;
    if(feedback)maximum+=feedback->buffers;
    if(feedback || buffers)maximum+=(u64)s->plan_count*stages*(OPENGPU_NATIVE_UNIFORM_BLOCKS+2u);
    if(maximum>(u64)(~(size_t)0)/sizeof(*spans))return -ERANGE;
    if(!maximum)return 0;
    spans=kvzalloc((size_t)maximum*sizeof(*spans),GFP_KERNEL);if(!spans)return -ENOMEM;
    for(i=0;i<s->plan_count;i++){
        const struct drm_opengpu_native_draw_plan *p=opengpu_native_job_draw_plan(s,i);
        for(j=0;j<19;j++){
            const struct drm_opengpu_compute_uniform_view *v=j<16?&p->bindings[j]:
                j==16?&p->indices:j==17?&p->indirect:&p->vertex_scratch;
            ret=alias_view(spans,&count,v->handle,v->offset,v->bytes,
                j==18?ALIAS_VERTEX_SCRATCH:ALIAS_INPUT,resolve,context);
            if(ret)goto done;
        }
        if(feedback || buffers){
            const struct drm_opengpu_native_layered_draw_plan *g=stages==3?&s->layered_plans[i]:NULL;
            const struct drm_opengpu_native_program_view *programs[]={&p->vertex_program,&p->fragment_program,
                g?&g->geometry_program:NULL};
            const struct drm_opengpu_native_uniform_stage *uniforms[]={&p->vertex_uniforms,&p->fragment_uniforms,
                g?&g->geometry_uniforms:NULL};
            for(unsigned stage=0;stage<stages;stage++){
                const struct drm_opengpu_native_program_view *program=programs[stage];
                ret=alias_view(spans,&count,program->handle,program->offset,program->bytes,
                    ALIAS_INPUT,resolve,context);
                if(ret)goto done;
                for(unsigned block=0;block<=OPENGPU_NATIVE_UNIFORM_BLOCKS;block++){
                    const struct drm_opengpu_compute_uniform_view *v=block==OPENGPU_NATIVE_UNIFORM_BLOCKS?
                        &uniforms[stage]->defaults:&uniforms[stage]->blocks[block];
                    ret=alias_view(spans,&count,v->handle,v->offset,v->bytes,ALIAS_INPUT,resolve,context);
                    if(ret)goto done;
                }
            }
        }
    }
    for(i=0;i<s->resource_count;i++){
        const struct opengpu_native_frame_resource *v=&s->resources[i];
        enum alias_role role;
        switch(v->role){
        case OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE:
        case OPENGPU_NATIVE_FRAME_RESOURCE_RESOLVE:
            role=(v->access&OPENGPU_NATIVE_FRAME_RESOURCE_WRITE)?ALIAS_IMAGE:ALIAS_READ_IMAGE;break;
        case OPENGPU_NATIVE_FRAME_RESOURCE_PRIMITIVES:
        case OPENGPU_NATIVE_FRAME_RESOURCE_POOL:
        case OPENGPU_NATIVE_FRAME_RESOURCE_DIRECTORY:role=ALIAS_FRONTEND;break;
        case OPENGPU_NATIVE_FRAME_RESOURCE_SCRATCH:role=ALIAS_FRAGMENT_SCRATCH;break;
        default:ret=-EINVAL;goto done;
        }
        ret=alias_view(spans,&count,v->gem_handle,v->offset,v->bytes,role,resolve,context);
        if(ret)goto done;
    }
    if(textures){
        for(u32 stage=0;stage<=OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT;++stage){
            const struct opengpu_six_stage_texture_stage_source *views=&textures->stages[stage];
            const u32 mask=textures->maps[stage].active_mask;
            for(i=0;i<views->binding_count;i++){
                if(!(mask&(1u<<i)))continue;
                const struct drm_opengpu_compute_uniform_view *v=&views->bindings[i].texels;
                ret=alias_view(spans,&count,v->handle,v->offset,v->bytes,ALIAS_TEXTURE,resolve,context);
                if(ret)goto done;
            }
        }
    }
    for(i=0;i<s->fragment_buffer_count;i++){
        const struct drm_opengpu_native_fragment_buffers *b=opengpu_native_job_fragment_buffers(s,i);
        if((b->readable|b->writable)&~15u){ret=-EINVAL;goto done;}
        for(j=0;j<5;j++){
            const struct drm_opengpu_compute_uniform_view *v=j==4?&b->counter:&b->storage[j];
            if(j<4 && !!v->handle!=!!((b->readable|b->writable)&(1u<<j))){ret=-EINVAL;goto done;}
            ret=alias_view(spans,&count,v->handle,v->offset,v->bytes,
                (j==4 || (b->writable&(1u<<j)))?ALIAS_FRAGMENT_WRITE:ALIAS_FRAGMENT_READ,resolve,context);
            if(ret)goto done;
        }
        if(s->fragment_resources)for(j=0;j<OPENGPU_COMPUTE_IMAGE_UNITS;j++){
            const struct drm_opengpu_compute_image_view *v=&s->fragment_resources[i].images[j];
            const struct drm_opengpu_compute_image_view empty={0};
            unsigned long long limit;
            u32 words[OPENGPU_COMPUTE_IMAGE_DESCRIPTOR_WORDS];
            if(!v->slot){
                if(memcmp(v,&empty,sizeof(*v))){ret=-EINVAL;goto done;}
                continue;
            }
            /* Prove the full pitched span before comparing physical cache
             * lines. alias_view checks the actual retained GEM envelope. */
            if(!opengpu_build_image_view_descriptor(words,v,s->context,s->pass,s->generation,
                   1,j,0,1ULL<<32,&limit)){ret=-EINVAL;goto done;}
            ret=alias_view(spans,&count,v->slot,v->offset,limit-v->offset,
                (v->flags&OPENGPU_COMPUTE_IMAGE_WRITE)?ALIAS_FRAGMENT_WRITE:ALIAS_FRAGMENT_READ,resolve,context);
            if(ret)goto done;
        }
    }
    if(textures || feedback || buffers){
        ret=alias_view(spans,&count,s->completion.handle,s->completion.offset,s->completion.bytes,
            ALIAS_COMPLETION,resolve,context);
        if(ret)goto done;
    }
    if(feedback){
        for(i=0;i<feedback->buffers;i++){
            const u64 first=feedback->views[i].base,end=feedback->views[i].limit;
            if(first==end){ret=-EINVAL;goto done;}
            for(j=0;j<i;j++)
                if(first<feedback->views[j].limit && feedback->views[j].base<end){ret=-EINVAL;goto done;}
            spans[count++]=(struct alias_span){first&~63ULL,(end+63u)&~63ULL,ALIAS_FEEDBACK};
        }
    }
    alias_sort(spans,count);
    for(size_t n=0;n<count;n++){
        const struct alias_span *span=&spans[n];
        for(j=0;j<ALIAS_ROLES;j++)if(alias_conflict(span->role,j) && end[j]>span->first){ret=-EINVAL;goto done;}
        if(end[span->role]<span->end)end[span->role]=span->end;
    }
done:
    kvfree(spans);return ret;
}
