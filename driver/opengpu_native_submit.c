// SPDX-License-Identifier: GPL-2.0
/* Linux ownership and reservation boundaries for protected native graphs. */
#include <linux/dma-resv.h>
#include <linux/overflow.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#ifdef CONFIG_COMPAT
#include <linux/compat.h>
#endif
#include <drm/drm_device.h>
#include <drm/drm_exec.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_syncobj.h>
#include "opengpu_scheduler.h"
#include "opengpu_private_snapshot.h"
#include "opengpu_compute_texture_tables.h"
#include "opengpu_native_job_snapshot.h"
#include "opengpu_native_sample_transport_features.h"
#include "opengpu_native_binned_abi.h"
#include "opengpu_native_advanced_blend_gfs.h"
#include "opengpu_native_tessellation_sequence_abi.h"
#include "opengpu_typed_fragment_state_abi.h"
#include "opengpu_admission.h"
#include "opengpu_protected_tessellation_submit.h"
#include "opengpu_protected_tessellation_joint.h"
#include "opengpu_protected_tessellation_joint_geometry.h"

struct native_reference {
    struct drm_gem_object *object;
    u32 handle;
    bool writable;
};
struct native_sources {
    struct drm_file *file;
    struct native_reference *refs;
    u32 count, capacity;
    bool producers_complete;
};

/* An enqueue failure leaves no scheduler job to hold the lookup references.
 * If revocation fails as well, retain the entire array and its length with
 * the owner before the normal submission cleanup drops its references. */
static void native_quarantine_sources(struct opengpu_sched_job *job, struct native_sources *sources)
{
    WRITE_ONCE(job->gpu->hw.wedged, true);
    job->native_quarantine_refs = sources->refs;
    job->native_quarantine_refcount = sources->count;
    sources->refs = NULL;
    sources->count = 0;
}

struct joint_texture_capture {
    struct opengpu_six_stage_texture_source source;
    struct opengpu_six_stage_texture_binding_source bindings[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT]
                                                           [OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE];
    struct opengpu_compute_texture_level_config levels[OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS]
                                                     [OPENGPU_COMPUTE_TEXTURE_LEVEL_SLOTS];
    u32 count;
    bool uses_astc;
    bool uses_packed_stencil;
};

static int joint_capture_textures(u64 pointer, bool direct_draw, bool interleaved_multisample,
    struct joint_texture_capture **out);
static int joint_retain_textures(struct native_sources *sources, const struct joint_texture_capture *capture);

struct opengpu_joint_feedback_object {
    struct opengpu_joint_feedback_object *next;
    struct opengpu_native_feedback_source source;
    struct drm_gem_object *program, *targets[OPENGPU_TF_BINDINGS];
    struct dma_fence *last_fence, *discard_fence;
    struct opengpu_feedback_checkpoint checkpoint;
    u32 state;
};

struct native_draw_job {
    struct opengpu_sched_job job;
    union {
        struct opengpu_tessellation_joint_completion tessellation;
        struct opengpu_tessellation_joint_geometry_completion geometry;
    } report;
    struct opengpu_joint_feedback_object *feedback;
    struct opengpu_joint_feedback_draw capture;
};

static bool native_backing_supported(struct drm_gem_object *object)
{
    struct drm_gem_dma_object *dma = to_drm_gem_dma_obj(object);

    return !object->import_attach && dma->vaddr && object->size &&
        !((dma->dma_addr | object->size) & 4095u) &&
        (u64)object->size <= (1ULL << 32) && (u64)dma->dma_addr <= (1ULL << 32) - object->size;
}

static int native_retain(struct native_sources *s,u32 handle,bool writable)
{
    struct drm_gem_object *object;
    u32 i;
    if(!handle)return -EINVAL;
    for(i=0;i<s->count;++i)if(s->refs[i].handle==handle){
        s->refs[i].writable|=writable;return 0;
    }
    if(s->count==s->capacity)return -ERANGE;
    object=drm_gem_object_lookup(s->file,handle);
    if(!object)return -ENOENT;
    if(!native_backing_supported(object)){
        drm_gem_object_put(object);return -EOPNOTSUPP;
    }
    s->refs[s->count++]=(struct native_reference){object,handle,writable};
    return 0;
}

static int native_retain_feedback(struct native_sources *s,
    const struct opengpu_joint_feedback_object *feedback)
{
    unsigned i, n;

    for (i = 0; i < feedback->source.layout.buffers; i++) {
        struct drm_gem_object *object = feedback->targets[i];
        bool retained = false;

        for (n = 0; n < s->count; n++) {
            if (s->refs[n].object == object) {
                s->refs[n].writable = true;
                retained = true;
            }
        }
        if (retained)
            continue;
        if (s->count == s->capacity)
            return -ERANGE;
        drm_gem_object_get(object);
        s->refs[s->count++] = (struct native_reference) {.object = object, .writable = true};
    }
    return 0;
}
static int native_view(struct native_sources *s,const struct drm_opengpu_compute_uniform_view *v,bool writable)
{
    u32 i;
    int ret;
    if(!v->handle)return (v->offset || v->bytes)?-EINVAL:0;
    if(!v->bytes || v->offset>~(u64)0-v->bytes)return -EINVAL;
    ret=native_retain(s,v->handle,writable);if(ret)return ret;
    for(i=0;i<s->count;++i)if(s->refs[i].handle==v->handle)
        return v->offset+v->bytes<=s->refs[i].object->size?0:-ERANGE;
    return -EINVAL;
}
static int native_resolve(void *opaque,u32 handle,struct opengpu_native_frame_backing *out)
{
    struct native_sources *s=opaque;
    u32 i;
    if(!s->producers_complete || !out)return -EINVAL;
    for(i=0;i<s->count;++i)if(s->refs[i].handle==handle){
        struct drm_gem_object *object=s->refs[i].object;
        *out=(struct opengpu_native_frame_backing){to_drm_gem_dma_obj(object)->dma_addr,object->size};
        return 0;
    }
    return -ENOENT;
}
static int native_copy(void *opaque,const struct drm_opengpu_compute_uniform_view *view,void *out)
{
    struct native_sources *s=opaque;
    u32 i;
    if(!s->producers_complete || !out || !view || !view->bytes ||
        view->offset>~(u64)0-view->bytes)return -EINVAL;
    for(i=0;i<s->count;++i)if(s->refs[i].handle==view->handle){
        struct drm_gem_object *object=s->refs[i].object;
        if(view->offset+view->bytes>object->size)return -ERANGE;
        /* Reservation locks and completed producer fences precede this exact
         * original-GEM copy. The destination is kernel-only owner staging. */
        memcpy(out,(const u8 *)to_drm_gem_dma_obj(object)->vaddr+view->offset,view->bytes);
        return 0;
    }
    return -ENOENT;
}
static int native_collect(struct native_sources *sources,const struct opengpu_native_job_source *s)
{
    u32 i,j,stage;
    int ret;
    for(i=0;i<s->plan_count;++i){
        const struct drm_opengpu_native_draw_plan *p=opengpu_native_job_draw_plan(s,i);
        const struct drm_opengpu_native_layered_draw_plan *g=s->layered?&s->layered_plans[i]:NULL;
        const struct drm_opengpu_native_program_view *code[3]={&p->vertex_program,&p->fragment_program,g?&g->geometry_program:NULL};
        const struct drm_opengpu_native_uniform_stage *uniforms[3]={&p->vertex_uniforms,&p->fragment_uniforms,g?&g->geometry_uniforms:NULL};
        for(stage=0;stage<(s->layered?3u:2u);++stage){
            const struct drm_opengpu_compute_uniform_view v={.offset=code[stage]->offset,
                .handle=code[stage]->handle,.bytes=code[stage]->bytes};
            ret=native_view(sources,&v,false);if(ret)return ret;
            for(j=0;j<12;++j){ret=native_view(sources,&uniforms[stage]->blocks[j],false);if(ret)return ret;}
            ret=native_view(sources,&uniforms[stage]->defaults,false);if(ret)return ret;
        }
        for(j=0;j<16;++j){ret=native_view(sources,&p->bindings[j],false);if(ret)return ret;}
        ret=native_view(sources,&p->indices,false);if(ret)return ret;
        ret=native_view(sources,&p->indirect,false);if(ret)return ret;
        ret=native_view(sources,&p->vertex_scratch,true);if(ret)return ret;
    }
    for(i=0;i<s->fragment_buffer_count;i++){
        const struct drm_opengpu_native_fragment_buffers *b=opengpu_native_job_fragment_buffers(s,i);
        for(j=0;j<4;j++){
            ret=native_view(sources,&b->storage[j],!!(b->writable&(1u<<j)));
            if(ret)return ret;
        }
        if(s->fragment_resources)for(j=0;j<4;j++){
            const struct drm_opengpu_compute_image_view *v=&s->fragment_resources[i].images[j];
            if(!v->slot)continue;
            ret=native_retain(sources,v->slot,!!(v->flags & OPENGPU_COMPUTE_IMAGE_WRITE));
            if(ret)return ret;
        }
        ret=native_view(sources,&b->counter,true);if(ret)return ret;
    }
    if(s->layered){ret=native_view(sources,&s->completion,true);if(ret)return ret;}
    for(i=0;i<s->resource_count;++i){
        const struct opengpu_native_frame_resource *r=&s->resources[i];
        ret=native_retain(sources,r->gem_handle,!!(r->access&OPENGPU_NATIVE_FRAME_RESOURCE_WRITE));
        if(ret)return ret;
    }
    return 0;
}

static bool native_pointer_valid(u64 pointer)
{
    if(sizeof(void *)<8 && pointer>>32)return false;
#ifdef CONFIG_COMPAT
    if(in_compat_syscall() && pointer>>32)return false;
#endif
    return true;
}

static void joint_feedback_free(struct opengpu_joint_feedback_object *feedback)
{
    if (feedback->program)
        drm_gem_object_put(feedback->program);
    for (unsigned i = 0; i < OPENGPU_TF_BINDINGS; i++)
        if (feedback->targets[i])
            drm_gem_object_put(feedback->targets[i]);
    dma_fence_put(feedback->last_fence);
    dma_fence_put(feedback->discard_fence);
    kfree(feedback);
}

