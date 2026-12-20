// SPDX-License-Identifier: GPL-2.0
/* Unexported kernel copies for protected native descriptor publication. */
#include <linux/err.h>
#include <linux/overflow.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/vmalloc.h>
#include "opengpu_scheduler.h"
#include "opengpu_private_snapshot.h"
#include "opengpu_uniform_abi.h"
#include "opengpu_geometry_uniform_abi.h"
#include "opengpu_native_binned_abi.h"
#include "opengpu_native_preflight_abi.h"
#include "opengpu_native_layered_abi.h"
#include "opengpu_protected_feedback.h"
#include "opengpu_protected_tessellation_joint_abi.h"
#include "opengpu_protected_tessellation_joint_geometry_abi.h"

enum snapshot_phase { SNAPSHOT_BUILD, SNAPSHOT_PREPARED, SNAPSHOT_PUBLISHED,
                      SNAPSHOT_FAILED };

struct snapshot_segment {
    struct snapshot_segment *next;
    struct opengpu_buffer backing;
    void *staging;
    size_t allocation_bytes;
    struct opengpu_snapshot_lease lease;
    dma_addr_t va;
    size_t bytes;
    u32 id;
    bool mapped, executable, feedback;
};

struct snapshot_relocation {
    struct snapshot_relocation *next;
    struct snapshot_segment *source, *target;
    struct snapshot_resource *resource;
    size_t offset;
    u64 addend;
    enum opengpu_private_snapshot_relocation kind;
};

struct snapshot_resource_map {
    struct snapshot_resource_map *next;
    size_t offset, bytes;
    dma_addr_t physical;
    bool writable, mapped;
};

struct snapshot_resource {
    struct snapshot_resource *next;
    struct opengpu_vm_reservation reservation;
    struct snapshot_resource_map *maps;
    size_t bytes;
    u32 id;
};

enum snapshot_feedback_phase {
    SNAPSHOT_FEEDBACK_ABSENT,
    SNAPSHOT_FEEDBACK_RUNNING,
    SNAPSHOT_FEEDBACK_PAUSED,
    SNAPSHOT_FEEDBACK_UNCERTAIN,
};

struct snapshot_feedback {
    struct snapshot_segment *segment;
    struct opengpu_private_feedback_capture capture;
    struct opengpu_feedback_checkpoint checkpoint;
    enum snapshot_feedback_phase phase;
};

struct opengpu_private_snapshot {
    struct opengpu_device *gpu;
    struct opengpu_render_context *context;
    struct snapshot_segment *segments, **tail;
    struct snapshot_relocation *relocations;
    struct snapshot_resource *resources;
    struct snapshot_feedback *feedback;
    enum snapshot_phase phase;
    bool uniform_bounds, vertex_bounds, texel_fetch_bounds;
    u32 count, resource_count;
    const struct snapshot_segment *joint_root;
    struct opengpu_private_snapshot_joint_request joint_request;
    const struct snapshot_segment *joint_geometry_root;
    const struct snapshot_segment *joint_geometry_mask_root;
    const struct snapshot_segment *joint_geometry_texture_root;
    struct opengpu_private_snapshot_joint_request joint_geometry_request;
};

static struct snapshot_resource *snapshot_resource_find(
    const struct opengpu_private_snapshot *owner, u32 id)
{
    struct snapshot_resource *resource;
    for (resource = owner->resources; resource && resource->id != id;
         resource = resource->next)
        ;
    return resource;
}

int opengpu_private_snapshot_resource(struct opengpu_private_snapshot *owner,
    size_t bytes, u32 *id)
{
    struct snapshot_resource *resource;
    if (!owner || owner->phase != SNAPSHOT_BUILD || !id || !bytes ||
        (bytes & (OPENGPU_MMU_PAGE_SIZE - 1u)) ||
        (u64)bytes > (1ULL << 32) - OPENGPU_MMU_PAGE_SIZE ||
        owner->resource_count == (u32)~0u)
        return -EINVAL;
    resource = kzalloc(sizeof(*resource), GFP_KERNEL);
    if (!resource)
        return -ENOMEM;
    resource->bytes = bytes;
    resource->id = owner->resource_count++;
    resource->next = owner->resources;
    owner->resources = resource;
    *id = resource->id;
    return 0;
}

int opengpu_private_snapshot_resource_map(struct opengpu_private_snapshot *owner,
    u32 id, size_t offset, u64 physical, size_t bytes, bool writable)
{
    struct snapshot_resource *resource;
    struct snapshot_resource_map *map, *other;
    if (!owner || owner->phase != SNAPSHOT_BUILD || !bytes ||
        ((offset | physical | bytes) & (OPENGPU_MMU_PAGE_SIZE - 1u)) ||
        (u64)bytes > (1ULL << 32) || physical > (1ULL << 32) - bytes)
        return -EINVAL;
    resource = snapshot_resource_find(owner, id);
    if (!resource || offset > resource->bytes || bytes > resource->bytes - offset)
        return -ERANGE;
    for (other = resource->maps; other; other = other->next)
        if (offset < other->offset + other->bytes && other->offset < offset + bytes)
            return -EINVAL;
    map = kzalloc(sizeof(*map), GFP_KERNEL);
    if (!map)
        return -ENOMEM;
    map->offset = offset; map->bytes = bytes; map->physical = physical;
    map->writable = writable;
    map->next = resource->maps;
    resource->maps = map;
    return 0;
}

static struct snapshot_segment *snapshot_segment_find(
    const struct opengpu_private_snapshot *owner, u32 id)
{
    struct snapshot_segment *segment;
    for (segment = owner->segments; segment && segment->id != id;
         segment = segment->next)
        ;
    return segment;
}

static void snapshot_put32(unsigned char *p, u32 value)
{
    p[0] = value; p[1] = value >> 8; p[2] = value >> 16; p[3] = value >> 24;
}

static int snapshot_apply_relocation(const struct snapshot_relocation *relocation)
{
    u64 value = (relocation->resource ? (u64)relocation->resource->reservation.va :
                 (u64)relocation->target->va) + relocation->addend;
    unsigned char *p = (unsigned char *)relocation->source->backing.cpu + relocation->offset;
    if (value > (1ULL << 32) ||
        (value == (1ULL << 32) && relocation->kind == OPENGPU_PRIVATE_SNAPSHOT_VA32))
        return -ERANGE;
    snapshot_put32(p, (u32)value);
    if (relocation->kind == OPENGPU_PRIVATE_SNAPSHOT_LIMIT33)
        snapshot_put32(p + 4u, (u32)(value >> 32));
    return 0;
}

struct opengpu_private_snapshot *opengpu_private_snapshot_create(
    struct opengpu_device *gpu, struct opengpu_render_context *context)
{
    struct opengpu_private_snapshot *owner;
    if (!gpu || !context || context->gpu != gpu || !context->vm.enabled ||
        !context->vm.asid)
        return ERR_PTR(-EINVAL);
    owner = kzalloc(sizeof(*owner), GFP_KERNEL);
    if (!owner)
        return ERR_PTR(-ENOMEM);
    owner->gpu = gpu;
    owner->context = context;
    owner->tail = &owner->segments;
    opengpu_context_get(context);
    return owner;
}

