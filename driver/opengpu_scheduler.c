// SPDX-License-Identifier: GPL-2.0
/* Shared scheduling, dependency publication and job retirement for every opcode. */
#include <linux/slab.h>
#include "opengpu_scheduler.h"
#include "opengpu_private_snapshot.h"
#include "opengpu_admission.h"

static struct opengpu_sched_job *
opengpu_sched_job_from_base(struct drm_sched_job *base)
{
    return container_of(base, struct opengpu_sched_job, base);
}

static struct dma_fence *opengpu_sched_run_job(struct drm_sched_job *base)
{
    struct opengpu_sched_job *job = opengpu_sched_job_from_base(base);
    struct drm_gpu_scheduler *sched = &job->gpu->compute.scheduler;
    struct dma_fence *fence;
    unsigned long remaining;

    if (!job->joint_feedback)
        return opengpu_job_run(job);
    /* A feedback draw contains several bounded hardware commands. Their
     * individual watchdogs and fence waits stay active while this scheduler
     * credit covers the draw and both checkpoint acknowledgements. */
    remaining = drm_sched_suspend_timeout(sched);
    fence = opengpu_job_run(job);
    drm_sched_resume_timeout(sched, remaining);
    return fence;
}

static enum drm_gpu_sched_stat
opengpu_sched_timedout_job(struct drm_sched_job *base)
{
    struct opengpu_sched_job *job = opengpu_sched_job_from_base(base);

    dev_err(job->gpu->dev, "render scheduler timeout\n");
    opengpu_hw_abort(job->gpu, -ETIMEDOUT);
    return DRM_GPU_SCHED_STAT_RESET;
}

static void opengpu_sched_free_job(struct drm_sched_job *base)
{
    struct opengpu_sched_job *job = opengpu_sched_job_from_base(base);
    bool revoke_failed = false;
    u32 i;

    if (job->native_owner) {
        int ret = opengpu_private_snapshot_retire(job->native_owner);
        if (ret) {
            WRITE_ONCE(job->gpu->hw.wedged, true);
            drm_sched_job_cleanup(base);
            dev_err(job->gpu->dev, "retaining native job and original GEMs after owner revocation failure: %d\n", ret);
            return;
        }
        job->native_owner = NULL;
    }
    /* Revoke run-time private windows while the ordered free-job worker is
     * still ahead of the next run-job worker, so no live job can still be
     * translating through a VA the next job is about to reuse. */
    for (i = 0; i < job->temporary_mapping_count; i++) {
        int ret = opengpu_mmu_vm_unmap(job->gpu, &job->context->vm,
                                       job->temporary_mappings[i].va,
                                       job->temporary_mappings[i].size);

        /* A temporary backing is about to be freed. If revocation failed,
         * prevent subsequent jobs from using a stale translation. */
        if (ret) {
            WRITE_ONCE(job->gpu->hw.wedged, true);
            dev_err(job->gpu->dev, "temporary VM unmap failed: %d\n", ret);
            revoke_failed = true;
        }
    }
    drm_sched_job_cleanup(base);
    /* A failed idle wait or shootdown can leave the device able to reach a
     * temporary backing. Keep the job, context and every dependency pinned
     * after wedging rather than freeing memory behind a live translation. */
    if (revoke_failed) {
        dev_err(job->gpu->dev, "retaining job backing after failed VM revocation\n");
        return;
    }
    for (i = 0; i < job->object_count; i++)
        drm_gem_object_put(job->objects[i]);
    kfree(job->objects);
    if (job->type == OPENGPU_SCHED_TESSELLATION)
        opengpu_tessellation_job_release(job);
    opengpu_buffer_free(job->gpu, &job->depth);
    opengpu_buffer_free(job->gpu, &job->vertex_shader);
    opengpu_buffer_free(job->gpu, &job->shader);
    opengpu_buffer_free(job->gpu, &job->texture_records);
    opengpu_buffer_free(job->gpu, &job->storage_records);
    opengpu_buffer_free(job->gpu, &job->image_records);
    opengpu_buffer_free(job->gpu, &job->counter_records);
    opengpu_buffer_free(job->gpu, &job->uniform_snapshot);
    opengpu_buffer_free(job->gpu, &job->indirect_snapshot);
    opengpu_buffer_free(job->gpu, &job->render_desc);
    opengpu_buffer_free(job->gpu, &job->commands);
    opengpu_context_put(job->context);
    opengpu_admission_job_retired(job);
    kfree(job);
}