void opengpu_joint_feedback_context_release(struct opengpu_render_context *context)
{
    struct opengpu_joint_feedback_object *feedback;

    while ((feedback = context->feedback_objects)) {
        context->feedback_objects = feedback->next;
        joint_feedback_free(feedback);
    }
}

/* File lock serializes the object's control and enqueue. The worker only
 * writes the committed checkpoint and does so before signalling this fence. */
static int joint_feedback_wait(struct opengpu_device *gpu,
    const struct opengpu_joint_feedback_object *feedback, bool require_success)
{
    int ret;

    if (!feedback->last_fence)
        return 0;
    ret = opengpu_hw_fence_wait(gpu, feedback->last_fence, OPENGPU_DRAW_WAIT_MS + 100, true);
    if (ret && !require_success && dma_fence_is_signaled(feedback->last_fence))
        return 0;
    return ret;
}

static int joint_feedback_lookup_view(struct drm_file *file,
    const struct drm_opengpu_compute_uniform_view *view, struct drm_gem_object **result, u64 *start)
{
    struct drm_gem_object *object;
    int ret;

    if (!view->handle || !view->bytes || ((view->offset | view->bytes) & 3u))
        return -EINVAL;
    object = drm_gem_object_lookup(file, view->handle);
    if (!object)
        return -ENOENT;
    if (!native_backing_supported(object))
        ret = -EOPNOTSUPP;
    else if (view->offset > object->size || view->bytes > object->size - view->offset)
        ret = -ERANGE;
    else {
        *start = (u64)to_drm_gem_dma_obj(object)->dma_addr + view->offset;
        *result = object;
        return 0;
    }
    drm_gem_object_put(object);
    return ret;
}

static int joint_feedback_create(struct drm_file *file, struct opengpu_render_context *context,
    struct drm_opengpu_joint_feedback *args)
{
    struct drm_opengpu_joint_feedback_layout *input;
    struct opengpu_joint_feedback_object *feedback, **link;
    struct opengpu_feedback_layout *layout;
    struct drm_opengpu_compute_uniform_view program_view;
    u32 id = 1;
    unsigned i;
    int ret = -EINVAL;

    for (link = &context->feedback_objects; *link && (*link)->source.cookie == id; link = &(*link)->next)
        if (!++id)
            return -ENOSPC;
    input = vmemdup_user(u64_to_user_ptr(args->layout), sizeof(*input));
    if (IS_ERR(input))
        return PTR_ERR(input);
    if (input->reserved || (input->flags & ~OPENGPU_JOINT_FEEDBACK_INTERLEAVED) ||
        !input->buffers || input->buffers > OPENGPU_TF_BINDINGS || input->program.pad ||
        (input->program.entry_offset & 3u) || input->program.entry_offset >= input->program.bytes)
        goto out_input;
    feedback = kzalloc(sizeof(*feedback), GFP_KERNEL);
    if (!feedback) {
        ret = -ENOMEM;
        goto out_input;
    }
    layout = &feedback->source.layout;
    layout->kind = input->kind;
    layout->buffers = input->buffers;
    layout->interleaved = input->flags & OPENGPU_JOINT_FEEDBACK_INTERLEAVED;
    memcpy(layout->components, input->components, sizeof(layout->components));
    memcpy(layout->selectors, input->selectors, sizeof(layout->selectors));
    for (i = 0; i < OPENGPU_TF_BINDINGS; i++) {
        const struct drm_opengpu_compute_uniform_view *view = &input->targets[i];
        u64 start;

        if (i >= layout->buffers) {
            if (view->handle || view->offset || view->bytes) {
                ret = -EINVAL;
                goto out_feedback;
            }
            continue;
        }
        ret = joint_feedback_lookup_view(file, view, &feedback->targets[i], &start);
        if (ret)
            goto out_feedback;
        layout->views[i].base = start;
        layout->views[i].limit = start + view->bytes;
    }
    if (!opengpu_feedback_layout_valid(layout)) {
        ret = -EINVAL;
        goto out_feedback;
    }
    program_view = (struct drm_opengpu_compute_uniform_view) {
        .offset = input->program.offset, .bytes = input->program.bytes, .handle = input->program.handle,
    };
    ret = joint_feedback_lookup_view(file, &program_view, &feedback->program, &feedback->source.program_physical);
    if (ret)
        goto out_feedback;
    feedback->source.program_bytes = input->program.bytes;
    feedback->source.program_entry = input->program.entry_offset;
    feedback->source.cookie = feedback->source.program = id;
    feedback->next = *link;
    *link = feedback;
    args->feedback_id = id;
    goto out_input;
out_feedback:
    joint_feedback_free(feedback);
out_input:
    kvfree(input);
    return ret;
}

static struct opengpu_joint_feedback_object **joint_feedback_slot(struct opengpu_render_context *context,
    u32 id)
{
    struct opengpu_joint_feedback_object **link = &context->feedback_objects;

    while (*link && (*link)->source.cookie < id)
        link = &(*link)->next;
    return link;
}

static int native_active_feedback(struct opengpu_device *gpu,
    struct opengpu_render_context *context, u32 id,
    struct opengpu_joint_feedback_object **result)
{
    struct opengpu_joint_feedback_object *feedback = *joint_feedback_slot(context, id);
    int ret;

    if (!feedback || feedback->source.cookie != id)
        return -ENOENT;
    if (feedback->state != OPENGPU_JOINT_FEEDBACK_ACTIVE)
        return -EINVAL;
    ret = joint_feedback_wait(gpu, feedback, true);
    if (!ret)
        *result = feedback;
    return ret;
}

static void native_draw_feedback(struct native_draw_job *draw,
    struct opengpu_joint_feedback_object *feedback, bool raster_discard)
{
    draw->feedback = feedback;
    draw->capture = (struct opengpu_joint_feedback_draw) {
        .checkpoint = feedback->checkpoint,
        .restore = feedback->checkpoint.paused,
        .raster_discard = raster_discard,
    };
    draw->job.joint_feedback = &draw->capture;
}

static void native_feedback_set_fence(struct opengpu_joint_feedback_object *feedback,
    struct dma_fence *fence)
{
    dma_fence_put(feedback->last_fence);
    feedback->last_fence = dma_fence_get(fence);
    dma_fence_put(feedback->discard_fence);
    feedback->discard_fence = NULL;
}

int opengpu_joint_feedback_ioctl(struct drm_device *drm, void *data, struct drm_file *file)
{
    struct drm_opengpu_joint_feedback *args = data;
    struct opengpu_protected_tessellation_joint_geometry_profile profile;
    struct opengpu_joint_feedback_object *feedback, **link;
    struct opengpu_render_context *context;
    struct opengpu_file *render_file;
    struct opengpu_device *gpu;
    int ret;

    if (!drm || !file || !args || !file->driver_priv)
        return -EINVAL;
    gpu = dev_get_drvdata(drm->dev);
    ret = opengpu_hw_protected_tessellation_joint_geometry_profile(gpu, &profile);
    if (ret || !profile.transform_feedback)
        return -EOPNOTSUPP;
    if (args->version != OPENGPU_JOINT_FEEDBACK_VERSION || args->reserved ||
        args->operation > OPENGPU_JOINT_FEEDBACK_DESTROY ||
        (args->operation == OPENGPU_JOINT_FEEDBACK_CREATE ?
            args->feedback_id || !args->layout || !native_pointer_valid(args->layout) :
            !args->feedback_id || args->layout))
        return -EINVAL;
    render_file = file->driver_priv;
    mutex_lock(&render_file->lock);
    context = opengpu_context_lookup(render_file, args->context_id);
    if (!context || !context->vm.enabled) {
        ret = -EINVAL;
        goto out;
    }
    if (args->operation == OPENGPU_JOINT_FEEDBACK_CREATE) {
        ret = joint_feedback_create(file, context, args);
        goto out;
    }
    link = joint_feedback_slot(context, args->feedback_id);
    feedback = *link;
    if (!feedback || feedback->source.cookie != args->feedback_id) {
        ret = -ENOENT;
        goto out;
    }
    ret = joint_feedback_wait(gpu, feedback, args->operation == OPENGPU_JOINT_FEEDBACK_QUERY ||
        args->operation == OPENGPU_JOINT_FEEDBACK_PAUSE || args->operation == OPENGPU_JOINT_FEEDBACK_RESUME);
    if (ret)
        goto out;
    switch (args->operation) {
    case OPENGPU_JOINT_FEEDBACK_BEGIN:
        if (feedback->state != OPENGPU_JOINT_FEEDBACK_IDLE) {
            ret = -EINVAL;
            break;
        }
        if (feedback->last_fence) {
            dma_fence_put(feedback->discard_fence);
            feedback->discard_fence = feedback->last_fence;
            feedback->last_fence = NULL;
        }
        feedback->checkpoint = (struct opengpu_feedback_checkpoint) {0};
        feedback->state = OPENGPU_JOINT_FEEDBACK_ACTIVE;
        break;
    case OPENGPU_JOINT_FEEDBACK_PAUSE:
        if (feedback->state != OPENGPU_JOINT_FEEDBACK_ACTIVE)
            ret = -EINVAL;
        else
            feedback->state = OPENGPU_JOINT_FEEDBACK_PAUSED;
        break;
    case OPENGPU_JOINT_FEEDBACK_RESUME:
        if (feedback->state != OPENGPU_JOINT_FEEDBACK_PAUSED)
            ret = -EINVAL;
        else
            feedback->state = OPENGPU_JOINT_FEEDBACK_ACTIVE;
        break;
    case OPENGPU_JOINT_FEEDBACK_END:
        if (feedback->state == OPENGPU_JOINT_FEEDBACK_IDLE)
            ret = -EINVAL;
        else
            feedback->state = OPENGPU_JOINT_FEEDBACK_IDLE;
        break;
    case OPENGPU_JOINT_FEEDBACK_QUERY:
        memcpy(args->offsets, feedback->checkpoint.offsets, sizeof(args->offsets));
        args->primitives = feedback->checkpoint.primitives;
        args->vertices = feedback->checkpoint.vertices;
        args->state = feedback->state;
        break;
    case OPENGPU_JOINT_FEEDBACK_DESTROY:
        *link = feedback->next;
        joint_feedback_free(feedback);
        break;
    }
out:
    mutex_unlock(&render_file->lock);
    return ret;
}