static bool snapshot_policy_mutable(const struct opengpu_private_snapshot *owner)
{
    return owner && owner->phase == SNAPSHOT_BUILD && !owner->segments &&
        !owner->resources && !owner->feedback;
}

int opengpu_private_snapshot_enable_uniform_bounds(struct opengpu_private_snapshot *owner)
{
    if (!snapshot_policy_mutable(owner))
        return -EINVAL;
    owner->uniform_bounds = true;
    return 0;
}

int opengpu_private_snapshot_enable_texel_fetch_bounds(struct opengpu_private_snapshot *owner)
{
    if (!snapshot_policy_mutable(owner))
        return -EINVAL;
    owner->texel_fetch_bounds = true;
    return 0;
}

bool opengpu_private_snapshot_texel_fetch_bounds(const struct opengpu_private_snapshot *owner)
{
    return owner && owner->texel_fetch_bounds;
}

int opengpu_private_snapshot_enable_vertex_bounds(struct opengpu_private_snapshot *owner)
{
    if (!snapshot_policy_mutable(owner))
        return -EINVAL;
    owner->vertex_bounds = true;
    return 0;
}

bool opengpu_private_snapshot_vertex_bounds(const struct opengpu_private_snapshot *owner)
{
    return owner && owner->vertex_bounds;
}

int opengpu_private_snapshot_bound_vertex_draw(struct opengpu_private_snapshot *owner,
    u32 id, size_t draw_offset)
{
    const size_t version = OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_INPUT_VERSION_WORD * 4u;
    struct snapshot_segment *segment;
    u32 layout;

    if (!opengpu_private_snapshot_vertex_bounds(owner) || owner->phase != SNAPSHOT_BUILD ||
        (draw_offset & 63u))
        return -EINVAL;
    segment = snapshot_segment_find(owner, id);
    if (!segment || !segment->staging || segment->executable || segment->feedback ||
        segment->bytes < OPENGPU_NATIVE_BINNED_DRAW_BYTES ||
        draw_offset > segment->bytes - OPENGPU_NATIVE_BINNED_DRAW_BYTES ||
        opengpu_private_snapshot_read32(owner, id, draw_offset + version, &layout) ||
        (layout != 1 && layout != 2))
        return -EINVAL;
    snapshot_put32((unsigned char *)segment->staging + draw_offset + version,
        layout | OPENGPU_NATIVE_PREFLIGHT_INPUT_BOUNDS_FLAG);
    return 0;
}

static u32 snapshot_uniform_flag(const struct opengpu_private_snapshot *owner, u32 active_mask)
{
    return owner->uniform_bounds && active_mask ? OPENGPU_UNIFORM_GRAPHICS_BLOCK_BOUNDS : 0;
}

/* The wire records are little endian. Only root words 0 and 2 opt in.
 * Defaults, binding tables and caller-supplied metadata keep their old ABI. */
void opengpu_private_snapshot_uniform_root(const struct opengpu_private_snapshot *owner,
    unsigned char *root, u32 active_mask)
{
    u32 flag = snapshot_uniform_flag(owner, active_mask);

    root[0] |= flag;
    root[8] |= flag;
}

int opengpu_private_snapshot_build_context(const struct opengpu_private_snapshot *owner,u32 context)
{
    return owner && owner->phase==SNAPSHOT_BUILD && owner->context &&
        owner->context->id==context?0:-EINVAL;
}

static int snapshot_append(struct opengpu_private_snapshot *owner,
    const void *stable_kernel_bytes, size_t bytes, u32 *id, bool executable)
{
    struct snapshot_segment *segment;
    size_t rounded;
    int ret;
    if (!owner || owner->phase != SNAPSHOT_BUILD || !stable_kernel_bytes ||
        !bytes || !id || owner->count == (u32)~0u || (executable && (bytes & 3u)))
        return -EINVAL;
    if (check_add_overflow(bytes, (size_t)OPENGPU_MMU_PAGE_SIZE - 1u, &rounded))
        return -ERANGE;
    rounded &= ~((size_t)OPENGPU_MMU_PAGE_SIZE - 1u);
    if ((u64)rounded > (1ULL << 32))
        return -ERANGE;
    segment = kzalloc(sizeof(*segment), GFP_KERNEL);
    if (!segment)
        return -ENOMEM;
    /* No GPU address exists while producer waits and CPU encoding continue.
     * prepare allocates/seals DMA pages before this trusted copy reaches them. */
    segment->staging=kvzalloc(rounded,GFP_KERNEL);
    if(!segment->staging){ret=-ENOMEM;goto fail;}
    memcpy(segment->staging,stable_kernel_bytes,bytes);
    segment->allocation_bytes=rounded;
    segment->bytes = bytes;
    segment->executable = executable;
    segment->id = owner->count++;
    *owner->tail = segment;
    owner->tail = &segment->next;
    *id = segment->id;
    return 0;
fail:
    kfree(segment);
    return ret;
}

int opengpu_private_snapshot_append(struct opengpu_private_snapshot *owner,
    const void *stable_kernel_bytes, size_t bytes, u32 *id)
{
    return snapshot_append(owner, stable_kernel_bytes, bytes, id, false);
}

int opengpu_private_snapshot_append_code(struct opengpu_private_snapshot *owner,
    const void *stable_kernel_bytes, size_t bytes, u32 *id)
{
    return snapshot_append(owner, stable_kernel_bytes, bytes, id, true);
}

int opengpu_private_snapshot_enable_feedback(struct opengpu_private_snapshot *owner,
    const struct opengpu_private_feedback_capture *capture)
{
    static const struct opengpu_transform_feedback_record empty_record;
    struct snapshot_feedback *feedback;
    u32 id;
    unsigned i;
    int ret;

    if (!owner || owner->phase != SNAPSHOT_BUILD || owner->feedback ||
        !capture || !capture->buffers || capture->buffers > OPENGPU_TF_BINDINGS)
        return -EINVAL;
    for (i = 0; i < capture->buffers; i++) {
        const struct snapshot_resource *resource =
            snapshot_resource_find(owner, capture->targets[i].resource);
        size_t offset = capture->targets[i].offset, bytes = capture->targets[i].bytes;

        if (!resource || offset > resource->bytes || bytes > resource->bytes - offset)
            return -ERANGE;
    }
    feedback = kzalloc(sizeof(*feedback), GFP_KERNEL);
    if (!feedback)
        return -ENOMEM;
    ret = snapshot_append(owner, &empty_record, sizeof(empty_record), &id, false);
    if (ret) {
        kfree(feedback);
        return ret;
    }
    feedback->segment = snapshot_segment_find(owner, id);
    feedback->segment->feedback = true;
    feedback->capture = *capture;
    owner->feedback = feedback;
    return 0;
}

