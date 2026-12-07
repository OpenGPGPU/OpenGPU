// SPDX-License-Identifier: GPL-2.0
#include <linux/dma-mapping.h>
#include <linux/slab.h>
#include "opengpu_scheduler.h"
#include "opengpu_visibility_query_abi.h"

struct opengpu_visibility_query {
    u64 value;
    u32 target;
    int error;
    bool available;
};

/* Hardware allows a single scope per render context. Completed values live
 * in the objects, allowing every scope to share one private result page. */
struct opengpu_visibility_queries {
    struct idr objects;
    struct opengpu_visibility_query *active;
    struct opengpu_buffer page;
    struct opengpu_snapshot_lease lease;
    dma_addr_t address;
    u32 cookie;
};

static int visibility_query_page(struct opengpu_render_context *context)
{
    struct opengpu_visibility_queries *queries = context->visibility_queries;
    struct opengpu_device *gpu = context->gpu;
    int ret;

    if (queries->lease.mapped)
        return 0;
    if (!queries->page.cpu) {
        ret = opengpu_buffer_alloc(gpu, &queries->page, OPENGPU_MMU_PAGE_SIZE);
        if (ret)
            return ret;
    }
    if (!queries->lease.active) {
        mutex_lock(&gpu->hw.submit_lock);
        ret = opengpu_mmu_feedback_acquire_locked(gpu, &queries->lease, &context->vm,
                                                 queries->page.dma);
        mutex_unlock(&gpu->hw.submit_lock);
        if (ret)
            return ret;
    }
    return opengpu_mmu_vm_map_feedback_anywhere(gpu, &context->vm, queries->page.dma,
                                               &queries->address);
}

static int visibility_query_record(const struct opengpu_render_context *context,
    const struct opengpu_visibility_query *query, u32 root, u64 *value)
{
    const struct opengpu_visibility_queries *queries = context->visibility_queries;
    const __le32 *record = queries->page.cpu;
    const bool counted = query->target == OPENGPU_VISIBILITY_QUERY_SAMPLES_PASSED;
    const u32 magic = counted ? OPENGPU_QUERY_COUNTED_RECORD_MAGIC : OPENGPU_QUERY_RECORD_MAGIC;
    const unsigned root_word = counted ? OPENGPU_QUERY_COUNTED_ROOT_WORD : OPENGPU_QUERY_ROOT_WORD;
    const u32 flags = OPENGPU_QUERY_RECORD_AVAILABLE |
        (query->target == OPENGPU_VISIBILITY_QUERY_CONSERVATIVE_PREDICATE
            ? OPENGPU_QUERY_RECORD_CONSERVATIVE : 0);
    u64 result;

    dma_rmb();
    if (le32_to_cpu(record[OPENGPU_QUERY_MAGIC_WORD]) != magic ||
        le32_to_cpu(record[OPENGPU_QUERY_BYTES_WORD]) != OPENGPU_QUERY_RECORD_BYTES ||
        le32_to_cpu(record[OPENGPU_QUERY_CONTEXT_WORD]) != context->id ||
        le32_to_cpu(record[OPENGPU_QUERY_COOKIE_WORD]) != queries->cookie ||
        le32_to_cpu(record[OPENGPU_QUERY_FLAGS_WORD]) != flags ||
        le32_to_cpu(record[root_word]) != root)
        return -EIO;
    for (unsigned i = root_word + 1; i < OPENGPU_QUERY_RECORD_WORDS; i++)
        if (record[i])
            return -EIO;
    result = le32_to_cpu(record[OPENGPU_QUERY_VALUE_WORD]);
    if (counted)
        result |= (u64)le32_to_cpu(record[OPENGPU_QUERY_COUNTED_COUNT_HI_WORD]) << 32;
    else if (result > 1)
        return -EIO;
    *value = result;
    return 0;
}

static int visibility_query_submit_locked(struct opengpu_render_context *context,
    const struct opengpu_visibility_query *query, u32 opcode, bool *submitted, u32 *root)
{
    const struct opengpu_visibility_queries *queries = context->visibility_queries;
    struct opengpu_device *gpu = context->gpu;
    const struct opengpu_visibility_command command = {
        .address = queries->address,
        .context = context->id,
        .cookie = queries->cookie,
        .target = query->target,
    };
    int ret;

    *submitted = false;
    ret = opengpu_mmu_verify_feedback_locked(gpu, &context->vm, queries->address,
                                             queries->page.dma);
    if (ret)
        return ret;
    return opengpu_hw_visibility_query_locked(gpu, &context->vm, &command, opcode,
                                              submitted, root);
}