static int native_submission_flags(const struct opengpu_device *gpu, u32 flags)
{
    if (flags & ~(OPENGPU_GRAPHICS_UNIFORM_BOUNDS | OPENGPU_VERTEX_ATTRIBUTE_BOUNDS |
                  OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS))
        return -EINVAL;
    if ((flags & OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS) &&
        !opengpu_graphics_texel_fetch_bounds_supported(&gpu->hw.native_sources,
            gpu->hw.native_descriptor_preflight, gpu->mmu.enabled))
        return -EOPNOTSUPP;
    if ((flags & OPENGPU_VERTEX_ATTRIBUTE_BOUNDS) &&
        !opengpu_vertex_attribute_bounds_supported(&gpu->hw.native_sources,
            gpu->hw.native_descriptor_preflight, gpu->mmu.enabled))
        return -EOPNOTSUPP;
    if ((flags & OPENGPU_GRAPHICS_UNIFORM_BOUNDS) &&
        !opengpu_graphics_uniform_bounds_supported(&gpu->hw.native_sources,
            gpu->hw.native_descriptor_preflight, gpu->mmu.enabled))
        return -EOPNOTSUPP;
    return 0;
}

static int native_create_owner(struct opengpu_sched_job *job, u32 flags)
{
    struct opengpu_private_snapshot *owner = opengpu_private_snapshot_create(job->gpu, job->context);

    if (IS_ERR(owner))
        return PTR_ERR(owner);
    job->native_owner = owner;
    if (flags & OPENGPU_GRAPHICS_UNIFORM_BOUNDS) {
        int ret = opengpu_private_snapshot_enable_uniform_bounds(owner);
        if (ret)
            return ret;
    }
    if (flags & OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS) {
        int ret = opengpu_private_snapshot_enable_texel_fetch_bounds(owner);
        if (ret)
            return ret;
    }
    if (flags & OPENGPU_VERTEX_ATTRIBUTE_BOUNDS)
        return opengpu_private_snapshot_enable_vertex_bounds(owner);
    return 0;
}

int opengpu_native_binned_ioctl(struct drm_device *drm,void *data,struct drm_file *file)
{
    struct drm_opengpu_submit_native_binned *args=data;
    struct opengpu_device *gpu=dev_get_drvdata(drm->dev);
    struct opengpu_file *render_file=file->driver_priv;
    struct opengpu_render_context *context;
    struct opengpu_native_job_source source={0};
    struct native_sources sources={.file=file};
    struct opengpu_native_job_copy copy={native_copy,native_resolve,&sources};
    struct opengpu_sched_dep *deps=NULL;
    struct opengpu_sched_job *job=NULL;
    struct drm_syncobj *out_sync=NULL;
    struct drm_exec exec;
    struct joint_texture_capture *textures=NULL;
    struct opengpu_joint_feedback_object *feedback=NULL;
    const struct drm_opengpu_native_layered_feedback *capture=NULL;
    void *records[8]={0};
    bool layered, textured, capturing;
    u64 plans_bytes,resources_bytes,max_refs,texture_pointer,seqno=0;
    u32 i;
    int ret=-EINVAL;
    if(!args)return -EINVAL;
    const bool images=args->version==OPENGPU_NATIVE_IMAGE_SUBMIT_VERSION ||
        args->version==OPENGPU_NATIVE_LAYERED_IMAGE_SUBMIT_VERSION;
    const bool buffered=images || args->version==OPENGPU_NATIVE_BUFFER_SUBMIT_VERSION ||
        args->version==OPENGPU_NATIVE_LAYERED_BUFFER_SUBMIT_VERSION;
    const u32 flags=args->flags;
    const int flag_error=native_submission_flags(gpu,buffered ? flags & ~OPENGPU_FRAGMENT_BUFFER_BOUNDS : flags);
    if(flag_error)return flag_error;
    textured=args->version==OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION;
    capturing=args->version==OPENGPU_NATIVE_LAYERED_FEEDBACK_SUBMIT_VERSION;
    layered=args->version==OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION || textured || capturing ||
        args->version==OPENGPU_NATIVE_LAYERED_BUFFER_SUBMIT_VERSION ||
        args->version==OPENGPU_NATIVE_LAYERED_IMAGE_SUBMIT_VERSION;
    texture_pointer=textured?args->reserved[1]:0;
    if((args->version!=1 && !layered && !buffered) || args->pad ||
        ((textured || capturing || buffered) ? !args->reserved[1] || !args->plan_count : !!args->reserved[1]) ||
        (layered?!args->reserved[0]:!!args->reserved[0]) ||
        args->plan_stride!=(layered?sizeof(struct drm_opengpu_native_layered_draw_plan):sizeof(struct drm_opengpu_native_draw_plan)) ||
        args->resource_stride!=sizeof(struct opengpu_native_frame_resource) ||
        !args->job || !args->frame || !args->states || !args->states_bytes || (args->states_bytes&511u) ||
        !args->resource_count || args->resource_count>27 || !args->resources ||
        (args->plan_count && (!args->plans || !args->draws || !args->draws_bytes)) ||
        args->draws_bytes>(1ULL<<32) || args->states_bytes>(1ULL<<32) ||
        args->draws_bytes>(u64)(~(size_t)0) || args->states_bytes>(u64)(~(size_t)0))return -EINVAL;
    if(buffered && !native_pointer_valid(args->reserved[1]))return -EINVAL;
    if((layered || buffered) && ((layered && !native_pointer_valid(args->reserved[0])) || !native_pointer_valid(args->job) ||
       !native_pointer_valid(args->frame) || !native_pointer_valid(args->draws) || !native_pointer_valid(args->states) ||
       !native_pointer_valid(args->plans) || !native_pointer_valid(args->resources)))return -EINVAL;
    if(buffered && !opengpu_native_fragment_buffers_supported(&gpu->hw.native_sources,
        gpu->hw.native_descriptor_preflight,gpu->mmu.enabled))
        return -EOPNOTSUPP;
    if((textured && !gpu->hw.native_sample_transport) || (layered!=gpu->hw.native_layered_transport) ||
       !gpu->hw.native_sources.available || !gpu->hw.native_descriptor_preflight ||
       !gpu->hw.native_sources.capacity || gpu->hw.native_sources.capacity>255)return -EOPNOTSUPP;
    if(capturing){
        struct opengpu_protected_tessellation_joint_geometry_profile profile;
        ret=opengpu_hw_protected_tessellation_joint_geometry_profile(gpu,&profile);
        if(ret || !profile.transform_feedback)return -EOPNOTSUPP;
        if(!native_pointer_valid(args->reserved[1]))return -EINVAL;
    }
    /* The GFS array is bounded by 4 GiB. Each 88 or 408 byte sidecar
     * is therefore smaller and fits the already checked size_t range. */
    const u32 buffer_count=buffered ? args->states_bytes/512u : 0;
    const size_t buffer_bytes=(size_t)buffer_count*(images ?
        sizeof(struct drm_opengpu_native_fragment_resources) : sizeof(struct drm_opengpu_native_fragment_buffers));
    plans_bytes=(u64)args->plan_count*args->plan_stride;
    resources_bytes=(u64)args->resource_count*sizeof(struct opengpu_native_frame_resource);
    max_refs=(u64)args->plan_count*(layered?61u:47u)+args->resource_count+(layered?1u:0u)+
        ((textured || capturing)?2u*OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE:0u)+
        (capturing?OPENGPU_TF_BINDINGS:0u)+(u64)buffer_count*(images?9u:5u);
    if(plans_bytes>(u64)(~(size_t)0) || max_refs>0xffffffffu ||
       max_refs*sizeof(*sources.refs)>(u64)(~(size_t)0) ||
       max_refs*sizeof(*deps)>(u64)(~(size_t)0))return -ERANGE;
#define COPY(index,pointer,bytes) do { \
    if(bytes){records[index]=vmemdup_user(u64_to_user_ptr(pointer),(size_t)(bytes)); \
        if(IS_ERR(records[index])){ret=PTR_ERR(records[index]);records[index]=NULL;goto out;}} \
} while(0)
    COPY(0,args->job,512u);COPY(1,args->frame,2048u);
    COPY(2,args->draws,args->draws_bytes);COPY(3,args->states,args->states_bytes);
    COPY(4,args->plans,plans_bytes);COPY(5,args->resources,resources_bytes);
    if(layered){
        const struct drm_opengpu_native_completion_view *completion;
        COPY(6,args->reserved[0],sizeof(struct drm_opengpu_native_completion_view));
        completion=records[6];
        if(completion->reserved[0] || completion->reserved[1]){ret=-EINVAL;goto out;}
    }
    if(buffered){COPY(7,args->reserved[1],buffer_bytes);}
    if(capturing){
        COPY(7,args->reserved[1],sizeof(*capture));
        capture=records[7];
        if(!capture->feedback_id || (capture->flags & ~OPENGPU_NATIVE_LAYERED_FEEDBACK_DISCARD)){
            ret=-EINVAL;goto out;
        }
        texture_pointer=capture->textures;
    }