int opengpu_private_snapshot_bind_feedback(struct opengpu_private_snapshot *owner,
    const struct opengpu_native_feedback_source *source)
{
    if (!source || !source->cookie || !source->program ||
        !opengpu_feedback_layout_valid(&source->layout))
        return -EINVAL;

    const struct opengpu_feedback_layout *layout = &source->layout;
    struct opengpu_private_feedback_capture capture = {
        .program = source->program, .cookie = source->cookie, .kind = layout->kind,
        .buffers = layout->buffers, .interleaved = layout->interleaved,
    };
    const u64 page_mask = ~((u64)OPENGPU_MMU_PAGE_SIZE - 1);

    memcpy(capture.components, layout->components, sizeof(capture.components));
    memcpy(capture.selectors, layout->selectors, sizeof(capture.selectors));
    for (unsigned i = 0; i < layout->buffers; i++) {
        const u64 base = layout->views[i].base, limit = layout->views[i].limit;
        const u64 physical = base & page_mask;
        const u64 mapped = ((limit + OPENGPU_MMU_PAGE_SIZE - 1) & page_mask) - physical;
        u32 resource;
        int ret;

        if (base == limit || mapped > (size_t)-1)
            return -ERANGE;
        ret = opengpu_private_snapshot_resource(owner, mapped, &resource);
        if (!ret)
            ret = opengpu_private_snapshot_resource_map(owner, resource, 0, physical, mapped, true);
        if (ret)
            return ret;
        capture.targets[i].resource = resource;
        capture.targets[i].offset = base - physical;
        capture.targets[i].bytes = limit - base;
    }
    return opengpu_private_snapshot_enable_feedback(owner, &capture);
}

static int snapshot_acquire(struct opengpu_private_snapshot *owner,
    struct snapshot_segment *segment)
{
    if (segment->feedback)
        return opengpu_mmu_feedback_acquire_locked(owner->gpu, &segment->lease,
            &owner->context->vm, segment->backing.dma);
    if (segment->executable)
        return opengpu_mmu_code_snapshot_acquire_locked(owner->gpu, &segment->lease,
            &owner->context->vm, segment->backing.dma, segment->backing.size);
    return opengpu_mmu_snapshot_acquire_locked(owner->gpu, &segment->lease,
        &owner->context->vm, segment->backing.dma, segment->backing.size);
}