/* A matching end releases the slot even if its publication fails. In that
 * case confirm absence with a second end, which also waits out a reset. A
 * mismatch for our kernel-owned identity means the old scope was cancelled. */
static int visibility_query_finish_locked(struct opengpu_render_context *context, u64 *value)
{
    struct opengpu_visibility_queries *queries = context->visibility_queries;
    struct opengpu_visibility_query *query = queries->active;
    bool submitted;
    u32 root;
    int ret, retry;

    ret = visibility_query_submit_locked(context, query, OPENGPU_QUERY_OP_END, &submitted, &root);
    if (!ret) {
        queries->active = NULL;
        return value ? visibility_query_record(context, query, root, value) : 0;
    }
    if (!submitted)
        return ret;
    if (ret == -EINVAL) {
        queries->active = NULL;
        return -ECANCELED;
    }
    retry = visibility_query_submit_locked(context, query, OPENGPU_QUERY_OP_END, &submitted, &root);
    if (!retry || (submitted && retry == -EINVAL))
        queries->active = NULL;
    return ret;
}

static int visibility_query_begin(struct opengpu_render_context *context,
    struct opengpu_visibility_query *query)
{
    struct opengpu_visibility_queries *queries = context->visibility_queries;
    struct opengpu_device *gpu = context->gpu;
    bool submitted;
    u32 root;
    int ret;

    mutex_lock(&gpu->hw.submit_lock);
    if (queries->active && queries->active->error)
        visibility_query_finish_locked(context, NULL);
    ret = queries->active ? -EBUSY : 0;
    mutex_unlock(&gpu->hw.submit_lock);
    if (ret)
        return ret;
    ret = visibility_query_page(context);
    if (ret)
        return ret;

    mutex_lock(&gpu->hw.submit_lock);
    if (!++queries->cookie)
        ++queries->cookie;
    ret = visibility_query_submit_locked(context, query, OPENGPU_QUERY_OP_BEGIN, &submitted, &root);
    if (!ret) {
        query->available = false;
        query->error = 0;
        queries->active = query;
    } else if (submitted && ret != -ENOSPC && ret != -EINVAL && ret != -EBUSY) {
        /* An ambiguous begin can still acquire a hardware slot. */
        query->available = false;
        query->error = ret;
        queries->active = query;
        visibility_query_finish_locked(context, NULL);
    }
    mutex_unlock(&gpu->hw.submit_lock);
    return ret;
}

static int visibility_query_create(struct opengpu_render_context *context,
    struct drm_opengpu_visibility_query *args)
{
    struct opengpu_visibility_queries *queries = context->visibility_queries;
    struct opengpu_visibility_query *query;
    int id;

    if (args->query_id || args->target < OPENGPU_VISIBILITY_QUERY_PREDICATE ||
        args->target > OPENGPU_VISIBILITY_QUERY_SAMPLES_PASSED)
        return -EINVAL;
    if (args->target == OPENGPU_VISIBILITY_QUERY_SAMPLES_PASSED &&
        !(context->gpu->hw.native_visibility_features & OPENGPU_QUERY_COUNTED))
        return -EOPNOTSUPP;
    if (!queries) {
        queries = kzalloc(sizeof(*queries), GFP_KERNEL);
        if (!queries)
            return -ENOMEM;
        idr_init(&queries->objects);
        context->visibility_queries = queries;
    }
    query = kzalloc(sizeof(*query), GFP_KERNEL);
    if (!query)
        return -ENOMEM;
    query->target = args->target;
    id = idr_alloc(&queries->objects, query, 1, 0, GFP_KERNEL);
    if (id < 0) {
        kfree(query);
        return id;
    }
    args->query_id = id;
    return 0;
}

static int visibility_query_operate(struct opengpu_file *render_file,
    struct opengpu_render_context *context, struct drm_opengpu_visibility_query *args)
{
    struct opengpu_visibility_queries *queries = context->visibility_queries;
    struct opengpu_visibility_query *query;
    int ret, draw_error;