#undef COPY
    source=(struct opengpu_native_job_source){.job=records[0],.frame=records[1],.draws=records[2],.states=records[3],
        .draws_bytes=args->draws_bytes,.states_bytes=args->states_bytes,.plans=layered?NULL:records[4],.plan_count=args->plan_count,
        .layered=layered,.layered_plans=layered?records[4]:NULL,
        .fragment_buffers=buffered && !images?records[7]:NULL,.fragment_resources=images?records[7]:NULL,
        .fragment_buffer_count=buffer_count,
        .fragment_image_features=images?gpu->hw.compute_resource_flags:0,
        .fragment_buffer_bounds=!!(flags&OPENGPU_FRAGMENT_BUFFER_BOUNDS),
        .resources=records[5],.resource_count=args->resource_count,.context=args->context_id,
        .capacity=gpu->hw.native_sources.capacity,.engines=gpu->hw.native_sources.engines,
        .scalar_fpu=!!(gpu->hw.capabilities&GPU_CAP_COMPUTE_SCALAR_FPU),
        .advanced_blend=gpu->hw.native_advanced_blend_transport,
        .sample_inputs=gpu->hw.native_sample_transport,
        .screen_linear=gpu->hw.native_screen_linear,
        .alpha_to_coverage=gpu->hw.native_sample_transport &&
            opengpu_native_sample_alpha_to_coverage(&gpu->hw.native_sources),
        .fragment_interpolation=gpu->hw.native_sample_transport &&
            opengpu_native_sample_fragment_interpolation(&gpu->hw.native_sources),
        .raster_sample_mask=gpu->hw.native_sample_transport &&
            opengpu_native_sample_raster_mask(&gpu->hw.native_sources),
        .fragment_pixel_mask=gpu->hw.native_sample_transport &&
            opengpu_native_sample_pixel_mask(&gpu->hw.native_sources),
        .raster_center_coverage=gpu->hw.native_sample_transport &&
            opengpu_native_sample_center_coverage(&gpu->hw.native_sources),
        .ordered_dither=gpu->hw.native_sample_transport &&
            opengpu_native_sample_ordered_dither(&gpu->hw.native_sources)};
    if(layered)source.completion=((const struct drm_opengpu_native_completion_view *)records[6])->view;
    if(texture_pointer){
        if(!gpu->hw.native_sample_transport){ret=-EOPNOTSUPP;goto out;}
        ret=joint_capture_textures(texture_pointer,true,gpu->hw.native_interleaved_multisample,&textures);
        if(ret)goto out;
        if ((textures->source.stages[OPENGPU_SIX_STAGE_TEXTURE_STAGE_VERTEX].binding_count &&
             !source.raster_center_coverage) ||
            (textures->uses_astc && !gpu->hw.native_compressed_texture_formats) ||
            (textures->uses_packed_stencil && !gpu->hw.native_packed_stencil)) {
            ret = -EOPNOTSUPP;
            goto out;
        }
        source.direct_textures=&textures->source;
        source.fragment_sampler_arrays=gpu->hw.native_fragment_sampler_arrays;
    }
    /* These identities are checked against every copied record by the builder. */
    source.pass=opengpu_native_advanced_blend_word(records[0],OPENGPU_NATIVE_BINNED_JOB_JOB_IDENTITY_PASS_WORD);
    source.generation=opengpu_native_advanced_blend_word(records[0],OPENGPU_NATIVE_BINNED_JOB_JOB_IDENTITY_GENERATION_WORD);
    sources.capacity=max_refs;
    sources.refs=kvzalloc((size_t)max_refs*sizeof(*sources.refs),GFP_KERNEL);
    deps=kvzalloc((size_t)max_refs*sizeof(*deps),GFP_KERNEL);
    if(!sources.refs || !deps){ret=-ENOMEM;goto out;}
    /* Capture the input fence before copying sources; do not re-read a
     * replaceable syncobj at scheduler enqueue. No reservation or submit lock
     * is held while this producer is allowed to make progress. */
    if(args->in_syncobj){
        struct dma_fence *input=NULL;
        ret=drm_syncobj_find_fence(file,args->in_syncobj,0,0,&input);
        if(ret)goto out;
        ret=opengpu_hw_fence_wait(gpu,input,OPENGPU_DRAW_WAIT_MS+100,true);
        dma_fence_put(input);if(ret)goto out;
    }
    mutex_lock(&render_file->lock);
    context=opengpu_context_lookup(render_file,args->context_id);
    if(!context || !context->vm.enabled){ret=-EINVAL;goto out_file;}
    if(capture){
        ret=native_active_feedback(gpu,context,capture->feedback_id,&feedback);
        if(ret)goto out_file;
        source.feedback=&feedback->source;
    }
    ret=native_collect(&sources,&source);
    if(!ret)ret=joint_retain_textures(&sources,textures);
    if(!ret && feedback)ret=native_retain_feedback(&sources,feedback);
    if(ret)goto out_file;
    if(args->out_syncobj){out_sync=drm_syncobj_find(file,args->out_syncobj);if(!out_sync){ret=-ENOENT;goto out_file;}}
    for(i=0;i<sources.count;++i)deps[i]=(struct opengpu_sched_dep){sources.refs[i].object,
        sources.refs[i].writable?DMA_RESV_USAGE_READ:DMA_RESV_USAGE_WRITE,
        sources.refs[i].writable?DMA_RESV_USAGE_WRITE:DMA_RESV_USAGE_READ};
    drm_exec_init(&exec,DRM_EXEC_INTERRUPTIBLE_WAIT|DRM_EXEC_IGNORE_DUPLICATES,0);
    drm_exec_until_all_locked(&exec){
        for(i=0,ret=0;!ret && i<sources.count;++i)ret=drm_exec_prepare_obj(&exec,sources.refs[i].object,1);
        drm_exec_retry_on_contention(&exec);if(ret)goto out_exec;
    }
    /* Producer waits do not hold submit_lock. Retirement and fault recovery
     * remain independently able to drain and release previous owners. */
    for(i=0;i<sources.count;++i){
        struct dma_resv_iter cursor;
        struct dma_fence *producer;
        dma_resv_for_each_fence(&cursor,sources.refs[i].object->resv,deps[i].wait_usage,producer){
            if(feedback && !sources.refs[i].handle && producer==feedback->discard_fence)
                continue;
            ret=opengpu_hw_fence_wait(gpu,producer,OPENGPU_DRAW_WAIT_MS+100,true);
            if(ret)goto out_exec;
        }
    }
    sources.producers_complete=true;
    if(feedback){
        struct native_draw_job *draw=kzalloc(sizeof(*draw),GFP_KERNEL);
        if(!draw){ret=-ENOMEM;goto out_exec;}
        native_draw_feedback(draw,feedback,capture->flags & OPENGPU_NATIVE_LAYERED_FEEDBACK_DISCARD);
        job=&draw->job;
    }else{
        job=kzalloc(sizeof(*job),GFP_KERNEL);if(!job){ret=-ENOMEM;goto out_exec;}
    }
    job->gpu=gpu;job->context=context;job->vm=&context->vm;job->type=OPENGPU_SCHED_NATIVE_BINNED;
    ret=native_create_owner(job,flags);
    if(ret)goto out_exec;
    ret=opengpu_native_job_snapshot_build(job->native_owner,&source,&copy,&job->native_job_segment);
    if(!ret)ret=opengpu_admission_native_lock(gpu);
    if(!ret){
        ret=opengpu_private_snapshot_prepare(job->native_owner);
        if(!ret)ret=opengpu_private_snapshot_publish(job->native_owner);
        if(!ret)ret=opengpu_sched_job_submit_locked(render_file,file,context,job,0,out_sync,deps,sources.count,&seqno);
        opengpu_admission_unlock(gpu);
    }
    if(!ret){
        job=NULL;args->fence_seqno=seqno;
        if(feedback)native_feedback_set_fence(feedback,context->last_fence);
    }
out_exec:
    if(job){
        int revoke=job->native_owner?opengpu_private_snapshot_retire(job->native_owner):0;
        if(revoke){
            native_quarantine_sources(job, &sources);
            ret=revoke;
            dev_err(gpu->dev,"retaining failed native submission after owner revocation failure: %d\n",revoke);
        }else kfree(job);
    }
    drm_exec_fini(&exec);
out_file:
    if(out_sync)drm_syncobj_put(out_sync);
    mutex_unlock(&render_file->lock);
out:
    for(i=0;i<sources.count;++i)drm_gem_object_put(sources.refs[i].object);
    kvfree(textures);
    kvfree(deps);kvfree(sources.refs);
    for(i=0;i<sizeof(records)/sizeof(records[0]);++i)kvfree(records[i]);
    return ret;
}

struct dma_fence *opengpu_native_binned_job_run(struct opengpu_sched_job *job)
{
    struct dma_fence *fence;
    int ret;

    if (job->joint_feedback) {
        struct native_draw_job *draw = container_of(job, struct native_draw_job, job);

        ret = opengpu_hw_native_binned_feedback(job->gpu, job->native_owner,
            job->context, job->native_job_segment, job->joint_feedback, &fence);
        if (!ret)
            draw->feedback->checkpoint = draw->capture.checkpoint;
    } else {
        ret = opengpu_hw_native_binned_async(job->gpu, job->native_owner,
            job->context, job->native_job_segment, &fence);
    }
    return ret ? ERR_PTR(ret) : fence;
}

/* Separate protected tessellation admission. This does not extend the old
 * trusted GNQ ioctl or native binned discovery. No ioctl number is registered. */
int opengpu_hw_protected_tessellation_profile(struct opengpu_device *gpu,
    struct opengpu_protected_tessellation_profile *profile)
{
    (void)gpu;(void)profile;
    /* Future probe must bind exact GNT4/5/6, GUR3/GUB3, provider launch/RAM
     * initialization, private MMU route and cancellation/retirement contracts.
     * Legacy capability bits and a caller-supplied profile are insufficient. */
    return -EOPNOTSUPP;
}
struct dma_fence *opengpu_protected_tessellation_job_run(struct opengpu_sched_job *job)
{
    struct opengpu_protected_tessellation_profile profile;
    struct dma_fence *fence;
    int ret;