/* Initialize, populate, arm and push one scheduler job: register the optional
 * input sync object and every reservation dependency, take a job reference for
 * each dependency object, then publish the completion fence to the context,
 * each dependency reservation and the optional output sync object.  On any
 * failure after job initialization the scheduler job is torn down in place, so
 * callers only free their own staging; on success the scheduler owns the job. */
int opengpu_sched_job_submit_locked(
    struct opengpu_file *render_file, struct drm_file *file,
    struct opengpu_render_context *context, struct opengpu_sched_job *job,
    u32 in_syncobj, struct drm_syncobj *out_sync,
    const struct opengpu_sched_dep *deps, u32 dep_count, u64 *fence_seqno)
{
    struct dma_fence *fence;
    u32 i;
    int ret;

    /* The resource set belongs to the job until its completion retires. */
    if (dep_count) {
        job->objects = kcalloc(dep_count, sizeof(*job->objects), GFP_KERNEL);
        if (!job->objects)
            return -ENOMEM;
    }
    ret = drm_sched_job_init(&job->base, &context->entity, 1, render_file,
                             file->client_id);
    if (ret) {
        kfree(job->objects);
        job->objects = NULL;
        return ret;
    }
    job->context = context;
    ret = opengpu_admission_job_prepare(job);
    if (!ret && in_syncobj)
        ret = drm_sched_job_add_syncobj_dependency(&job->base, file,
                                                    in_syncobj, 0);
    for (i = 0; !ret && i < dep_count; i++)
        ret = drm_sched_job_add_resv_dependencies(&job->base,
                                                   deps[i].object->resv,
                                                   deps[i].wait_usage);
    if (ret) {
        opengpu_admission_job_abort(job);
        drm_sched_job_cleanup(&job->base);
        kfree(job->objects);
        job->objects = NULL;
        return ret;
    }

    /* Every successfully armed job retains its context through free_job,
     * including scheduler-cancelled jobs that wait on external dependencies. */
    opengpu_context_get(context);
    for (i = 0; i < dep_count; i++) {
        drm_gem_object_get(deps[i].object);
        job->objects[job->object_count++] = deps[i].object;
    }
    drm_sched_job_arm(&job->base);
    opengpu_admission_job_armed(job);
    fence = dma_fence_get(&job->base.s_fence->finished);
    if (fence_seqno)
        *fence_seqno = fence->seqno;
    dma_fence_put(context->last_fence);
    context->last_fence = dma_fence_get(fence);
    for (i = 0; i < dep_count; i++)
        dma_resv_add_fence(deps[i].object->resv, fence,
                           deps[i].signal_usage);
    if (out_sync)
        drm_syncobj_replace_fence(out_sync, fence);
    drm_sched_entity_push_job(&job->base);
    dma_fence_put(fence);
    return 0;
}

int opengpu_sched_job_submit(
    struct opengpu_file *render_file, struct drm_file *file,
    struct opengpu_render_context *context, struct opengpu_sched_job *job,
    u32 in_syncobj, struct drm_syncobj *out_sync,
    const struct opengpu_sched_dep *deps, u32 dep_count, u64 *fence_seqno)
{
    int ret;
    mutex_lock(&job->gpu->compute.admission_lock);
    ret=opengpu_sched_job_submit_locked(render_file,file,context,job,
        in_syncobj,out_sync,deps,dep_count,fence_seqno);
    mutex_unlock(&job->gpu->compute.admission_lock);
    return ret;
}

static const struct drm_sched_backend_ops opengpu_sched_ops = {
    .run_job = opengpu_sched_run_job,
    .timedout_job = opengpu_sched_timedout_job,
    .free_job = opengpu_sched_free_job,
};

int opengpu_sched_init(struct opengpu_device *gpu)
{
    const struct drm_sched_init_args sched_args = {
        .ops = &opengpu_sched_ops,
        .num_rqs = DRM_SCHED_PRIORITY_COUNT,
        .credit_limit = 1,
        .hang_limit = 0,
        .timeout = msecs_to_jiffies(OPENGPU_DRAW_WAIT_MS + 250),
        .name = "opengpu-render",
        .dev = gpu->dev,
    };
    int ret;
    opengpu_admission_init(gpu);
    ret=drm_sched_init(&gpu->compute.scheduler, &sched_args);
    if(ret)opengpu_admission_fini(gpu);
    return ret;
}

void opengpu_sched_fini(struct opengpu_device *gpu)
{
    drm_sched_fini(&gpu->compute.scheduler);
    opengpu_admission_fini(gpu);
}