int opengpu_private_snapshot_read32(const struct opengpu_private_snapshot *owner,
    u32 id, size_t offset, u32 *value)
{
    const struct snapshot_segment *segment;
    const unsigned char *p;
    if (!owner || !value || (offset & 3u))
        return -EINVAL;
    segment = snapshot_segment_find(owner, id);
    if (!segment || segment->feedback || segment->bytes < 4u || offset > segment->bytes - 4u)
        return -ERANGE;
    p = (const unsigned char *)(segment->staging ? segment->staging : segment->backing.cpu) + offset;
    *value = (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
    return 0;
}

static int snapshot_relocate(struct opengpu_private_snapshot *owner,
    u32 source_id, size_t offset, u32 target_id, u64 addend,
    enum opengpu_private_snapshot_relocation kind, bool external)
{
    struct snapshot_segment *source, *target;
    struct snapshot_resource *resource;
    struct snapshot_relocation *relocation, *other;
    size_t width;
    if (!owner || owner->phase != SNAPSHOT_BUILD || (offset & 3u) ||
        (kind != OPENGPU_PRIVATE_SNAPSHOT_VA32 && kind != OPENGPU_PRIVATE_SNAPSHOT_LIMIT33))
        return -EINVAL;
    source = snapshot_segment_find(owner, source_id);
    target = external ? NULL : snapshot_segment_find(owner, target_id);
    resource = external ? snapshot_resource_find(owner, target_id) : NULL;
    width = kind == OPENGPU_PRIVATE_SNAPSHOT_LIMIT33 ? 8u : 4u;
    if (!source || (!target && !resource) || source->bytes < width ||
        offset > source->bytes - width || addend > (external ? resource->bytes : target->bytes))
        return -ERANGE;
    if (source->feedback || (target && target->feedback))
        return -EACCES;
    for (other = owner->relocations; other; other = other->next) {
        size_t other_width = other->kind == OPENGPU_PRIVATE_SNAPSHOT_LIMIT33 ? 8u : 4u;
        if (other->source == source && offset < other->offset + other_width &&
            other->offset < offset + width)
            return -EINVAL;
    }
    relocation = kzalloc(sizeof(*relocation), GFP_KERNEL);
    if (!relocation)
        return -ENOMEM;
    relocation->source = source; relocation->target = target;
    relocation->resource = resource;
    relocation->offset = offset; relocation->addend = addend; relocation->kind = kind;
    relocation->next = owner->relocations;
    owner->relocations = relocation;
    return 0;
}

int opengpu_private_snapshot_relocate(struct opengpu_private_snapshot *owner,
    u32 source_id, size_t offset, u32 target_id, u64 addend,
    enum opengpu_private_snapshot_relocation kind)
{
    return snapshot_relocate(owner, source_id, offset, target_id, addend, kind, false);
}

int opengpu_private_snapshot_relocate_resource(struct opengpu_private_snapshot *owner,
    u32 source_id, size_t offset, u32 target_id, u64 addend,
    enum opengpu_private_snapshot_relocation kind)
{
    return snapshot_relocate(owner, source_id, offset, target_id, addend, kind, true);
}

int opengpu_private_snapshot_prepare(struct opengpu_private_snapshot *owner)
{
    struct snapshot_segment *segment;
    struct snapshot_relocation *relocation;
    struct snapshot_resource *resource;
    struct opengpu_device *gpu;
    int ret;
    if (!owner || owner->phase != SNAPSHOT_BUILD || !owner->segments)
        return -EINVAL;
    gpu = owner->gpu;
    /* Close mutation even on failure; the caller must retire partial state. */
    owner->phase = SNAPSHOT_FAILED;
    /* Producer dependencies have completed. Reserve every envelope, including
     * its gaps, before installing any descriptor address. These mappings borrow
     * mutable GEM pages; only the private segments below obtain PA leases. */
    for (resource = owner->resources; resource; resource = resource->next) {
        struct snapshot_resource_map *map;
        if (!resource->maps)
            return -EINVAL;
        ret = opengpu_mmu_vm_reserve(gpu, &owner->context->vm,
            resource->bytes, &resource->reservation);
        if (ret)
            return ret;
        for (map = resource->maps; map; map = map->next) {
            ret = opengpu_mmu_vm_map_reserved(gpu, &resource->reservation,
                map->offset, map->physical, map->bytes,
                OPENGPU_MMU_POLICY_UNCACHED, map->writable);
            if (ret)
                return ret;
            map->mapped = true;
        }
    }
    for (segment = owner->segments; segment; segment = segment->next) {
        /* This trusted path allocates fresh pages, not an ordinary/Bare
         * writer. Existing owners may remain leased: their mappings and PA
         * leases still reject every alias to these new allocations. All source
         * waits have already completed, and wait_idle excludes older writers
         * before acquiring the new lease and copying any private bytes. */
        mutex_lock(&gpu->hw.submit_lock);
        ret = opengpu_hw_wait_idle_locked(gpu);
        if (ret) {
            mutex_unlock(&gpu->hw.submit_lock);
            return ret;
        }
        ret=opengpu_buffer_alloc(gpu,&segment->backing,segment->allocation_bytes);
        if(!ret && ((segment->backing.dma&(OPENGPU_MMU_PAGE_SIZE-1u)) ||
            (u64)segment->backing.dma>(1ULL<<32)-segment->allocation_bytes))ret=-ERANGE;
        if(!ret)ret=snapshot_acquire(owner,segment);
        if(!ret){
            // Existing writers have drained and all new ordinary writers are
            // excluded before any trusted descriptor/code/uniform bytes copy.
            memcpy(segment->backing.cpu,segment->staging,segment->allocation_bytes);
            dma_wmb();kvfree(segment->staging);segment->staging=NULL;
        }
        mutex_unlock(&gpu->hw.submit_lock);
        if(ret)return ret;
        if (segment->feedback)
            ret = opengpu_mmu_vm_map_feedback_anywhere(gpu, &owner->context->vm,
                segment->backing.dma, &segment->va);
        else if (segment->executable)
            ret = opengpu_mmu_vm_map_code_snapshot_anywhere(gpu, &owner->context->vm,
                segment->backing.dma, segment->backing.size, OPENGPU_MMU_POLICY_UNCACHED,
                &segment->va);
        else
            ret = opengpu_mmu_vm_map_snapshot_anywhere(gpu, &owner->context->vm,
                segment->backing.dma, segment->backing.size, OPENGPU_MMU_POLICY_UNCACHED,
                &segment->va);
        if (ret)
            return ret;
        segment->mapped = true;
    }
    for (relocation = owner->relocations; relocation; relocation = relocation->next) {
        ret = snapshot_apply_relocation(relocation);
        if (ret)
            return ret;
    }
    dma_wmb();
    owner->phase = SNAPSHOT_PREPARED;
    return 0;
}

int opengpu_private_snapshot_address(const struct opengpu_private_snapshot *owner,
    u32 id, u32 *address)
{
    const struct snapshot_segment *segment;
    if (!owner || !address ||
        (owner->phase != SNAPSHOT_PREPARED && owner->phase != SNAPSHOT_PUBLISHED))
        return -EINVAL;
    segment = snapshot_segment_find(owner, id);
    if (!segment || segment->feedback || !segment->mapped)
        return -ERANGE;
    *address = (u32)segment->va;
    return 0;
}

int opengpu_private_snapshot_publish(struct opengpu_private_snapshot *owner)
{
    if (!owner || owner->phase != SNAPSHOT_PREPARED)
        return -EINVAL;
    dma_wmb();
    owner->phase = SNAPSHOT_PUBLISHED;
    return 0;
}

static int snapshot_verify_phase_locked(const struct opengpu_private_snapshot *owner,
    struct opengpu_device *gpu,const struct opengpu_render_context *context,enum snapshot_phase phase)
{
    const struct snapshot_segment *segment;
    const struct snapshot_resource *resource;
    int ret;
    if (!owner || owner->gpu != gpu || owner->context != context ||
        owner->phase != phase)
        return -EINVAL;
    lockdep_assert_held(&gpu->hw.submit_lock);
    for (resource = owner->resources; resource; resource = resource->next) {
        const struct snapshot_resource_map *map;
        if (!resource->reservation.active ||
            resource->reservation.owner != &context->vm ||
            resource->reservation.size != resource->bytes)
            return -EINVAL;
        for (map = resource->maps; map; map = map->next) {
            if (!map->mapped)
                return -EINVAL;
            ret = opengpu_mmu_vm_verify_reserved_locked(gpu,
                &resource->reservation, map->offset, map->physical, map->bytes,
                OPENGPU_MMU_POLICY_UNCACHED, map->writable);
            if (ret)
                return ret;
        }
    }
    for (segment = owner->segments; segment; segment = segment->next) {
        if (!segment->mapped || !segment->lease.active || !segment->lease.mapped ||
            segment->lease.owner != &context->vm || segment->lease.va != segment->va ||
            segment->lease.base != segment->backing.dma ||
            segment->lease.size != segment->backing.size ||
            segment->lease.executable != segment->executable ||
            segment->lease.feedback != segment->feedback)
            return -EINVAL;
        if (segment->feedback)
            ret = opengpu_mmu_verify_feedback_locked(gpu, &context->vm, segment->va,
                segment->backing.dma);
        else if (segment->executable)
            ret = opengpu_mmu_verify_code_snapshot_locked(gpu, &context->vm, segment->va,
                segment->backing.dma, segment->backing.size);
        else
            ret = opengpu_mmu_verify_snapshot_locked(gpu, &context->vm, segment->va,
                segment->backing.dma, segment->backing.size);
        if (ret)
            return ret;
    }
    return 0;
}

int opengpu_private_snapshot_verify_locked(const struct opengpu_private_snapshot *owner,
    struct opengpu_device *gpu,const struct opengpu_render_context *context)
{
    return snapshot_verify_phase_locked(owner,gpu,context,SNAPSHOT_PUBLISHED);
}

static int snapshot_feedback_views(const struct opengpu_private_snapshot *owner,
    const struct opengpu_private_feedback_capture *capture, struct opengpu_feedback_layout *layout)
{
    u64 physical[OPENGPU_TF_BINDINGS];
    unsigned i, j;

    layout->kind = capture->kind;
    layout->buffers = capture->buffers;
    layout->interleaved = capture->interleaved;
    memcpy(layout->components, capture->components, sizeof(layout->components));
    memcpy(layout->selectors, capture->selectors, sizeof(layout->selectors));
    for (i = 0; i < capture->buffers; i++) {
        const struct snapshot_resource *resource =
            snapshot_resource_find(owner, capture->targets[i].resource);
        const struct snapshot_resource_map *map;
        size_t offset = capture->targets[i].offset, bytes = capture->targets[i].bytes;
        u64 base = (u64)resource->reservation.va + offset;

        if (base >= (1ULL << 32))
            return -ERANGE;
        for (map = resource->maps; map; map = map->next)
            if (map->writable && offset >= map->offset &&
                offset - map->offset < map->bytes && bytes <= map->bytes - (offset - map->offset))
                break;
        if (!map)
            return -EACCES;
        physical[i] = (u64)map->physical + offset - map->offset;
        for (j = 0; j < i; j++) {
            size_t other_bytes = capture->targets[j].bytes;

            if (bytes && other_bytes && physical[i] < physical[j] + other_bytes &&
                physical[j] < physical[i] + bytes)
                return -EINVAL;
        }
        layout->views[i].base = (u32)base;
        layout->views[i].limit = base + bytes;
    }
    return 0;
}

static bool snapshot_feedback_action_valid(enum snapshot_feedback_phase phase, u32 action)
{
    switch (action) {
    case OPENGPU_TF_ACTION_BEGIN:
    case OPENGPU_TF_ACTION_RESTORE:
        return phase == SNAPSHOT_FEEDBACK_ABSENT;
    case OPENGPU_TF_ACTION_END:
        return phase == SNAPSHOT_FEEDBACK_RUNNING || phase == SNAPSHOT_FEEDBACK_PAUSED;
    case OPENGPU_TF_ACTION_PAUSE:
        return phase == SNAPSHOT_FEEDBACK_RUNNING;
    case OPENGPU_TF_ACTION_RESUME:
    case OPENGPU_TF_ACTION_EVICT:
        return phase == SNAPSHOT_FEEDBACK_PAUSED;
    default:
        return false;
    }
}

bool opengpu_private_snapshot_has_feedback(const struct opengpu_private_snapshot *owner)
{
    return owner && owner->feedback;
}

int opengpu_private_snapshot_feedback_scope_locked(const struct opengpu_private_snapshot *owner,
    bool raster_discard, struct opengpu_tessellation_scope *scope)
{
    const struct snapshot_feedback *feedback = owner->feedback;

    lockdep_assert_held(&owner->gpu->hw.submit_lock);
    if (!feedback || owner->phase != SNAPSHOT_PUBLISHED ||
        owner->gpu->hw.feedback_owner != owner || feedback->phase != SNAPSHOT_FEEDBACK_RUNNING)
        return -EINVAL;
    if (feedback->checkpoint.status)
        return -EIO;
    *scope = (struct opengpu_tessellation_scope) {
        .flags = GPU_UCMD_FLAG_FEEDBACK_CAPTURE |
            (raster_discard ? GPU_UCMD_FLAG_RASTER_DISCARD : 0),
        .program = feedback->capture.program, .cookie = feedback->capture.cookie,
    };
    return 0;
}

int opengpu_private_snapshot_feedback_recover_locked(struct opengpu_private_snapshot *owner)
{
    struct opengpu_device *gpu = owner->gpu;
    struct snapshot_feedback *feedback = owner->feedback;
    int ret;

    lockdep_assert_held(&gpu->hw.submit_lock);
    if (!feedback || feedback->phase == SNAPSHOT_FEEDBACK_ABSENT)
        return 0;
    if (gpu->hw.feedback_owner != owner)
        return -EIO;
    ret = opengpu_hw_feedback_recover_locked(gpu);
    if (!ret) {
        feedback->phase = SNAPSHOT_FEEDBACK_ABSENT;
        gpu->hw.feedback_owner = NULL;
    }
    return ret;
}

int opengpu_private_snapshot_feedback_control_locked(struct opengpu_private_snapshot *owner,
    u32 action, struct opengpu_feedback_checkpoint *checkpoint)
{
    struct opengpu_feedback_control control = {0};
    struct opengpu_feedback_command command;
    struct opengpu_feedback_checkpoint result;
    struct opengpu_transform_feedback_record *record;
    struct snapshot_feedback *feedback;
    struct opengpu_device *gpu;
    const struct opengpu_vm *vm;
    bool accepted;
    int ret;

    if (!owner || !owner->feedback || !checkpoint)
        return -EINVAL;
    gpu = owner->gpu;
    lockdep_assert_held(&gpu->hw.submit_lock);
    if (gpu->hw.feedback_owner && gpu->hw.feedback_owner != owner)
        return -EBUSY;
    feedback = owner->feedback;
    if (!snapshot_feedback_action_valid(feedback->phase, action))
        return -EINVAL;
    ret = opengpu_private_snapshot_verify_locked(owner, gpu, owner->context);
    if (ret)
        return ret;
    vm = &owner->context->vm;
    control.action = action;
    control.context = owner->context->id;
    control.cookie = feedback->capture.cookie;
    control.program = feedback->capture.program;
    control.root = GPU_SATP_ENABLE | (vm->asid << GPU_SATP_ASID_SHIFT) | ((u32)vm->root.dma >> 12);
    if (action == OPENGPU_TF_ACTION_RESTORE)
        control.checkpoint = *checkpoint;
    else if (action != OPENGPU_TF_ACTION_BEGIN)
        control.checkpoint = feedback->checkpoint;
    ret = snapshot_feedback_views(owner, &feedback->capture, &control.layout);
    if (ret)
        return ret;
    record = feedback->segment->backing.cpu;
    ret = opengpu_feedback_control_encode(&control, (u32)feedback->segment->va, record, &command);
    if (ret)
        return ret;
    dma_wmb();
    ret = opengpu_hw_feedback_submit_locked(gpu, vm, &command, &accepted);
    if (!accepted)
        return ret;
    gpu->hw.feedback_owner = owner;
    if (!ret) {
        dma_rmb();
        ret = opengpu_feedback_control_decode(&control, record, command.expected_flags, &result);
    }
    if (ret) {
        feedback->phase = SNAPSHOT_FEEDBACK_UNCERTAIN;
        if (opengpu_private_snapshot_feedback_recover_locked(owner))
            WRITE_ONCE(gpu->hw.wedged, true);
        return ret;
    }
    feedback->checkpoint = result;
    if (action == OPENGPU_TF_ACTION_END || action == OPENGPU_TF_ACTION_EVICT) {
        feedback->phase = SNAPSHOT_FEEDBACK_ABSENT;
        gpu->hw.feedback_owner = NULL;
    } else {
        feedback->phase = result.paused ? SNAPSHOT_FEEDBACK_PAUSED : SNAPSHOT_FEEDBACK_RUNNING;
    }
    *checkpoint = result;
    return 0;
}

int opengpu_private_snapshot_compute_views_locked(
    const struct opengpu_private_snapshot *geometry, const struct opengpu_private_compute *compute,
    struct opengpu_device *gpu, const struct opengpu_render_context *context, u32 *pc, u32 *kernarg)
{
    const struct snapshot_segment *code, *args;
    const struct snapshot_resource *geometry_resource, *compute_resource;
    int ret;

    if (compute->owner == geometry)
        return -EINVAL;
    ret = opengpu_private_snapshot_verify_locked(compute->owner, gpu, context);
    if (ret)
        return ret;
    code = snapshot_segment_find(compute->owner, compute->code_segment);
    args = snapshot_segment_find(compute->owner, compute->kernarg_segment);
    if (!code || !code->executable || !code->va ||
        !args || args->executable || args->feedback || !args->va || args->bytes < sizeof(u32))
        return -EINVAL;

    /* Private page leases already exclude physical aliases. Borrowed GEM
     * pages may be present in both owners, but only for concurrent reads. */
    for (geometry_resource = geometry->resources; geometry_resource;
         geometry_resource = geometry_resource->next) {
        const struct snapshot_resource_map *geometry_map;

        for (geometry_map = geometry_resource->maps; geometry_map; geometry_map = geometry_map->next) {
            for (compute_resource = compute->owner->resources; compute_resource;
                 compute_resource = compute_resource->next) {
                const struct snapshot_resource_map *compute_map;

                for (compute_map = compute_resource->maps; compute_map; compute_map = compute_map->next) {
                    if ((geometry_map->writable || compute_map->writable) &&
                        (u64)geometry_map->physical < (u64)compute_map->physical + compute_map->bytes &&
                        (u64)compute_map->physical < (u64)geometry_map->physical + geometry_map->bytes)
                        return -EINVAL;
                }
            }
        }
    }
    *pc = (u32)code->va;
    *kernarg = (u32)args->va;
    return 0;
}

static const struct snapshot_segment *snapshot_joint_target(const struct opengpu_private_snapshot *owner,u32 base)
{
    const struct snapshot_segment *target;
    for(target=owner->segments;target;target=target->next)
        if(!target->feedback && target->va==base)break;
    return target;
}
static bool snapshot_joint_view(const struct opengpu_private_snapshot *owner,u32 base,u64 limit,u64 bytes)
{
    const struct snapshot_segment *target;
    if((base&63u) || limit!=(u64)base+bytes || limit>(1ULL<<32))return false;
    target=snapshot_joint_target(owner,base);
    return target && target->mapped && !target->executable && target->bytes==bytes;
}

static bool snapshot_joint_extent(u64 base, u64 bytes, u64 *first, u64 *last)
{
    u64 end;

    if (!bytes || ((base | bytes) & 63u) || base >= (1ULL << 32) ||
        bytes > (1ULL << 32) - base)
        return false;
    end = base + bytes;
    if (base < OPENGPU_TESS_JOINT_HOST_LDS_BASE + OPENGPU_TESS_JOINT_HOST_LDS_BYTES &&
        end > OPENGPU_TESS_JOINT_HOST_LDS_BASE)
        return false;
    if (base < *first)
        *first = base;
    if (end > *last)
        *last = end;
    return true;
}

enum snapshot_joint_dialect {
    SNAPSHOT_JOINT_GNQ4,
    SNAPSHOT_JOINT_GNQ7,
};

static int snapshot_joint_validate(struct opengpu_private_snapshot *owner,u32 id,
    enum snapshot_joint_dialect dialect,u32 *words,const struct snapshot_segment **root_out,
    struct opengpu_private_snapshot_joint_request *request)
{
    const struct snapshot_segment *root,*segment;
    const struct snapshot_resource *resource;
    const u32 header[]={512,dialect==SNAPSHOT_JOINT_GNQ4?2u:3u,16,16,16,4,4};
    u64 extent;
    u64 first = 1ULL << 32, last = 0;
    int ret=-EINVAL;
    if(!owner || owner->phase!=SNAPSHOT_PREPARED || !words || !root_out || !request)return -EINVAL;
    root=snapshot_segment_find(owner,id);
    if(!root || (owner->joint_root && owner->joint_root != root) ||
        (owner->joint_geometry_root && owner->joint_geometry_root != root) ||
        root->executable || root->feedback || !root->mapped || root->bytes!=512 ||
        root->bytes > root->backing.size)goto fail;
    for(u32 i=0;i<128;i++) {
        if(opengpu_private_snapshot_read32(owner,id,4u*i,&words[i]))goto fail;
        u32 bits=(dialect==SNAPSHOT_JOINT_GNQ7 && i>=36 && i<=42)?
            (i==39?1u:32u):opengpu_tess_joint_word_rules[i];
        if(bits<32 && (words[i]>>bits))goto fail;
    }
    if((dialect==SNAPSHOT_JOINT_GNQ4 &&
        (words[0]<OPENGPU_TESS_JOINT_ISOLINE_MAGIC ||
         words[0]>OPENGPU_TESS_JOINT_QUAD_MAGIC)) ||
        (dialect==SNAPSHOT_JOINT_GNQ7 &&
        (words[0]<OPENGPU_JOINT_GEOMETRY_ROOT_ISOLINE_MAGIC ||
         words[0]>OPENGPU_JOINT_GEOMETRY_ROOT_QUAD_MAGIC)) ||
        words[24]!=owner->context->id)goto fail;
    for(u32 i=0;i<7;i++)if(words[i+1]!=header[i])goto fail;
    if(!snapshot_joint_view(owner,words[21],words[22]|(u64)words[23]<<32,2048))goto fail;
    const struct snapshot_segment *frame=snapshot_joint_target(owner,words[21]);
    const u32 identity_words[]={OPENGPU_NATIVE_BINNED_FRAME_FRAME_STATES_IDENTITY_CONTEXT_WORD,
        OPENGPU_NATIVE_BINNED_FRAME_FRAME_STATES_IDENTITY_GENERATION_WORD,
        OPENGPU_NATIVE_BINNED_FRAME_FRAME_STATES_IDENTITY_PASS_WORD};
    for(u32 i=0;i<3;i++) {
        u32 value;
        if(opengpu_private_snapshot_read32(owner,frame->id,4u*identity_words[i],&value) ||
            value!=words[24+i])goto fail;
    }
    if(words[17]) {
        extent=(u64)(words[17]-1u)*words[20]+2048;
        if(words[20]<2048 || (words[20]&63u) || extent>(1ULL<<32) || words[27]!=2 ||
            words[31]!=words[17] || (u64)words[32]!=64+(u64)words[17]*64 || words[33]!=64 ||
            !words[34] || !words[35] || words[35]>words[17] ||
            !snapshot_joint_view(owner,words[16],words[18]|(u64)words[19]<<32,extent) ||
            !snapshot_joint_view(owner,words[28],words[29]|(u64)words[30]<<32,words[32]))goto fail;
        const struct snapshot_segment *directory=snapshot_joint_target(owner,words[28]);
        const u32 expected[]={0x47564d02u,words[32],2,64,words[34],words[35],words[17],
            words[24],words[26],words[25],16,16,16,8,2,0};
        for(u32 i=0;i<16;i++) {
            u32 value;
            if(opengpu_private_snapshot_read32(owner,directory->id,4u*i,&value) || value!=expected[i])goto fail;
        }
    } else {
        if(words[16] || words[18] || words[19] || words[20])goto fail;
        for(u32 i=27;i<36;i++)if(words[i])goto fail;
    }
    for(segment=owner->segments;segment;segment=segment->next)
        if(!segment->mapped || !snapshot_joint_extent(segment->va, segment->backing.size, &first, &last))
            goto fail;
    for(resource=owner->resources;resource;resource=resource->next) {
        if(!resource->reservation.active || resource->reservation.owner!=&owner->context->vm ||
            resource->reservation.size!=resource->bytes ||
            !snapshot_joint_extent(resource->reservation.va, resource->reservation.size, &first, &last))
            goto fail;
    }
    mutex_lock(&owner->gpu->hw.submit_lock);
    ret=snapshot_verify_phase_locked(owner,owner->gpu,owner->context,SNAPSHOT_PREPARED);
    mutex_unlock(&owner->gpu->hw.submit_lock);
    if(ret)goto fail;
    *root_out=root;
    *request=(struct opengpu_private_snapshot_joint_request) {
        .job_base=(u32)root->va,.job_limit=(u64)root->va+root->bytes,
        .job_allocation_base=(u32)root->va,
        .job_allocation_limit=(u64)root->va+root->backing.size,
        .owner_base=(u32)first,.owner_limit=last,
        .domain=words[0]-(dialect==SNAPSHOT_JOINT_GNQ4?
            OPENGPU_TESS_JOINT_ISOLINE_MAGIC:OPENGPU_JOINT_GEOMETRY_ROOT_ISOLINE_MAGIC),
        .context=owner->context->id,
        .pass=words[OPENGPU_TESS_JOINT_IDENTITY_PASS_WORD],
        .generation=words[OPENGPU_TESS_JOINT_IDENTITY_GENERATION_WORD],
    };
    return 0;
fail:
    owner->phase=SNAPSHOT_FAILED;
    return ret;
}

static int snapshot_joint_seal(struct opengpu_private_snapshot *owner,
    const struct snapshot_segment *root, const struct opengpu_private_snapshot_joint_request *request,
    enum snapshot_joint_dialect dialect)
{
    int ret = -EINVAL;

    mutex_lock(&owner->gpu->hw.submit_lock);
    if (owner->phase == SNAPSHOT_PREPARED) {
        if (dialect == SNAPSHOT_JOINT_GNQ4) {
            owner->joint_root = root;
            owner->joint_request = *request;
        } else {
            owner->joint_geometry_root = root;
            owner->joint_geometry_request = *request;
        }
        ret = 0;
    }
    mutex_unlock(&owner->gpu->hw.submit_lock);
    return ret;
}

int opengpu_private_snapshot_check_prepared_joint(struct opengpu_private_snapshot *owner,u32 id)
{
    const struct snapshot_segment *root;
    struct opengpu_private_snapshot_joint_request request;
    u32 words[128];
    int ret=snapshot_joint_validate(owner,id,SNAPSHOT_JOINT_GNQ4,words,&root,&request);
    if(!ret)ret=snapshot_joint_seal(owner,root,&request,SNAPSHOT_JOINT_GNQ4);
    return ret;
}

static int snapshot_joint_request_matches(const struct opengpu_private_snapshot *owner,
    u32 segment, const struct opengpu_private_snapshot_joint_request *request, u32 magic_base)
{
    const struct snapshot_segment *root = snapshot_segment_find(owner, segment);
    const u32 identity_words[] = {OPENGPU_TESS_JOINT_IDENTITY_CONTEXT_WORD,
        OPENGPU_TESS_JOINT_IDENTITY_GENERATION_WORD, OPENGPU_TESS_JOINT_IDENTITY_PASS_WORD};
    u32 magic, identity[3];
    unsigned i;

    if (!root || root->va != request->job_base ||
        request->job_allocation_base != request->job_base ||
        request->job_limit != (u64)root->va + root->bytes ||
        request->job_allocation_limit != (u64)root->va + root->backing.size)
        return -EINVAL;
    if (opengpu_private_snapshot_read32(owner, segment, 0, &magic))
        return -EINVAL;
    if (magic < magic_base || magic > magic_base + 2u || request->domain != magic - magic_base)
        return -EINVAL;
    for (i = 0; i < 3; ++i)
        if (opengpu_private_snapshot_read32(owner, segment, 4u * identity_words[i], &identity[i]))
            return -EINVAL;
    if (identity[0] != request->context || identity[1] != request->generation ||
        identity[2] != request->pass)
        return -EINVAL;
    return 0;
}

int opengpu_private_snapshot_joint_request_locked(
    const struct opengpu_private_snapshot *owner, struct opengpu_device *gpu,
    const struct opengpu_render_context *context, u32 segment,
    struct opengpu_private_snapshot_joint_request *request)
{
    int ret;

    if (!owner || !request || !owner->joint_root || owner->joint_root->id != segment ||
        owner->joint_geometry_root)
        return -EINVAL;
    ret = opengpu_private_snapshot_verify_locked(owner, gpu, context);
    if (!ret)
        ret = snapshot_joint_request_matches(owner, segment, &owner->joint_request,
            OPENGPU_TESS_JOINT_ISOLINE_MAGIC);
    if (!ret)
        *request = owner->joint_request;
    return ret;
}

int opengpu_private_snapshot_joint_geometry_request_locked(
    const struct opengpu_private_snapshot *owner, struct opengpu_device *gpu,
    const struct opengpu_render_context *context, u32 segment,
    struct opengpu_private_snapshot_joint_request *request)
{
    int ret;

    if (!owner || !request || !owner->joint_geometry_root ||
        owner->joint_geometry_root->id != segment || owner->joint_root)
        return -EINVAL;
    ret = opengpu_private_snapshot_verify_locked(owner, gpu, context);
    if (!ret)
        ret = snapshot_joint_request_matches(owner, segment, &owner->joint_geometry_request,
            OPENGPU_JOINT_GEOMETRY_ROOT_ISOLINE_MAGIC);
    if (!ret)
        *request = owner->joint_geometry_request;
    return ret;
}

int opengpu_private_snapshot_invalidate_locked(const struct opengpu_private_snapshot *owner,
    struct opengpu_device *gpu, const struct opengpu_render_context *context)
{
    const struct snapshot_segment *segment;
    int ret = opengpu_private_snapshot_verify_locked(owner, gpu, context);
    if (ret)
        return ret;
    for (segment = owner->segments; segment; segment = segment->next) {
        ret = opengpu_hw_invalidate_buffer_locked(gpu, &segment->backing);
        if (ret)
            return ret;
    }
    return 0;
}

int opengpu_private_snapshot_native_job_address(const struct opengpu_private_snapshot *owner,
    u32 id, u32 *address)
{
    static const u32 header[] = { OPENGPU_NATIVE_BINNED_JOB_MAGIC,
        OPENGPU_NATIVE_BINNED_JOB_BYTES, OPENGPU_NATIVE_BINNED_VERSION,
        16, 16, 16, 4, 4 };
    const struct snapshot_segment *segment;
    u32 word, i;
    if (!owner || !address || owner->phase != SNAPSHOT_PUBLISHED)
        return -EINVAL;
    segment = snapshot_segment_find(owner, id);
    if (!segment || segment->executable || segment->feedback || !segment->mapped ||
        segment->bytes != OPENGPU_NATIVE_BINNED_JOB_BYTES)
        return -EINVAL;
    for (i = 0; i < OPENGPU_NATIVE_BINNED_JOB_WORDS; ++i) {
        int ret = opengpu_private_snapshot_read32(owner, id, i * 4u, &word);
        if (ret)
            return ret;
        if ((i < 8 && word != header[i]) || ((i >= 8 && i < 16) && word) ||
            (i >= 27 && word) ||
            (i == OPENGPU_NATIVE_BINNED_JOB_JOB_IDENTITY_CONTEXT_WORD &&
             word != owner->context->id))
            return -EINVAL;
    }
    return opengpu_private_snapshot_address(owner, id, address);
}

int opengpu_private_snapshot_protected_tessellation_job_address(const struct opengpu_private_snapshot *owner,
    u32 id,u32 *address)
{
    const struct snapshot_segment *root,*target;u32 words[27],value;u64 end;
    if(!owner || !address || owner->phase!=SNAPSHOT_PUBLISHED)return -EINVAL;
    root=snapshot_segment_find(owner,id);
    if(!root || root->executable || root->feedback || !root->mapped || root->bytes!=512)return -EINVAL;
    for(u32 i=0;i<128;i++){
        int ret=opengpu_private_snapshot_read32(owner,id,4u*i,&value);if(ret)return ret;
        if(i<27)words[i]=value;else if(value)return -EINVAL;
    }
    if(words[0]<0x474e5101u || words[0]>0x474e5103u || words[1]!=512 || words[2]!=1 ||
       words[3]!=16 || words[4]!=16 || words[5]!=16 || words[6]!=4 || words[7]!=4 ||
       words[24]!=owner->context->id || words[19]>1 || words[23]>1 ||
       words[20]<2048 || (words[20]&63))return -EINVAL;
    for(u32 i=8;i<16;i++)if(words[i])return -EINVAL;
    end=words[22]|(u64)words[23]<<32;
    target=snapshot_joint_target(owner,words[21]);
    if(!target || target->executable || !target->mapped || target->bytes!=2048 ||
       end!=(u64)target->va+2048)return -EINVAL;
    if(words[17]){
        end=(u64)(words[17]-1u)*words[20]+2048;
        if(end>(1ULL<<32))return -EINVAL;
        target=snapshot_joint_target(owner,words[16]);
        if(!target || target->executable || !target->mapped || target->bytes!=end ||
           (words[18]|(u64)words[19]<<32)!=(u64)target->va+end)return -EINVAL;
    }else if(words[16] || words[18] || words[19])return -EINVAL;
    return opengpu_private_snapshot_address(owner,id,address);
}

int opengpu_private_snapshot_native_layered_job_address(const struct opengpu_private_snapshot *owner,
    u32 id,u32 *address)
{
    const struct snapshot_segment *segment;
    const struct snapshot_resource *resource;
    u32 words[128],i;u64 base,end,limit;bool writable=false;
    if(!owner || !address || owner->phase!=SNAPSHOT_PUBLISHED)return -EINVAL;
    segment=snapshot_segment_find(owner,id);
    if(!segment || segment->executable || segment->feedback || !segment->mapped || segment->bytes!=512)return -EINVAL;
    for(i=0;i<128;++i){
        int ret=opengpu_private_snapshot_read32(owner,id,4u*i,&words[i]);
        if(ret)return ret;
    }
    if(!opengpu_native_layered_wire_valid(OPENGPU_NATIVE_LAYERED_JOB_KIND,words,128) ||
       words[3]!=16 || words[4]!=16 || words[5]!=16 || words[6]!=4 || words[7]!=4 ||
       words[24]!=owner->context->id || words[54]!=1)return -EINVAL;
    base=words[48];end=base+OPENGPU_NATIVE_LAYERED_COMPLETION_BYTES;
    limit=words[49]|(u64)words[50]<<32;
    if((base&63u) || end>(1ULL<<32) || limit!=end || words[51]!=base ||
       (words[52]|(u64)words[53]<<32)!=end)return -EINVAL;
    for(resource=owner->resources;resource;resource=resource->next){
        const struct snapshot_resource_map *map;
        if(!resource->reservation.active)continue;
        for(map=resource->maps;map;map=map->next){
            u64 first=(u64)resource->reservation.va+map->offset;
            if(map->mapped && map->writable && base>=first && end<=first+map->bytes)writable=true;
        }
    }
    if(!writable)return -EINVAL;
    return opengpu_private_snapshot_address(owner,id,address);
}

int opengpu_private_snapshot_retire(struct opengpu_private_snapshot *owner)
{
    struct snapshot_segment *segment;
    struct snapshot_relocation *relocation;
    struct snapshot_resource *resource;
    struct opengpu_device *gpu;
    int ret;
    if (!owner)
        return 0;
    gpu = owner->gpu;
    if (owner->feedback) {
        mutex_lock(&gpu->hw.submit_lock);
        owner->phase = SNAPSHOT_FAILED;
        ret = opengpu_private_snapshot_feedback_recover_locked(owner);
        mutex_unlock(&gpu->hw.submit_lock);
        if (ret)
            goto quarantine;
    }
    for(segment=owner->segments;segment && !segment->backing.cpu;segment=segment->next){}
    for (resource = owner->resources; resource && !resource->reservation.active;
         resource = resource->next) {}
    if(segment || resource){
        mutex_lock(&gpu->hw.submit_lock);
        ret = opengpu_hw_wait_idle_locked(gpu);
        mutex_unlock(&gpu->hw.submit_lock);
        if(ret)goto quarantine;
    }
    /* A failed prepare can leave an unleased allocation. Prove that no VM
     * still maps it before freeing, too; an unexpected pre-existing alias
     * must quarantine the owner rather than become a dangling mapping. */
    for (segment = owner->segments; segment; segment = segment->next) {
        if (segment->lease.active || !segment->backing.cpu)
            continue;
        mutex_lock(&gpu->hw.submit_lock);
        ret = snapshot_acquire(owner, segment);
        mutex_unlock(&gpu->hw.submit_lock);
        if (ret)
            goto quarantine;
    }
    /* Revoke every leaf before releasing any physical lease or allocation. */
    for (segment = owner->segments; segment; segment = segment->next) {
        if (!segment->mapped)
            continue;
        ret = opengpu_mmu_snapshot_unmap(gpu, &segment->lease);
        if (ret)
            goto quarantine;
        segment->mapped = false;
    }
    for (resource = owner->resources; resource; resource = resource->next) {
        struct snapshot_resource_map *map;
        for (map = resource->maps; map; map = map->next) {
            if (!map->mapped)
                continue;
            ret = opengpu_mmu_vm_unmap_reserved(gpu, &resource->reservation,
                map->offset, map->bytes);
            if (ret)
                goto quarantine;
            map->mapped = false;
        }
    }
    /* A resource unmap failure must retain every private lease and backing too.
     * Release reservations only after all mappings in the owner are revoked. */
    for (resource = owner->resources; resource; resource = resource->next) {
        if (!resource->reservation.active)
            continue;
        ret = opengpu_mmu_vm_release_reservation(gpu, &resource->reservation);
        if (ret)
            goto quarantine;
    }
    for (segment = owner->segments; segment; segment = segment->next) {
        if (!segment->lease.active)
            continue;
        mutex_lock(&gpu->hw.submit_lock);
        ret = opengpu_mmu_snapshot_release_locked(gpu, &segment->lease);
        mutex_unlock(&gpu->hw.submit_lock);
        if (ret)
            goto quarantine;
    }
    while ((segment = owner->segments)) {
        owner->segments = segment->next;
        opengpu_buffer_free(gpu, &segment->backing);
        kvfree(segment->staging);
        kfree(segment);
    }
    while ((relocation = owner->relocations)) {
        owner->relocations = relocation->next;
        kfree(relocation);
    }
    while ((resource = owner->resources)) {
        struct snapshot_resource_map *map;
        owner->resources = resource->next;
        while ((map = resource->maps)) {
            resource->maps = map->next;
            kfree(map);
        }
        kfree(resource);
    }
    opengpu_context_put(owner->context);
    kfree(owner->feedback);
    kfree(owner);
    return 0;
quarantine:
    owner->phase = SNAPSHOT_FAILED;
    WRITE_ONCE(gpu->hw.wedged, true);
    return ret;
}

#include "opengpu_private_snapshot_geometry.inc"