    if (job->joint_report_kind == OPENGPU_TESSELLATION_JOINT_REPORT_GNZ3) {
        if (!job->joint_geometry_report || job->joint_report)
            return ERR_PTR(-EINVAL);
        if (job->joint_feedback) {
            struct native_draw_job *joint = container_of(job, struct native_draw_job, job);

            ret = opengpu_hw_protected_tessellation_joint_geometry_feedback(job->gpu, job->native_owner,
                job->context, job->native_job_segment, job->joint_geometry_report, job->joint_feedback, &fence);
            if (!ret)
                joint->feedback->checkpoint = job->joint_feedback->checkpoint;
        } else
            ret = opengpu_hw_protected_tessellation_joint_geometry_async(job->gpu, job->native_owner,
                job->context, job->native_job_segment, job->joint_geometry_report, &fence);
        return ret ? ERR_PTR(ret) : fence;
    }
    if (job->joint_feedback)
        return ERR_PTR(-EINVAL);
    if (job->joint_report_kind == OPENGPU_TESSELLATION_JOINT_REPORT_GNZ2) {
        if (!job->joint_report || job->joint_geometry_report)
            return ERR_PTR(-EINVAL);
        ret = opengpu_hw_protected_tessellation_joint_async(job->gpu, job->native_owner,
            job->context, job->native_job_segment, NULL, job->joint_report, &fence);
        return ret ? ERR_PTR(ret) : fence;
    }
    if (job->joint_report || job->joint_geometry_report ||
        job->joint_report_kind != OPENGPU_TESSELLATION_JOINT_REPORT_NONE)
        return ERR_PTR(-EINVAL);
    ret = opengpu_hw_protected_tessellation_profile(job->gpu, &profile);
    /* Even a future profile getter cannot silently enable a legacy kick. A
     * matched private-owner hardware route must be supplied independently. */
    return ERR_PTR(ret?ret:-EOPNOTSUPP);
}
static int native_collect_protected_tessellation(struct native_sources *sources,
    const struct opengpu_protected_tessellation_source *s)
{
    u32 i,j,stage;int ret;
    for(i=0;i<s->plan_count;++i){
        const struct opengpu_protected_tessellation_plan *p=&s->plans[i];
        const struct drm_opengpu_native_program_view *code[2]={&p->control_program,&p->evaluation_program};
        const struct drm_opengpu_native_uniform_stage *uniforms[2]={&p->control_uniforms,&p->evaluation_uniforms};
        for(stage=0;stage<2;++stage){
            const struct drm_opengpu_compute_uniform_view v={.handle=code[stage]->handle,.offset=code[stage]->offset,.bytes=code[stage]->bytes};
            ret=native_view(sources,&v,false);if(ret)return ret;
            for(j=0;j<12;++j){ret=native_view(sources,&uniforms[stage]->blocks[j],false);if(ret)return ret;}
            ret=native_view(sources,&uniforms[stage]->defaults,false);if(ret)return ret;
        }
        const struct opengpu_protected_tessellation_input *v=&p->input;
        if(!v->handle){if(v->offset || v->bytes)return -EINVAL;continue;}
        if(!v->bytes || v->offset>~(u64)0-v->bytes)return -EINVAL;
        ret=native_retain(sources,v->handle,false);if(ret)return ret;
        for(j=0;j<sources->count;++j)if(sources->refs[j].handle==v->handle &&
            v->offset+v->bytes>sources->refs[j].object->size)return -ERANGE;
    }
    for(i=0;i<s->state_plan_count;++i){
        const struct opengpu_protected_tessellation_state_plan *p=&s->state_plans[i];
        const struct drm_opengpu_compute_uniform_view v={.handle=p->fragment_program.handle,
            .offset=p->fragment_program.offset,.bytes=p->fragment_program.bytes};
        ret=native_view(sources,&v,false);if(ret)return ret;
        for(j=0;j<12;++j){ret=native_view(sources,&p->fragment_uniforms.blocks[j],false);if(ret)return ret;}
        ret=native_view(sources,&p->fragment_uniforms.defaults,false);if(ret)return ret;
    }
    for(i=0;i<s->resource_count;++i){
        const struct opengpu_native_frame_resource *r=&s->resources[i];
        ret=native_retain(sources,r->gem_handle,!!(r->access&OPENGPU_NATIVE_FRAME_RESOURCE_WRITE));if(ret)return ret;
    }
    return 0;
}
/* The production wrapper obtains verified from the hardware getter, never
 * userspace. CPU composition tests invoke this body with an explicit test
 * profile; they do not exercise or replace the unavailable production probe. */
static int protected_tessellation_submit_verified(struct drm_device *drm,
    struct opengpu_protected_tessellation_request *request,struct drm_file *file,
    const struct opengpu_protected_tessellation_profile *verified)
{
    struct opengpu_protected_tessellation_request captured;
    struct opengpu_protected_tessellation_profile profile;
    struct opengpu_device *gpu=dev_get_drvdata(drm->dev);
    struct opengpu_file *render_file=file->driver_priv;
    struct opengpu_render_context *context;
    struct opengpu_protected_tessellation_source source={0};
    struct native_sources sources={.file=file};
    struct opengpu_native_job_copy copy={native_copy,native_resolve,&sources};
    struct opengpu_sched_dep *deps=NULL;
    struct opengpu_sched_job *job=NULL;
    struct drm_syncobj *out_sync=NULL;
    struct drm_exec exec;
    void *records[7]={0};
    u64 plans_bytes,state_plans_bytes,resources_bytes,max_refs,seqno=0;
    u32 i;int ret=-EINVAL;
    if(!request || !verified)return -EINVAL;
    profile=*verified;
    if(!opengpu_protected_tessellation_profile_valid(&profile))return -EOPNOTSUPP;
    captured=*request;
    const struct opengpu_protected_tessellation_request *args=&captured;
    const int flag_error=native_submission_flags(gpu,args->flags);
    if(flag_error)return flag_error;
    if(args->version!=1 || args->pad || args->reserved[0] || args->reserved[1] ||
        args->plan_stride!=sizeof(struct opengpu_protected_tessellation_plan) ||
        args->state_plan_stride!=sizeof(struct opengpu_protected_tessellation_state_plan) ||
        args->resource_stride!=sizeof(struct opengpu_native_frame_resource) ||
        !args->job || !args->frame || !args->states || !args->states_bytes || (args->states_bytes&511u) ||
        !args->state_plan_count || !args->state_plans || !args->resources || !args->resource_count || args->resource_count>27 ||
        (args->plan_count?(!args->plans || !args->sequences || !args->sequences_bytes):(args->plans || args->sequences || args->sequences_bytes)) ||
        args->sequences_bytes>(1ULL<<32) || args->states_bytes>(1ULL<<32) ||
        args->sequences_bytes>(u64)(~(size_t)0) || args->states_bytes>(u64)(~(size_t)0))return -EINVAL;
    const u64 pointers[]={args->job,args->frame,args->sequences,args->states,args->plans,args->state_plans,args->resources};
    for(i=0;i<7;++i)if(!native_pointer_valid(pointers[i]))return -EINVAL;
    plans_bytes=(u64)args->plan_count*sizeof(struct opengpu_protected_tessellation_plan);
    state_plans_bytes=(u64)args->state_plan_count*sizeof(struct opengpu_protected_tessellation_state_plan);
    resources_bytes=(u64)args->resource_count*sizeof(struct opengpu_native_frame_resource);
    max_refs=(u64)args->plan_count*29u+(u64)args->state_plan_count*14u+args->resource_count;
    if(plans_bytes>(u64)(~(size_t)0) || state_plans_bytes>(u64)(~(size_t)0) || max_refs>0xffffffffu ||
       max_refs*sizeof(*sources.refs)>(u64)(~(size_t)0) || max_refs*sizeof(*deps)>(u64)(~(size_t)0))return -ERANGE;
#define PT_COPY(index,pointer,bytes) do { \
    if(bytes){records[index]=vmemdup_user(u64_to_user_ptr(pointer),(size_t)(bytes)); \
        if(IS_ERR(records[index])){ret=PTR_ERR(records[index]);records[index]=NULL;goto out;}} \
} while(0)
    PT_COPY(0,args->job,512u);PT_COPY(1,args->frame,2048u);
    PT_COPY(2,args->sequences,args->sequences_bytes);PT_COPY(3,args->states,args->states_bytes);
    PT_COPY(4,args->plans,plans_bytes);PT_COPY(5,args->state_plans,state_plans_bytes);PT_COPY(6,args->resources,resources_bytes);
#undef PT_COPY
    source=(struct opengpu_protected_tessellation_source){.job=records[0],.frame=records[1],.sequences=records[2],.states=records[3],
        .sequences_bytes=args->sequences_bytes,.states_bytes=args->states_bytes,.plans=records[4],.plan_count=args->plan_count,
        .state_plans=records[5],.state_plan_count=args->state_plan_count,.resources=records[6],.resource_count=args->resource_count,
        .context=args->context_id,.profile=profile};
    source.pass=opengpu_native_advanced_blend_word(records[0],OPENGPU_NATIVE_BINNED_JOB_JOB_IDENTITY_PASS_WORD);
    source.generation=opengpu_native_advanced_blend_word(records[0],OPENGPU_NATIVE_BINNED_JOB_JOB_IDENTITY_GENERATION_WORD);
    sources.capacity=max_refs;sources.refs=kvzalloc((size_t)max_refs*sizeof(*sources.refs),GFP_KERNEL);
    deps=kvzalloc((size_t)max_refs*sizeof(*deps),GFP_KERNEL);
    if(!sources.refs || !deps){ret=-ENOMEM;goto out;}
    if(args->in_syncobj){
        struct dma_fence *input=NULL;
        ret=drm_syncobj_find_fence(file,args->in_syncobj,0,0,&input);if(ret)goto out;
        ret=opengpu_hw_fence_wait(gpu,input,OPENGPU_DRAW_WAIT_MS+100,true);
        dma_fence_put(input);if(ret)goto out;
    }
    mutex_lock(&render_file->lock);
    context=opengpu_context_lookup(render_file,args->context_id);
    if(!context || !context->vm.enabled){ret=-EINVAL;goto out_file;}
    ret=native_collect_protected_tessellation(&sources,&source);if(ret)goto out_file;
    if(args->out_syncobj){out_sync=drm_syncobj_find(file,args->out_syncobj);if(!out_sync){ret=-ENOENT;goto out_file;}}
    for(i=0;i<sources.count;++i)deps[i]=(struct opengpu_sched_dep){sources.refs[i].object,
        sources.refs[i].writable?DMA_RESV_USAGE_READ:DMA_RESV_USAGE_WRITE,
        sources.refs[i].writable?DMA_RESV_USAGE_WRITE:DMA_RESV_USAGE_READ};
    drm_exec_init(&exec,DRM_EXEC_INTERRUPTIBLE_WAIT|DRM_EXEC_IGNORE_DUPLICATES,0);
    drm_exec_until_all_locked(&exec){
        for(i=0,ret=0;!ret && i<sources.count;++i)ret=drm_exec_prepare_obj(&exec,sources.refs[i].object,1);
        drm_exec_retry_on_contention(&exec);if(ret)goto out_exec;
    }
    /* No submit_lock while producer fences can require old-owner retirement. */
    for(i=0;i<sources.count;++i){
        struct dma_resv_iter cursor;struct dma_fence *producer;
        dma_resv_for_each_fence(&cursor,sources.refs[i].object->resv,deps[i].wait_usage,producer){
            ret=opengpu_hw_fence_wait(gpu,producer,OPENGPU_DRAW_WAIT_MS+100,true);if(ret)goto out_exec;
        }
    }
    sources.producers_complete=true;
    job=kzalloc(sizeof(*job),GFP_KERNEL);if(!job){ret=-ENOMEM;goto out_exec;}
    job->gpu=gpu;job->context=context;job->vm=&context->vm;job->type=OPENGPU_SCHED_PROTECTED_TESSELLATION;
    ret=native_create_owner(job,args->flags);
    if(ret)goto out_exec;
    ret=opengpu_protected_tessellation_build(job->native_owner,&source,&copy,&job->native_job_segment);
    if(!ret)ret=opengpu_admission_native_lock(gpu);
    if(!ret){
        ret=opengpu_private_snapshot_prepare(job->native_owner);
        if(!ret)ret=opengpu_private_snapshot_publish(job->native_owner);
        if(!ret)ret=opengpu_sched_job_submit_locked(render_file,file,context,job,0,out_sync,deps,sources.count,&seqno);
        opengpu_admission_unlock(gpu);
    }
    if(!ret){job=NULL;request->fence_seqno=seqno;}
