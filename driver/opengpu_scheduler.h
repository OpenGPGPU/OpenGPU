/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OPENGPU_SCHEDULER_H
#define OPENGPU_SCHEDULER_H
#include <linux/dma-resv.h>
#include <linux/idr.h>
#include <linux/kref.h>
#include <drm/drm_file.h>
#include <drm/drm_gem.h>
#include <drm/drm_syncobj.h>
#include "opengpu_device.h"
#include "opengpu_drm.h"

struct opengpu_joint_feedback_object;
struct opengpu_visibility_queries;

struct opengpu_render_context {
    struct kref refcount;
    struct opengpu_device *gpu;
    u32 id;
    struct drm_sched_entity entity;
    struct dma_fence *last_fence;
    struct opengpu_joint_feedback_object *feedback_objects;
    struct opengpu_visibility_queries *visibility_queries;
    struct opengpu_resource_binding *bindings[OPENGPU_MAX_RESOURCE_BINDINGS];
    /* Address space every job from this context runs in.  Disabled on
     * builds without the MMU control path (Bare), which then use ASID 0. */
    struct opengpu_vm vm;
};

struct opengpu_resource_binding {
    struct drm_gem_object *object;
    dma_addr_t dma;
    u64 offset;
    u64 size;
    u32 type;
    u32 width;
    u32 height;
    u32 flags;
    /* Private virtual address in this context's VM that `dma` is mapped at;
     * 0 means the binding is only reachable at its physical address. */
    dma_addr_t va;
};

enum opengpu_sched_job_type {
    OPENGPU_SCHED_RENDER,
    OPENGPU_SCHED_COMPUTE,
    OPENGPU_SCHED_BLIT,
    OPENGPU_SCHED_FILL,
    OPENGPU_SCHED_STRIDED_BLIT,
    OPENGPU_SCHED_RESOLVE,
    OPENGPU_SCHED_INVALIDATE,
    OPENGPU_SCHED_TESSELLATION,
    OPENGPU_SCHED_NATIVE_BINNED,
    OPENGPU_SCHED_PROTECTED_TESSELLATION,
};

/* A render job maps command, code, framebuffer and descriptor windows; a DMA
 * job maps source and destination windows. The scheduler's ordered free-job
 * worker drains all of them before the next run-job worker reuses the same
 * fixed VA. */
#define OPENGPU_MAX_TEMP_MAPPINGS 8

struct opengpu_job_temporary_mapping {
    dma_addr_t va;
    size_t size;
};

struct opengpu_sched_job {
    struct drm_sched_job base;
    struct opengpu_device *gpu;
    enum opengpu_sched_job_type type;
    /* Address space of the submitting context, or NULL for the global ASID-0
     * identity map (bring-up self-test). */
    const struct opengpu_vm *vm;
    /* Owning context, for mappings that must be (re)established at run time
     * once the previous job has drained (per-job command snapshot). */
    struct opengpu_render_context *context;
    dma_addr_t dma_source;
    dma_addr_t dma_destination;
    u32 dma_bytes;
    u32 dma_height;
    u32 dma_source_stride;
    u32 dma_destination_stride;
    u32 dma_sample_mode;
    u32 fill_pattern;
    struct opengpu_command_events events;
    struct opengpu_kernel_launch kernel;
    struct opengpu_job hw;
    struct opengpu_private_snapshot *native_owner;
    u32 native_job_segment;
    struct opengpu_tessellation_joint_completion *joint_report;
    enum opengpu_tessellation_joint_report_kind joint_report_kind;
    struct opengpu_tessellation_joint_geometry_completion *joint_geometry_report;
    struct opengpu_joint_feedback_draw *joint_feedback;
    /* Only populated on failed pre-enqueue revocation; the entire job and
     * original reference container are quarantined with the owner. */
    void *native_quarantine_refs;
    u32 native_quarantine_refcount;
    struct dma_fence *retirement_fence, *admission_chain;
    struct dma_fence_chain *execution_chain; bool admission_armed;
    bool ordinary_pending;
    struct opengpu_buffer commands;
    /* 16-word unified render descriptor, filled at run time and submitted by
     * virtual address so the device fetches it through the context VM. */
    struct opengpu_buffer render_desc;
    struct opengpu_buffer shader;
    /* Kernel-owned compute texture records, retained through retirement. */
    struct opengpu_buffer texture_records;
    /* Job-owned GSB1 table, retained until completion and VM unmap. */
    struct opengpu_buffer storage_records;
    /* Job-owned GIU1 records; mappings and allocation outlive execution. */
    struct opengpu_buffer image_records;
    /* Job-owned GAM1 table; retained until VM revocation completes. */
    struct opengpu_buffer counter_records;
    /* Borrowed mutable GEM view, owned by objects[]; never buffer_free this. */
    struct opengpu_resource_binding counter_source;
    /* GUR1/GUB1 and copied data share one private, immutable allocation. */
    struct opengpu_buffer uniform_snapshot;
    /* Owned counts copied/checked after producer waits, then R-only/NX mapped. */
    struct opengpu_buffer indirect_snapshot;
    /* GNQ/GNF/GNT and fragment-state snapshots in private VM windows. */
    struct opengpu_buffer tess_job;
    struct opengpu_buffer tess_frame;
    struct opengpu_buffer tess_draws;
    struct opengpu_buffer tess_states;
    struct opengpu_buffer tess_fragment_code;
    u32 tess_job_va;
    u32 tess_frame_va;
    u32 tess_draws_va;
    u32 tess_states_va;
    u32 tess_fragment_code_va;
    struct opengpu_tessellation_scope tess_scope;
    struct opengpu_buffer vertex_shader;
    struct opengpu_buffer depth;
    /* Depth-plane clear staging. A user-supplied persistent attachment is not
     * owned by the job (so `depth` stays empty), but the pass-start clear and
     * the CPU fallback still target its range. */
    bool depth_user;
    bool depth_load;
    bool depth_discard;
    dma_addr_t depth_clear_dma;
    size_t depth_clear_bytes;
    u8 *depth_clear_cpu;
    /* One retained reference per scheduler dependency, released on retirement. */
    struct drm_gem_object **objects;
    u32 object_count;
    /* Private VM windows mapped at run time for this job only; revoked when
     * the scheduler retires the job, before the next job reuses the window. */
    struct opengpu_job_temporary_mapping
        temporary_mappings[OPENGPU_MAX_TEMP_MAPPINGS];
    u32 temporary_mapping_count;
};