    if (args->operation == OPENGPU_VISIBILITY_QUERY_CREATE)
        return visibility_query_create(context, args);
    if (args->target || !args->query_id || args->query_id > INT_MAX)
        return -EINVAL;
    query = queries ? idr_find(&queries->objects, args->query_id) : NULL;
    if (!query)
        return -ENOENT;

    switch (args->operation) {
    case OPENGPU_VISIBILITY_QUERY_BEGIN:
        ret = opengpu_context_quiesce(render_file, context);
        return ret ?: visibility_query_begin(context, query);
    case OPENGPU_VISIBILITY_QUERY_END:
        if (queries->active != query)
            return -EINVAL;
        draw_error = opengpu_context_quiesce(render_file, context);
        if (draw_error && context->last_fence)
            return draw_error;
        if (!query->error)
            query->error = draw_error;
        mutex_lock(&context->gpu->hw.submit_lock);
        ret = visibility_query_finish_locked(context, query->error ? NULL : &query->value);
        mutex_unlock(&context->gpu->hw.submit_lock);
        if (!query->error)
            query->error = ret;
        query->available = !query->error;
        return query->error;
    case OPENGPU_VISIBILITY_QUERY_RESULT:
        if (query->error)
            return query->error;
        args->available = query->available;
        if (query->available)
            args->result = query->value;
        return 0;
    case OPENGPU_VISIBILITY_QUERY_DESTROY:
        if (queries->active == query) {
            ret = opengpu_context_quiesce(render_file, context);
            if (ret && context->last_fence)
                return ret;
            mutex_lock(&context->gpu->hw.submit_lock);
            ret = visibility_query_finish_locked(context, NULL);
            mutex_unlock(&context->gpu->hw.submit_lock);
            if (queries->active)
                return ret;
        }
        idr_remove(&queries->objects, args->query_id);
        kfree(query);
        return 0;
    default:
        return -EINVAL;
    }
}

int opengpu_visibility_query_ioctl(struct drm_device *drm, void *data, struct drm_file *file)
{
    struct drm_opengpu_visibility_query *args = data;
    struct opengpu_file *render_file = file->driver_priv;
    struct opengpu_render_context *context;
    int ret;

    if (!render_file->gpu->hw.native_visibility_features || !render_file->gpu->mmu.enabled)
        return -EOPNOTSUPP;
    if (args->version != OPENGPU_VISIBILITY_QUERY_VERSION || args->available || args->result ||
        args->operation < OPENGPU_VISIBILITY_QUERY_CREATE || args->operation > OPENGPU_VISIBILITY_QUERY_DESTROY)
        return -EINVAL;
    mutex_lock(&render_file->lock);
    context = opengpu_context_lookup(render_file, args->context_id);
    if (!context)
        ret = -ENOENT;
    else if (!context->vm.enabled || !context->vm.asid)
        ret = -EOPNOTSUPP;
    else
        ret = visibility_query_operate(render_file, context, args);
    mutex_unlock(&render_file->lock);
    return ret;
}

int opengpu_visibility_context_release(struct opengpu_render_context *context)
{
    struct opengpu_visibility_queries *queries = context->visibility_queries;
    struct opengpu_visibility_query *query;
    struct opengpu_device *gpu = context->gpu;
    int id, ret = 0;

    if (!queries)
        return 0;
    if (queries->active) {
        mutex_lock(&gpu->hw.submit_lock);
        ret = visibility_query_finish_locked(context, NULL);
        mutex_unlock(&gpu->hw.submit_lock);
        if (queries->active)
            return ret;
    }
    if (queries->lease.mapped) {
        ret = opengpu_mmu_snapshot_unmap(gpu, &queries->lease);
        if (ret)
            return ret;
    }
    if (queries->lease.active) {
        mutex_lock(&gpu->hw.submit_lock);
        ret = opengpu_mmu_snapshot_release_locked(gpu, &queries->lease);
        mutex_unlock(&gpu->hw.submit_lock);
        if (ret)
            return ret;
    }
    opengpu_buffer_free(gpu, &queries->page);
    idr_for_each_entry(&queries->objects, query, id)
        kfree(query);
    idr_destroy(&queries->objects);
    context->visibility_queries = NULL;
    kfree(queries);
    return 0;
}