out_exec:
    if(job){
        int revoke=job->native_owner?opengpu_private_snapshot_retire(job->native_owner):0;
        if(revoke){
            native_quarantine_sources(job, &sources);
            ret=revoke;
            dev_err(gpu->dev,"retaining protected tessellation originals after owner revocation failure: %d\n",revoke);
        }else kfree(job);
    }
    drm_exec_fini(&exec);
out_file:
    if(out_sync)drm_syncobj_put(out_sync);
    mutex_unlock(&render_file->lock);
out:
    for(i=0;i<sources.count;++i)drm_gem_object_put(sources.refs[i].object);
    kvfree(deps);kvfree(sources.refs);for(i=0;i<7;++i)kvfree(records[i]);return ret;
}
int opengpu_protected_tessellation_ioctl(struct drm_device *drm,void *data,struct drm_file *file)
{
    struct opengpu_protected_tessellation_profile profile;
    int ret;
    if(!drm || !file || !data)return -EINVAL;
    ret=opengpu_hw_protected_tessellation_profile(dev_get_drvdata(drm->dev),&profile);
    if(ret)return ret; /* Before request dereference, lookup, usercopy or allocation. */
    return protected_tessellation_submit_verified(drm,data,file,&profile);
}

enum joint_record {
    JOINT_JOB, JOINT_FRAME, JOINT_SEQUENCES, JOINT_STATES, JOINT_DRAWS,
    JOINT_DRAW_PLANS, JOINT_INVOCATIONS, JOINT_RANGES, JOINT_PLANS, JOINT_STATE_PLANS,
    JOINT_RESOURCES, JOINT_GEOMETRY_PLANS, JOINT_RECORD_COUNT,
};

static int joint_capture_request(const struct drm_opengpu_submit_tessellation_joint *args,
    bool geometry, u64 geometry_plans,
    void **records, struct opengpu_protected_tessellation_joint_source *source)
{
    const u64 pointers[JOINT_RECORD_COUNT] = {
        args->job, args->frame, args->sequences, args->states, args->draws,
        args->draw_plans, args->invocations, args->ranges, args->plans, args->state_plans,
        args->resources, geometry_plans,
    };
    const u64 sizes[JOINT_RECORD_COUNT] = {
        OPENGPU_TESS_JOINT_BYTES, OPENGPU_NATIVE_BINNED_FRAME_BYTES,
        args->sequences_bytes, (u64)args->state_count * OPENGPU_TYPED_FRAGMENT_STATE_BYTES,
        (u64)args->draw_count * OPENGPU_NATIVE_BINNED_DRAW_BYTES,
        (u64)args->draw_count * sizeof(*source->draw_plans),
        (u64)args->invocation_count * sizeof(*source->invocations),
        (u64)args->range_count * sizeof(*source->ranges),
        (u64)args->range_count * sizeof(*source->plans),
        (u64)args->state_count * sizeof(*source->state_plans),
        (u64)args->resource_count * sizeof(*source->resources),
        geometry ? (u64)args->range_count * sizeof(struct opengpu_joint_geometry_plan) : 0,
    };
    u32 i, stride;

    if (args->version != OPENGPU_TESSELLATION_JOINT_SUBMIT_VERSION ||
        args->reserved[0] || args->reserved[1] ||
        !args->resource_count || args->resource_count > 27 ||
        args->invocation_count > args->range_count || (args->range_count && !args->state_count) ||
        (!args->range_count && (args->draw_count || args->invocation_count || args->state_count)) ||
        sizes[JOINT_SEQUENCES] > (1ULL << 32) || sizes[JOINT_STATES] > (1ULL << 32) ||
        sizes[JOINT_DRAWS] > (1ULL << 32))
        return -EINVAL;
    for (i = 0; i < JOINT_RECORD_COUNT; i++) {
        if (!!pointers[i] != !!sizes[i] || !native_pointer_valid(pointers[i]))
            return -EINVAL;
        if (sizes[i] > (size_t)-1 || sizes[i] > (1ULL << 32))
            return -ERANGE;
    }
    /* Match the small canonical root before copying variable-length arrays. */
    records[JOINT_JOB] = vmemdup_user(u64_to_user_ptr(args->job), OPENGPU_TESS_JOINT_BYTES);
    if (IS_ERR(records[JOINT_JOB])) {
        int ret = PTR_ERR(records[JOINT_JOB]);

        records[JOINT_JOB] = NULL;
        return ret;
    }
    if (!(geometry ? opengpu_protected_tessellation_joint_geometry_job_canonical(records[JOINT_JOB],
                       OPENGPU_TESS_JOINT_BYTES, false) :
                   opengpu_protected_tessellation_joint_job_canonical(records[JOINT_JOB],
                       OPENGPU_TESS_JOINT_BYTES, false)))
        return -EINVAL;
#define JOINT_WORD(field) opengpu_native_advanced_blend_word(records[JOINT_JOB], OPENGPU_TESS_JOINT_##field##_WORD)
    stride = JOINT_WORD(SEQUENCE_STRIDE);
    if (JOINT_WORD(IDENTITY_CONTEXT) != args->context_id ||
        JOINT_WORD(SEQUENCE_COUNT) != args->range_count ||
        JOINT_WORD(DIRECTORY_DRAWCOUNT) != args->draw_count ||
        JOINT_WORD(DIRECTORY_INVOCATIONCOUNT) != args->invocation_count ||
        sizes[JOINT_SEQUENCES] != (args->range_count ?
            (u64)(args->range_count - 1) * stride + OPENGPU_NATIVE_TESSELLATION_SEQUENCE_BYTES : 0))
        return -EINVAL;

    for (i = JOINT_FRAME; i < JOINT_RECORD_COUNT; i++) {
        if (!sizes[i])
            continue;
        records[i] = vmemdup_user(u64_to_user_ptr(pointers[i]), (size_t)sizes[i]);
        if (IS_ERR(records[i])) {
            int ret = PTR_ERR(records[i]);

            records[i] = NULL;
            return ret;
        }
    }
    *source = (struct opengpu_protected_tessellation_joint_source) {
        .job = records[JOINT_JOB], .frame = records[JOINT_FRAME],
        .sequences = records[JOINT_SEQUENCES], .states = records[JOINT_STATES],
        .draws = records[JOINT_DRAWS], .sequences_bytes = sizes[JOINT_SEQUENCES],
        .states_bytes = sizes[JOINT_STATES], .draws_bytes = sizes[JOINT_DRAWS],
        .draw_plans = records[JOINT_DRAW_PLANS], .invocations = records[JOINT_INVOCATIONS],
        .ranges = records[JOINT_RANGES], .plans = records[JOINT_PLANS],
        .state_plans = records[JOINT_STATE_PLANS], .resources = records[JOINT_RESOURCES],
        .draw_count = args->draw_count, .draw_plan_count = args->draw_count,
        .invocation_count = args->invocation_count, .range_count = args->range_count,
        .plan_count = args->range_count, .state_plan_count = args->state_count,
        .resource_count = args->resource_count, .context = args->context_id,
        .pass = JOINT_WORD(IDENTITY_PASS), .generation = JOINT_WORD(IDENTITY_GENERATION),
    };
#undef JOINT_WORD
    return 0;
}

static int joint_retain_stage(struct native_sources *sources,
    const struct drm_opengpu_native_program_view *code,
    const struct drm_opengpu_native_uniform_stage *uniforms)
{
    const struct drm_opengpu_compute_uniform_view view = {
        .handle = code->handle, .offset = code->offset, .bytes = code->bytes,
    };
    int ret = native_view(sources, &view, false);
    u32 i;

    for (i = 0; !ret && i < OPENGPU_NATIVE_UNIFORM_BLOCKS; i++)
        ret = native_view(sources, &uniforms->blocks[i], false);
    return ret ? ret : native_view(sources, &uniforms->defaults, false);
}

static int joint_collect_sources(struct native_sources *sources,
    const struct opengpu_protected_tessellation_joint_source *s,
    const struct opengpu_joint_geometry_plan *geometry)
{
    const struct opengpu_native_job_source draws_and_frame = {
        .plans = s->draw_plans, .plan_count = s->draw_plan_count,
        .resources = s->resources, .resource_count = s->resource_count,
    };
    int ret = native_collect(sources, &draws_and_frame);
    u32 i;

    for (i = 0; !ret && i < s->plan_count; i++) {
        const struct opengpu_protected_tessellation_joint_plan *p = &s->plans[i];

        ret = joint_retain_stage(sources, &p->control_program, &p->control_uniforms);
        if (!ret)
            ret = joint_retain_stage(sources, &p->evaluation_program, &p->evaluation_uniforms);
        if (!ret && geometry)
            ret = joint_retain_stage(sources, &geometry[i].program, &geometry[i].uniforms);
    }
    for (i = 0; !ret && i < s->state_plan_count; i++) {
        const struct opengpu_protected_tessellation_state_plan *p = &s->state_plans[i];

        ret = joint_retain_stage(sources, &p->fragment_program, &p->fragment_uniforms);
    }
    return ret;
}