struct opengpu_file {
    struct opengpu_device *gpu;
    struct mutex lock;
    struct idr contexts;
};

/* One scheduler job dependency: the object the job waits on, the usage it
 * waits for and the usage its completion fence is published under.  The wait
 * and signal usages differ deliberately - a blit waits on source writes yet
 * publishes a source read fence, and waits on destination reads yet publishes
 * a destination write fence. */
struct opengpu_sched_dep {
    struct drm_gem_object *object;
    enum dma_resv_usage wait_usage;
    enum dma_resv_usage signal_usage;
};

/* Trusted kernel snapshots, never userspace pointers. The caller must validate
 * every referenced resource and supply all of its reservation dependencies;
 * those reservations and render_file->lock must remain held through enqueue.
 * The tessellation scheduler copies the state arena and additionally checks
 * active patch inputs and frame ranges against local GEM bindings, reservation
 * usages and physical aliases. For a nonempty copied state table, non-discard
 * draws also precheck their referenced GFS1 records and scratch slots. It does
 * not validate all indirect resources or make untrusted input safe. */
struct opengpu_tessellation_job_input {
    const void *job;
    size_t job_size;
    const void *frame;
    size_t frame_size;
    const void *draws;
    size_t draws_size;
    /* Stable kernel bytes for the complete GNF fragment-state range. */
    const void *states;
    size_t states_size;
    struct opengpu_tessellation_scope scope;
};

struct opengpu_render_context *opengpu_context_lookup(struct opengpu_file *render_file,u32 id);
int opengpu_context_quiesce(struct opengpu_file *render_file,
                          struct opengpu_render_context *context);
int opengpu_visibility_context_release(struct opengpu_render_context *context);
int opengpu_native_binned_ioctl(struct drm_device *drm,void *data,struct drm_file *file);

void opengpu_context_get(struct opengpu_render_context *context);
void opengpu_context_put(struct opengpu_render_context *context);
void opengpu_joint_feedback_context_release(struct opengpu_render_context *context);
int opengpu_sched_init(struct opengpu_device *gpu);
void opengpu_sched_fini(struct opengpu_device *gpu);
struct dma_fence *opengpu_job_run(struct opengpu_sched_job *job);
int opengpu_job_track_mapping(struct opengpu_sched_job *job,
                              dma_addr_t va, size_t size);
struct dma_fence *opengpu_tessellation_job_run(struct opengpu_sched_job *job);
struct dma_fence *opengpu_protected_tessellation_job_run(struct opengpu_sched_job *job);
struct dma_fence *opengpu_native_binned_job_run(struct opengpu_sched_job *job);
void opengpu_tessellation_job_release(struct opengpu_sched_job *job);
int opengpu_tessellation_sched_submit(
    struct opengpu_file *render_file, struct drm_file *file,
    struct opengpu_render_context *context,
    const struct opengpu_tessellation_job_input *input,
    u32 in_syncobj, struct drm_syncobj *out_sync,
    const struct opengpu_sched_dep *deps, u32 dep_count, u64 *fence_seqno);
int opengpu_sched_job_submit_locked(
    struct opengpu_file *render_file, struct drm_file *file,
    struct opengpu_render_context *context, struct opengpu_sched_job *job,
    u32 in_syncobj, struct drm_syncobj *out_sync,
    const struct opengpu_sched_dep *deps, u32 dep_count, u64 *fence_seqno);
int opengpu_sched_job_submit(
    struct opengpu_file *render_file, struct drm_file *file,
    struct opengpu_render_context *context, struct opengpu_sched_job *job,
    u32 in_syncobj, struct drm_syncobj *out_sync,
    const struct opengpu_sched_dep *deps, u32 dep_count, u64 *fence_seqno);
#endif