static int joint_texture_binding(const struct drm_opengpu_joint_texture_binding *input,
    const struct drm_opengpu_joint_texture_binding_v2 *color,
    struct opengpu_six_stage_texture_binding_source *binding, struct opengpu_compute_texture_level_config *levels,
    bool interleaved_multisample)
{
    const struct drm_opengpu_compute_texture_view *view = &input->view;
    bool buffer = view->target == OPENGPU_TEXTURE_BUFFER_TARGET;
    bool multisample = opengpu_compute_texture_target_multisample(view->target);
    bool has_border = color && (color->border_flags & OPENGPU_JOINT_TEXTURE_HAS_BORDER_COLOR);

    if (!input->texels.handle || !input->texels.bytes || view->slot || view->pad ||
        !view->level_count || view->level_count > OPENGPU_COMPUTE_TEXTURE_LEVEL_SLOTS ||
        (!buffer && !multisample && view->compare_enable > 1) ||
        ((buffer || multisample) && view->level_count != 1))
        return -EINVAL;
    if (color) {
        if (color->pad || (color->border_flags & ~OPENGPU_JOINT_TEXTURE_HAS_BORDER_COLOR) ||
            (has_border && (buffer || multisample)))
            return -EINVAL;
        for (u32 i = 0; !has_border && i < 4; ++i)
            if (color->border_float[i] || color->border_int[i])
                return -EINVAL;
    }
    *binding = (struct opengpu_six_stage_texture_binding_source) {
        .texels = input->texels,
        .image = {
            .target = view->target, .format = view->format, .width = buffer ? 1u : view->width,
            .height = view->height, .depth = view->depth, .layers = view->layers,
            .base_level = view->base_level, .max_level = view->max_level, .swizzle_version = view->swizzle_version,
            .buffer_texels = buffer ? view->buffer_texels : 0,
            .buffer_bytes = buffer ? view->levels[0].buffer_bytes : 0,
        },
        .sampler = {
            .min_filter = view->min_filter, .mag_filter = view->mag_filter,
            .wrap_s = view->wrap_s, .wrap_t = view->wrap_t, .wrap_r = view->wrap_r,
            .min_lod_bits = view->min_lod_bits, .max_lod_bits = view->max_lod_bits,
            .compare_enable = !!view->compare_enable, .compare_function = view->compare_function,
            .has_border_color = has_border,
        },
        .levels = levels, .level_count = view->level_count,
    };
    if (has_border) {
        memcpy(binding->sampler.border_float, color->border_float, sizeof(color->border_float));
        memcpy(binding->sampler.border_int, color->border_int, sizeof(color->border_int));
    }
    memcpy(binding->image.swizzle, view->swizzle, sizeof(binding->image.swizzle));
    for (u32 i = 0; i < view->level_count; ++i) {
        const struct drm_opengpu_compute_texture_level *level = &view->levels[i];

        if (level->offset > 0xffffffffu ||
            (multisample ? level->sample_pitch > 0xffffffffu : level->pad != 0) ||
            (level->flags & ~OPENGPU_COMPUTE_TEXTURE_LEVEL_BLOCK_4X4))
            return -EINVAL;
        if (multisample && !level->sample_pitch && !interleaved_multisample)
            return -EOPNOTSUPP;
        levels[i] = (struct opengpu_compute_texture_level_config) {
            .target = view->target, .level = level->level, .base = (u32)level->offset,
            .width = buffer ? 1u : level->width, .height = level->height,
            .layers = level->layers, .depth = level->depth,
            .row_pitch = buffer ? 0 : level->row_pitch,
            .slice_pitch = multisample ? 0 : level->slice_pitch,
            .layer_pitch = level->layer_pitch, .block_bytes = level->block_bytes,
            .samples = multisample ? level->samples : 0,
            .sample_pitch = multisample ? (u32)level->sample_pitch : 0,
            .block_4x4 = !!(level->flags & OPENGPU_COMPUTE_TEXTURE_LEVEL_BLOCK_4X4),
            .buffer_texels = buffer ? level->buffer_texels : 0,
            .buffer_bytes = buffer ? level->buffer_bytes : 0,
        };
    }
    return 0;
}

static int joint_capture_textures(u64 pointer, bool direct_draw, bool interleaved_multisample,
    struct joint_texture_capture **out)
{
    struct drm_opengpu_joint_texture_bindings *list;
    void *bindings;
    struct joint_texture_capture *capture;
    u32 seen[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT][3] = {0};
    int ret = -EINVAL;

    if (!pointer || !native_pointer_valid(pointer))
        return -EINVAL;
    list = vmemdup_user(u64_to_user_ptr(pointer), sizeof(*list));
    if (IS_ERR(list))
        return PTR_ERR(list);
    if (!list->count || list->count > OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS ||
        (direct_draw && list->count > 2u * OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE) ||
        (list->version && list->version != OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION) ||
        !list->bindings || !native_pointer_valid(list->bindings))
        goto free_list;
    const bool extended = list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION;
    const size_t stride = extended ? sizeof(struct drm_opengpu_joint_texture_binding_v2) :
                                     sizeof(struct drm_opengpu_joint_texture_binding);
    bindings = vmemdup_user(u64_to_user_ptr(list->bindings), list->count * stride);
    if (IS_ERR(bindings)) {
        ret = PTR_ERR(bindings);
        goto free_list;
    }
    capture = kvzalloc(sizeof(*capture), GFP_KERNEL);
    if (!capture) {
        ret = -ENOMEM;
        goto free_bindings;
    }
    for (u32 i = 0; i < list->count; ++i) {
        const struct drm_opengpu_joint_texture_binding_v2 *color = extended ?
            &((const struct drm_opengpu_joint_texture_binding_v2 *)bindings)[i] : NULL;
        const struct drm_opengpu_joint_texture_binding *input = color ? &color->binding :
            &((const struct drm_opengpu_joint_texture_binding *)bindings)[i];
        u32 stage = input->stage, unit = input->unit, slot, bit;
        struct opengpu_six_stage_texture_stage_source *target;
        struct opengpu_six_stage_texture_map *map;

        if (stage >= OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT || unit >= OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS ||
            (direct_draw && (stage > OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT ||
                             unit >= OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE))) {
            ret = -EINVAL;
            goto free_capture;
        }
        target = &capture->source.stages[stage];
        map = &capture->source.maps[stage];
        slot = direct_draw ? unit : target->binding_count;
        bit = 1u << (unit % 32u);
        if (slot >= OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE || (seen[stage][unit / 32u] & bit)) {
            ret = -EINVAL;
            goto free_capture;
        }
        ret = joint_texture_binding(input, color, &capture->bindings[stage][slot], capture->levels[i],
                                    interleaved_multisample);
        if (ret)
            goto free_capture;
        map->units[slot] = unit;
        map->active_mask |= 1u << slot;
        seen[stage][unit / 32u] |= bit;
        capture->uses_astc |= opengpu_compute_texture_astc_format(input->view.format);
        capture->uses_packed_stencil |= opengpu_compute_texture_packed_stencil_format(input->view.format);
        target->bindings = capture->bindings[stage];
        if (target->binding_count <= slot)
            target->binding_count = slot + 1;
    }
    capture->count = list->count;
    *out = capture;
    capture = NULL;
free_capture:
    kvfree(capture);
free_bindings:
    kvfree(bindings);
free_list:
    kvfree(list);
    return ret;
}

static int joint_retain_textures(struct native_sources *sources, const struct joint_texture_capture *capture)
{
    if (!capture)
        return 0;
    for (u32 stage = 0; stage < OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT; ++stage) {
        const struct opengpu_six_stage_texture_stage_source *views = &capture->source.stages[stage];
        for (u32 slot = 0; slot < views->binding_count; ++slot) {
            if (!(capture->source.maps[stage].active_mask & (1u << slot)))
                continue;
            int ret = native_view(sources, &views->bindings[slot].texels, false);
            if (ret)
                return ret;
        }
    }
    return 0;
}

static int joint_build_geometry(struct opengpu_private_snapshot *owner,
    const struct opengpu_protected_tessellation_joint_source *s,
    const struct opengpu_joint_geometry_plan *geometry_plans,
    const struct opengpu_protected_tessellation_joint_geometry_profile *profile, const struct opengpu_device *gpu,
    const struct opengpu_native_job_copy *copy, const struct opengpu_joint_feedback_object *feedback,
    const struct joint_texture_capture *textures, u32 *segment)
{
    const struct opengpu_protected_tessellation_joint_geometry_source source = {
        .job = s->job, .frame = s->frame, .sequences = s->sequences, .states = s->states, .draws = s->draws,
        .sequences_bytes = s->sequences_bytes, .states_bytes = s->states_bytes, .draws_bytes = s->draws_bytes,
        .draw_plans = s->draw_plans, .invocations = s->invocations, .ranges = s->ranges,
        .plans = s->plans, .state_plans = s->state_plans, .resources = s->resources,
        .draw_count = s->draw_count, .draw_plan_count = s->draw_plan_count,
        .invocation_count = s->invocation_count, .range_count = s->range_count,
        .plan_count = s->plan_count, .state_plan_count = s->state_plan_count,
        .resource_count = s->resource_count, .context = s->context, .pass = s->pass, .generation = s->generation,
        .geometry_plans = geometry_plans, .geometry_plan_count = s->range_count, .profile = *profile,
        .ordered_dither = gpu->hw.native_sample_transport &&
            opengpu_native_sample_ordered_dither(&gpu->hw.native_sources),
        .alpha_to_coverage = gpu->hw.native_sample_transport &&
            opengpu_native_sample_alpha_to_coverage(&gpu->hw.native_sources),
        .feedback = feedback ? &feedback->source : NULL,
        .textures = textures ? &textures->source : NULL,
    };

    return opengpu_protected_tessellation_joint_geometry_build(owner, &source, copy, segment);
}

static int native_joint_ioctl(struct drm_device *drm, void *data, struct drm_file *file, bool geometry)
{
    struct drm_opengpu_submit_tessellation_joint_geometry *geometry_args = data;
    struct drm_opengpu_submit_tessellation_joint *args, captured;
    struct opengpu_protected_tessellation_joint_profile profile = {0};
    struct opengpu_protected_tessellation_joint_geometry_profile geometry_profile;
    struct opengpu_protected_tessellation_joint_source source;
    struct native_sources sources = {.file = file};
    const struct opengpu_native_job_copy copy = {native_copy, native_resolve, &sources};
    void *records[JOINT_RECORD_COUNT] = {0};
    struct opengpu_sched_dep *deps = NULL;
    struct drm_syncobj *out_sync = NULL;
    struct opengpu_sched_job *job = NULL;
    struct opengpu_joint_feedback_object *feedback = NULL;
    struct joint_texture_capture *textures = NULL;
    struct native_draw_job *joint;
    struct opengpu_device *gpu;
    struct opengpu_file *render_file;
    struct opengpu_render_context *context;
    struct drm_exec exec;
    const u32 stage_refs = OPENGPU_NATIVE_UNIFORM_BLOCKS + 2;
    u64 max_refs, seqno = 0;
    u32 i, feedback_id = 0, feedback_flags = 0;
    int ret;

    if (!drm || !file || !data)
        return -EINVAL;
    gpu = dev_get_drvdata(drm->dev);
    ret = geometry ? opengpu_hw_protected_tessellation_joint_geometry_profile(gpu, &geometry_profile) :
        opengpu_hw_protected_tessellation_joint_profile(gpu, &profile);
    if (ret)
        return ret;
    render_file = file->driver_priv;
    if (!render_file)
        return -EINVAL;
    args = geometry ? &geometry_args->joint : data;
    captured = *args;
    ret = native_submission_flags(gpu, captured.flags);
    if (ret)
        return ret;
    if (geometry && captured.version == OPENGPU_TESS_JOINT_GEOMETRY_TEXTURE_VERSION) {
        if (!geometry_profile.checked_textures)
            return -EOPNOTSUPP;
        if (!captured.range_count)
            return -EINVAL;
        u64 texture_list = (u64)geometry_args->feedback_id | ((u64)geometry_args->feedback_flags << 32);
        ret = joint_capture_textures(texture_list, false, gpu->hw.native_interleaved_multisample, &textures);
        if (ret)
            return ret;
        if ((textures->uses_astc && !gpu->hw.native_compressed_texture_formats) ||
            (textures->uses_packed_stencil && !gpu->hw.native_packed_stencil)) {
            kvfree(textures);
            return -EOPNOTSUPP;
        }
        captured.version = OPENGPU_TESSELLATION_JOINT_SUBMIT_VERSION;
    } else if (geometry && captured.version == OPENGPU_TESS_JOINT_GEOMETRY_FEEDBACK_VERSION) {
        if (!geometry_profile.transform_feedback)
            return -EOPNOTSUPP;
        feedback_id = geometry_args->feedback_id;
        feedback_flags = geometry_args->feedback_flags;
        if (!feedback_id || !captured.range_count ||
            (feedback_flags & ~OPENGPU_TESS_JOINT_GEOMETRY_FEEDBACK_DISCARD))
            return -EINVAL;
        captured.version = OPENGPU_TESSELLATION_JOINT_SUBMIT_VERSION;
    } else if (geometry && (geometry_args->feedback_id || geometry_args->feedback_flags)) {
        return -EINVAL;
    }
    max_refs = (u64)captured.draw_count * (2 * stage_refs + OPENGPU_NATIVE_VERTEX_BINDINGS + 3) +
        (u64)captured.range_count * (geometry ? 3 : 2) * stage_refs + (u64)captured.state_count * stage_refs +
        captured.resource_count + (feedback_id ? OPENGPU_TF_BINDINGS : 0) + (textures ? textures->count : 0);
    if (max_refs > (u32)-1 || max_refs > (size_t)-1 / sizeof(*sources.refs) ||
        max_refs > (size_t)-1 / sizeof(*deps)) {
        ret = -ERANGE;
        goto out;
    }
    ret = joint_capture_request(&captured, geometry, geometry ? geometry_args->geometry_plans : 0, records, &source);
    if (ret)
        goto out;
    source.profile = profile;
    sources.capacity = (u32)max_refs;
    sources.refs = kvzalloc((size_t)max_refs * sizeof(*sources.refs), GFP_KERNEL);
    deps = kvzalloc((size_t)max_refs * sizeof(*deps), GFP_KERNEL);
    if (!sources.refs || !deps) {
        ret = -ENOMEM;
        goto out;
    }
    if (captured.in_syncobj) {
        struct dma_fence *input = NULL;

        ret = drm_syncobj_find_fence(file, captured.in_syncobj, 0, 0, &input);
        if (ret)
            goto out;
        ret = opengpu_hw_fence_wait(gpu, input, OPENGPU_DRAW_WAIT_MS + 100, true);
        dma_fence_put(input);
        if (ret)
            goto out;
    }

    mutex_lock(&render_file->lock);
    context = opengpu_context_lookup(render_file, captured.context_id);
    if (!context || !context->vm.enabled) {
        ret = -EINVAL;
        goto out_file;
    }
    if (feedback_id) {
        ret = native_active_feedback(gpu, context, feedback_id, &feedback);
        if (ret)
            goto out_file;
    }
    ret = joint_collect_sources(&sources, &source, records[JOINT_GEOMETRY_PLANS]);
    if (!ret)
        ret = joint_retain_textures(&sources, textures);
    if (!ret && feedback)
        ret = native_retain_feedback(&sources, feedback);
    if (ret)
        goto out_file;
    if (captured.out_syncobj) {
        out_sync = drm_syncobj_find(file, captured.out_syncobj);
        if (!out_sync) {
            ret = -ENOENT;
            goto out_file;
        }
    }
    for (i = 0; i < sources.count; i++)
        deps[i] = (struct opengpu_sched_dep) {
            sources.refs[i].object,
            sources.refs[i].writable ? DMA_RESV_USAGE_READ : DMA_RESV_USAGE_WRITE,
            sources.refs[i].writable ? DMA_RESV_USAGE_WRITE : DMA_RESV_USAGE_READ,
        };
    drm_exec_init(&exec, DRM_EXEC_INTERRUPTIBLE_WAIT | DRM_EXEC_IGNORE_DUPLICATES, 0);
    drm_exec_until_all_locked(&exec) {
        for (i = 0, ret = 0; !ret && i < sources.count; i++)
            ret = drm_exec_prepare_obj(&exec, sources.refs[i].object, 1);
        drm_exec_retry_on_contention(&exec);
        if (ret)
            goto out_exec;
    }
    for (i = 0; i < sources.count; i++) {
        struct dma_resv_iter cursor;
        struct dma_fence *producer;

        dma_resv_for_each_fence(&cursor, sources.refs[i].object->resv, deps[i].wait_usage, producer) {
            /* BEGIN discards the last capture. Reuse its drained targets
             * only when the graph has no other access to that GEM. Other
             * producer failures still invalidate a view. */
            if (feedback && !sources.refs[i].handle && producer == feedback->discard_fence)
                continue;
            ret = opengpu_hw_fence_wait(gpu, producer, OPENGPU_DRAW_WAIT_MS + 100, true);
            if (ret)
                goto out_exec;
        }
    }
    sources.producers_complete = true;
    joint = kzalloc(sizeof(*joint), GFP_KERNEL);
    if (!joint) {
        ret = -ENOMEM;
        goto out_exec;
    }
    job = &joint->job;
    if (geometry) {
        job->joint_geometry_report = &joint->report.geometry;
        job->joint_report_kind = OPENGPU_TESSELLATION_JOINT_REPORT_GNZ3;
    } else {
        job->joint_report = &joint->report.tessellation;
        job->joint_report_kind = OPENGPU_TESSELLATION_JOINT_REPORT_GNZ2;
    }
    if (feedback)
        native_draw_feedback(joint, feedback, feedback_flags & OPENGPU_TESS_JOINT_GEOMETRY_FEEDBACK_DISCARD);
    job->gpu = gpu;
    job->context = context;
    job->vm = &context->vm;
    job->type = OPENGPU_SCHED_PROTECTED_TESSELLATION;
    ret = native_create_owner(job, captured.flags);
    if (ret)
        goto out_exec;
    ret = geometry ? joint_build_geometry(job->native_owner, &source, records[JOINT_GEOMETRY_PLANS],
                       &geometry_profile, gpu, &copy, feedback, textures, &job->native_job_segment) :
        opengpu_protected_tessellation_joint_build(job->native_owner, &source, &copy, &job->native_job_segment);
    if (!ret)
        ret = opengpu_admission_native_lock(gpu);
    if (!ret) {
        ret = geometry ? opengpu_protected_tessellation_joint_geometry_prepare(job->native_owner,
                           job->native_job_segment) :
            opengpu_protected_tessellation_joint_prepare(job->native_owner, job->native_job_segment);
        if (!ret)
            ret = opengpu_private_snapshot_publish(job->native_owner);
        if (!ret)
            ret = opengpu_sched_job_submit_locked(render_file, file, context, job, 0, out_sync,
                deps, sources.count, &seqno);
        opengpu_admission_unlock(gpu);
    }
    if (!ret) {
        job = NULL;
        args->fence_seqno = seqno;
        if (feedback)
            native_feedback_set_fence(feedback, context->last_fence);
    }
out_exec:
    if (job) {
        int revoke = job->native_owner ? opengpu_private_snapshot_retire(job->native_owner) : 0;

        if (revoke) {
            native_quarantine_sources(job, &sources);
            ret = revoke;
            dev_err(gpu->dev, "retaining joint tessellation originals after revocation failure: %d\n", revoke);
        } else {
            kfree(job);
        }
    }
    drm_exec_fini(&exec);
out_file:
    if (out_sync)
        drm_syncobj_put(out_sync);
    mutex_unlock(&render_file->lock);
out:
    for (i = 0; i < sources.count; i++)
        drm_gem_object_put(sources.refs[i].object);
    kvfree(textures);
    kvfree(deps);
    kvfree(sources.refs);
    for (i = 0; i < JOINT_RECORD_COUNT; i++)
        kvfree(records[i]);
    return ret;
}

int opengpu_protected_tessellation_joint_ioctl(struct drm_device *drm, void *data, struct drm_file *file)
{
    return native_joint_ioctl(drm, data, file, false);
}

int opengpu_protected_tessellation_joint_geometry_ioctl(struct drm_device *drm, void *data, struct drm_file *file)
{
    return native_joint_ioctl(drm, data, file, true);
}
