/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OPENGPU_DEVICE_H
#define OPENGPU_DEVICE_H

#include <linux/device.h>
#include <linux/atomic.h>
#include <linux/dma-fence.h>
#include <linux/dma-mapping.h>
#include <linux/ioport.h>
#include <linux/ioctl.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/workqueue.h>

#include <drm/gpu_scheduler.h>

#include "gpu_abi.h"
#include "opengpu_asid.h"
#include "opengpu_atomic_counter_command.h"
#include "opengpu_compute_features.h"
#include "opengpu_compute_texture_command.h"
#include "opengpu_compute_uniform_command.h"
#include "opengpu_drm.h"
#include "opengpu_shader_image_command.h"
#include "opengpu_storage_command.h"
#include "opengpu_tessellation_completion.h"
#include "opengpu_tessellation_joint_host.h"
#include "opengpu_native_sources_features.h"
#include "opengpu_native_geometry_transport_features.h"
#include "opengpu_native_completion.h"

struct platform_device;
struct drm_device;
struct drm_file;
struct opengpu_drm;
struct opengpu_private_snapshot;
struct opengpu_private_compute;
struct opengpu_render_context;
struct opengpu_feedback_command;
struct opengpu_joint_feedback_draw;

#define OPENGPU_NAME            "riscv-simt-opengpu"
#define OPENGPU_COMPUTE_NAME    "opengpu0"
/* Embedded RTL simulation executes every memory handshake cycle-by-cycle;
 * textured batches are intentionally given a bounded but generous watchdog. */
/* Verilated quad dispatch executes covered and helper lanes. A full 16x16
 * fragment-core draw can exceed ten seconds under instruction-level QEMU. */
#ifndef OPENGPU_DRAW_WAIT_MS
#define OPENGPU_DRAW_WAIT_MS    30000
#endif
/* How long a single dma_fence wait may block before the waiter has to yield.
 * 0 waits once, uninterruptibly, in one dma_fence_wait_timeout() call: real
 * silicon signals the fence from its IRQ, so the wait costs nothing and the
 * driver's full OPENGPU_DRAW_WAIT_MS budget is available in one go. A non-zero
 * value waits in slices of this many ms, reading a device register and calling
 * cond_resched() between them, which emulated hardware needs because the model
 * only advances while the guest touches registers -- and because a 30s
 * uninterruptible block starves every other CPU and trips RCU stall reports.
 * The runner passes -DOPENGPU_FENCE_SLICE_MS for ARTI targets; see
 * scripts/run_arti_gpu.sh. */
#ifndef OPENGPU_FENCE_SLICE_MS
#define OPENGPU_FENCE_SLICE_MS   0
#endif
/* How long the driver waits for a requested safe unified-command reset to
 * drain before declaring the device wedged. */
#ifndef OPENGPU_RESET_WAIT_MS
#define OPENGPU_RESET_WAIT_MS   5000
#endif
/* Elaborated maximum, used as the boot mode when the device-tree node
 * carries no opengpu,width/height/stride properties. The runner passes
 * -DOPENGPU_DEFAULT_WIDTH/HEIGHT so this matches the RTL maximum. A modeset
 * may select any size from 16 up to that maximum without rebuilding. */
#ifndef OPENGPU_DEFAULT_WIDTH
#define OPENGPU_DEFAULT_WIDTH   64
#endif
#ifndef OPENGPU_DEFAULT_HEIGHT
#define OPENGPU_DEFAULT_HEIGHT  64
#endif
#define OPENGPU_IOCTL_SUBMIT    _IO('G', 0x01)

struct opengpu_buffer {
    void *cpu;
    dma_addr_t dma;
    size_t size;
};

/* Host-memory job ring / IH ring sizing were retired with the job ring. */

struct opengpu_fault_snapshot {
    u64 sequence;
    /* Driver-private identity of the submitting context. Zero is unknown. */
    u64 owner_cookie;
    u64 bytes_processed;
    u64 expected_bytes;
    int error;
    u32 command_id;
    u32 opcode;
    u32 status;
    u32 flags;
    u32 expected_command_id;
    u32 expected_opcode;
    u64 device_cycles;
    bool device_cycles_valid;
    bool native_valid;
    struct opengpu_native_completion native;
    bool tessellation_valid;
    struct opengpu_tessellation_completion tessellation;
    bool joint_geometry_valid;
    struct opengpu_tessellation_joint_geometry_completion joint_geometry;
};

/* Hardware-owned state. Business layers must use opengpu_hw_* APIs instead
 * of accessing the register aperture directly. */
struct opengpu_hw {
    void __iomem *regs;
    resource_size_t regs_phys;
    resource_size_t regs_size;
    int irq;
    struct mutex submit_lock;
    spinlock_t fence_lock;
    struct dma_fence *active_fence;
    struct dma_fence *unified_fence;
    u32 unified_command_id;
    u32 unified_opcode;
    u64 unified_expected_bytes;
    u64 unified_owner_cookie;
    u32 unified_completion_delay_ms;
    struct dma_fence *companion_fence;
    u32 companion_command_id;
    /* Retain exact tag routing until both commands in a protected pair retire. */
    bool unified_pair;
    /* Optional device-wide GDF1 reader, serialized by fence_lock after probe. */
    bool fault_history;
    unsigned int aborting;
    struct opengpu_fault_snapshot last_fault;
    struct delayed_work timeout_work;
    struct delayed_work completion_work;
    struct delayed_work poll_work;
    struct delayed_work reset_work;
    /* Safe unified-command reset state.  `reset_pending` blocks new unified
     * submissions with -EBUSY until the hardware drain acknowledges;
     * `wedged` means the drain never completed, so the device keeps failing
     * unified submissions with -EIO until it is reloaded. */
    struct opengpu_vm *reset_contexts;
    u64 reset_owner_cookie;
    u32 reset_command_id, reset_opcode;
    bool reset_pending;
    bool wedged;
    u32 active_completion_delay_ms;
    u64 fence_context;
    u64 fence_seqno;
    u32 capabilities;
    bool clip_depth;
    bool sampler_nearest;
    bool pixel_center;
    bool sampler_axis_wrap;
    bool sampler_biased_clamp;
    bool sampler_mirrored_repeat;
    bool viewport;
    bool depth_range;
    bool constant_blend;
    u32 compute_resource_flags;
    bool native_advanced_blend_transport;
    bool native_descriptor_preflight;
    bool native_compressed_texture_formats;
    bool native_fixed_depth_filtering;
    bool native_fp32_filtering;
    bool native_fragment_sampler_arrays;
    bool native_interleaved_multisample;
    bool native_packed_stencil;
    bool native_texture_gather;
    bool native_texture_multisample;
    u32 native_visibility_features;
    u32 native_raster_line_width;
    bool native_layered_transport;
    bool native_sample_transport;
    bool native_screen_linear;
    bool native_indexed_blend;
    struct opengpu_native_source_limits native_sources;
    u32 native_sample_discovery[OPENGPU_PARAM_NATIVE_SAMPLE_WORDS];
    /* Immutable identity of the verified native command's held completion. */
    u32 native_context, native_pass, native_generation;
    struct opengpu_private_snapshot *native_pending_owner;
    /* Hardware GTF1 residency follows submit_lock and the retained owner. */
    struct opengpu_private_snapshot *feedback_owner;
    struct opengpu_protected_tessellation_joint_profile joint_tessellation;
    struct opengpu_tessellation_joint_completion *joint_pending_completion;
    struct opengpu_protected_tessellation_joint_geometry_profile joint_geometry;
    struct opengpu_tessellation_joint_geometry_completion *joint_geometry_pending_completion;
    u32 joint_geometry_context, joint_geometry_pass, joint_geometry_generation;
    struct opengpu_compute_local_limits compute_local_limits;
    struct opengpu_compute_shared_limits compute_shared_limits;
    bool compute_texture_transport;
    bool compute_storage_transport;
    bool compute_image_transport;
    bool compute_counter_transport;
    bool compute_uniform_transport;
    bool compute_indirect_transport;
    bool tessellation_transport;
    bool tessellation_feedback_transport;
    bool tessellation_virtual_images;
    u32 tessellation_engines;
    u32 shader_config;
    /* Free-running job/command id allocator (unified command ids). */
    u32 job_seqno;              /* last allocated job id */
};

/* Bring-up execution client. This becomes the render/compute client as queue
 * and GEM support land; display state deliberately does not live here. */
struct opengpu_compute {
    struct miscdevice misc;
    struct mutex lock;
    struct opengpu_buffer cmd;
    struct opengpu_buffer color;
    struct opengpu_buffer depth;
    struct opengpu_buffer shader;
    struct opengpu_buffer kernarg;
    struct drm_gpu_scheduler scheduler;
    struct mutex admission_lock;
    atomic64_t ordinary_pending;
    u64 admission_context, admission_seqno;
    struct dma_fence *admission_tail,*execution_tail;
};

struct opengpu_display {
    struct opengpu_drm *kms;
    dma_addr_t scanout;
    u32 stride;
    u32 width;
    u32 height;
    u32 format;
    u32 period;
    bool enabled;
    bool vblank_irq;
};

/* Sv32 per-page cache policy, matching CachePolicy in the RTL and the Sv32
 * PTE bits [9:8]. */
#define OPENGPU_MMU_POLICY_CACHED       0u
#define OPENGPU_MMU_POLICY_WRITE_THROUGH 1u
#define OPENGPU_MMU_POLICY_UNCACHED     2u

/* Sv32 page size; must match MMU_PAGE_SIZE in opengpu_mmu.c. */
#define OPENGPU_MMU_PAGE_SIZE 4096u

/* Up to this many 4 MiB regions may carry a second-level table (a region is
 * split only when a page inside it needs a non-default policy). */
#define OPENGPU_MMU_MAX_TABLES 16u
/* Four SSBO plus four independent image 128 MiB windows, 32 textures and
 * execution resources require 313 second-level tables at full capacity.
 * Tables allocate on demand. */
#define OPENGPU_VM_MAX_TABLES 384u

/* Forward declaration: `struct opengpu_mmu` holds a VM registry below. */
struct opengpu_vm;

/* Kernel-owned VA envelope, including unmapped gaps between resource views.
 * This protects address ownership, not CPU immutability of mutable GEM data. */
struct opengpu_vm_reservation {
    struct opengpu_vm_reservation *next;
    struct opengpu_vm *owner;
    dma_addr_t va;
    size_t size;
    bool active;
};

/* Unexported descriptor, code or feedback backing. No GEM object or CPU
 * mapping is exposed. The enclosing job owns this node through VM retirement.
 * Entries are linked rather than capped by a draw/state-count limit. */
struct opengpu_snapshot_lease {
    struct opengpu_snapshot_lease *next;
    const struct opengpu_vm *owner;
    dma_addr_t base;
    dma_addr_t va;
    size_t size;
    bool active, mapped, executable, feedback;
};

/** ASID-0 identity GPU MMU: one root table of 4 MiB superpages, split into
  * second-level tables on demand so individual 4 KiB pages can carry a
  * non-default cache policy.  `asids` hands out Sv32 ASIDs to per-VM root
  * tables; ASID 0 is reserved for the driver's identity map. */
struct opengpu_mmu {
    struct mutex lock;
    struct opengpu_buffer root;
    struct opengpu_buffer l1[OPENGPU_MMU_MAX_TABLES];
    u32 l1_region[OPENGPU_MMU_MAX_TABLES];
    u32 l1_count;
    struct opengpu_asid_pool asids;
    struct opengpu_vm *vms;
    struct opengpu_snapshot_lease *snapshot_leases;
    bool enabled;
};

/** One GPU address space: a root page table reached through `asid`.
  *
  * ASID 0 is the driver's identity map for controlled physical bring-up.
  * A VM owns an ASID in 1..511 and its own initially empty root table,
  * so a coarse switch (quiesce, then reprogram satp) needs no full TLB flush:
  * other ASIDs stay resident.  The scoped TLB flush evicts this VM's entries
  * when it is destroyed or when its ASID is recycled.  Only explicit private
  * mappings grant a VM access to memory. */
struct opengpu_vm {
    struct opengpu_vm *next;
    /* Stable across address-space and per-file context identifier reuse. */
    u64 owner_cookie;
    /* Membership and notification are protected by gpu->hw.fence_lock. */
    struct opengpu_vm *reset_next;
    u32 reset_status;
    bool reset_lost;
    struct opengpu_vm_reservation *reservations;
    struct opengpu_buffer root;
    u32 asid;
    bool enabled;
    bool reserve_joint_lds;
    /* Private second-level tables for regions this VM maps itself.  Their
     * leaves are non-global, so a translation is only valid under this VM's
     * ASID. */
    struct opengpu_buffer l1[OPENGPU_VM_MAX_TABLES];
    u32 l1_region[OPENGPU_VM_MAX_TABLES];
    u32 l1_count;
};

struct opengpu_device {
    struct opengpu_drm *drm;
    struct device *dev;
    struct opengpu_hw hw;
    struct opengpu_compute compute;
    struct opengpu_display display;
    struct opengpu_mmu mmu;
    /* Current mode. Starts at the elaborated maximum and follows modesets. */
    u32 width;
    u32 height;
    u32 stride;
    /* Elaborated maximum. Tile storage cannot grow past this. */
    u32 max_width;
    u32 max_height;
};

/* Typed execution descriptor passed across the business/hardware boundary. */
struct opengpu_job {
    dma_addr_t cmd;
    u32 cmd_count;
    dma_addr_t color;
    dma_addr_t color2;
    dma_addr_t color3;
    dma_addr_t color4;
    dma_addr_t depth;
    u32 stride;
    u32 render_width;
    u32 render_height;
    bool depth_test;
    u32 depth_func;
    bool depth_write;
    u32 cull_mode;
    u32 sample_mode;
    /* Global stencil/blend defaults (register/job-record encodings; per-draw
     * records override them). stencil_config uses the draw-record word-36
     * layout; stencil_test is the enable bit. */
    bool stencil_test;
    u32 stencil_config;
    u32 stencil_ref_masks;
    u32 blend_config;
    dma_addr_t texture;
    u32 texture_width;
    u32 texture_height;
    u32 texture_config;
    u32 pixel_formats;
    u32 completion_delay_ms;
};

struct opengpu_kernel_launch {
    bool buffer_bounds;
    dma_addr_t kernel_pc;
    dma_addr_t kernarg;
    u32 grid[3];
    u32 local[3];
    bool indirect_enabled;
    u32 indirect_base, indirect_bytes, indirect_offset;
    bool texture_enabled;
    struct opengpu_compute_texture_command_context texture;
    /* A storage publisher must retain and map the descriptor table, backings
     * and address space until the completion fence signals. */
    bool storage_enabled;
    struct opengpu_storage_command_context storage;
    /* The publisher owns the descriptor table, backing allocations and VM
     * through the completion fence, including memory and translation drain. */
    bool image_enabled;
    struct opengpu_image_command_context image;
    /* The table and VM remain owned until the completion fence drains. */
    bool counter_enabled;
    struct opengpu_atomic_counter_command_context counter;
    /* Immutable driver-owned GUR1/GUB1 and uniform data snapshot. */
    bool uniform_enabled;
    struct opengpu_compute_uniform_command_context uniform;
};

struct opengpu_command_events {
    u32 flags;
    u32 wait_event;
    u32 signal_event;
};

/* Internal feedback scope. Job context comes from its immutable GNQ snapshot. */
struct opengpu_tessellation_scope {
    u32 flags;
    u32 program;
    u32 cookie;
};

/* Exact driver-owned snapshots mapped at the addresses in GNQ/GNF records.
 * The optional state arena is verified when supplied. */
struct opengpu_tessellation_descriptors {
    const struct opengpu_buffer *job;
    const struct opengpu_buffer *frame;
    const struct opengpu_buffer *draws;
    const struct opengpu_buffer *states;
    /* Optional only for the older trusted transport. The resources scheduler
     * supplies its owned arena for every referenced fragment program. */
    const struct opengpu_buffer *fragment_code;
    u32 fragment_code_va;
};

struct opengpu_scanout {
    dma_addr_t base;
    u32 stride;
    u32 width;
    u32 height;
    u32 format;
    bool enable;
};

int opengpu_hw_init(struct opengpu_device *gpu,
                    struct platform_device *pdev);
void opengpu_hw_fini(struct opengpu_device *gpu);
/* Publish one draw as a unified render command: fill the 16-word render
 * descriptor at `descriptor_cpu` from `job`, then submit it through the unified
 * command path by virtual address. */
int opengpu_hw_render_async(struct opengpu_device *gpu,
                            const struct opengpu_job *job,
                            void *descriptor_cpu,
                            u32 descriptor_va, u32 descriptor_bytes,
                            const struct opengpu_buffer *const *snapshots,
                            unsigned int snapshot_count,
                            bool clear_depth, u32 clear_base, u32 clear_bytes,
                            u32 clear_pattern,
                            const struct opengpu_command_events *events,
                            const struct opengpu_vm *vm,
                            struct dma_fence **fence);
/* Internal transport only: the caller must validate remaining fields and
 * resources, prevent unsafe aliases, map the exact snapshots at their declared
 * VAs, and retain snapshots, allocations and VM mappings through retirement. */
int opengpu_hw_tessellation_async(struct opengpu_device *gpu,
                                  const struct opengpu_tessellation_descriptors *descriptors,
                                  u32 descriptor_va, u64 descriptor_limit,
                                  const struct opengpu_buffer *const *snapshots,
                                  unsigned int snapshot_count,
                                  const struct opengpu_tessellation_scope *scope,
                                  const struct opengpu_vm *vm,
                                  struct dma_fence **fence);
/* Only the protected kernel producer may call this after rebuilding all GNJ,
 * GNF, GND and GFS links from retained source plans. The opaque owner remains
 * alive through completion POP, all translation/memory drain and revocation. */
int opengpu_hw_native_binned_async(struct opengpu_device *gpu,
    struct opengpu_private_snapshot *owner,
    const struct opengpu_render_context *context, u32 job_segment,
    struct dma_fence **fence);
/* Return the render fence after the feedback checkpoint is acknowledged and
 * evicted. On error the caller's checkpoint remains intact. */
int opengpu_hw_native_binned_feedback(struct opengpu_device *gpu,
    struct opengpu_private_snapshot *owner, const struct opengpu_render_context *context,
    u32 job_segment, struct opengpu_joint_feedback_draw *feedback, struct dma_fence **fence);
int opengpu_hw_protected_tessellation_joint_profile(const struct opengpu_device *gpu,
    struct opengpu_protected_tessellation_joint_profile *profile);
/* A protected joint job retains its owner through retirement and its report
 * storage through the returned execution fence. Scope is kernel-authorized. */
int opengpu_hw_protected_tessellation_joint_async(struct opengpu_device *gpu,
    struct opengpu_private_snapshot *owner, const struct opengpu_render_context *context,
    u32 job_segment, const struct opengpu_tessellation_scope *scope,
    struct opengpu_tessellation_joint_completion *completion, struct dma_fence **fence);
int opengpu_hw_protected_tessellation_joint_geometry_profile(const struct opengpu_device *gpu,
    struct opengpu_protected_tessellation_joint_geometry_profile *profile);
int opengpu_hw_protected_tessellation_joint_geometry_async(struct opengpu_device *gpu,
    struct opengpu_private_snapshot *owner, const struct opengpu_render_context *context,
    u32 job_segment, struct opengpu_tessellation_joint_geometry_completion *completion,
    struct dma_fence **fence);
/* Return the real geometry fence after GTF1 has acknowledged the new
 * checkpoint and evicted its owner. Errors preserve the supplied checkpoint. */
int opengpu_hw_protected_tessellation_joint_geometry_feedback(struct opengpu_device *gpu,
    struct opengpu_private_snapshot *owner, const struct opengpu_render_context *context,
    u32 job_segment, struct opengpu_tessellation_joint_geometry_completion *completion,
    struct opengpu_joint_feedback_draw *feedback, struct dma_fence **fence);
/* Queue a trusted one-work-item kernel beside protected geometry, under the
 * same VM. Keep both owners through retirement. If only the first doorbell
 * is accepted, the compute fence completes with -EBUSY. */
int opengpu_hw_protected_tessellation_joint_geometry_pair_async(struct opengpu_device *gpu,
    struct opengpu_private_snapshot *owner, const struct opengpu_render_context *context,
    u32 job_segment, struct opengpu_tessellation_joint_geometry_completion *completion,
    const struct opengpu_private_compute *compute,
    struct dma_fence **geometry_fence, struct dma_fence **compute_fence);
void opengpu_hw_abort(struct opengpu_device *gpu, int error);
void opengpu_hw_progress_tick(struct opengpu_device *gpu);
int opengpu_hw_fence_wait(struct opengpu_device *gpu, struct dma_fence *fence,
                          unsigned int timeout_ms, bool interruptible);
void opengpu_hw_get_fault(struct opengpu_device *gpu,
                          struct opengpu_fault_snapshot *fault);
int opengpu_hw_clear(struct opengpu_device *gpu, u32 base, u32 bytes,
                     u32 pattern);
int opengpu_hw_blit(struct opengpu_device *gpu, u32 source, u32 destination,
                    u32 bytes);
int opengpu_hw_strided_blit(struct opengpu_device *gpu, u32 source,
                            u32 destination, u32 width, u32 height,
                            u32 source_stride, u32 destination_stride);
/* The optional `vm` selects the address space a submission runs in.  NULL (or
 * a disabled VM) means the driver's global ASID-0 identity map.  The switch is
 * programmed inside the hardware submit lock, so it cannot race another
 * submission; all mappings are global, so it needs no TLB flush. */
int opengpu_hw_clear_async(struct opengpu_device *gpu, u32 base, u32 bytes,
                           u32 pattern,
                           const struct opengpu_command_events *events,
                           const struct opengpu_vm *vm,
                           struct dma_fence **fence);
int opengpu_hw_blit_async(struct opengpu_device *gpu, u32 source,
                          u32 destination, u32 bytes,
                          const struct opengpu_command_events *events,
                          const struct opengpu_vm *vm,
                          struct dma_fence **fence);
int opengpu_hw_strided_blit_async(struct opengpu_device *gpu, u32 source,
                                  u32 destination, u32 width, u32 height,
                                  u32 source_stride,
                                  u32 destination_stride,
                                  const struct opengpu_command_events *events,
                                  const struct opengpu_vm *vm,
                                  struct dma_fence **fence);
int opengpu_hw_resolve_async(struct opengpu_device *gpu, u32 source,
                             u32 destination, u32 width, u32 height,
                             u32 source_stride, u32 destination_stride,
                             u32 sample_mode,
                             const struct opengpu_command_events *events,
                             const struct opengpu_vm *vm,
                             u32 invalidate_phys,
                             struct dma_fence **fence);
int opengpu_hw_invalidate_sync(struct opengpu_device *gpu, u32 address,
                               u32 bytes, bool interruptible);
int opengpu_hw_invalidate_async(struct opengpu_device *gpu, u32 address,
                                u32 bytes,
                                const struct opengpu_command_events *events,
                                const struct opengpu_vm *vm,
                                struct dma_fence **fence);
int opengpu_hw_enable_mmu(struct opengpu_device *gpu, dma_addr_t root_table);
/* Program both CU `satp` registers with `root_table` and `asid`, without a
 * TLB flush.  The caller quiesces execution and shoots down a recycled ASID. */
int opengpu_hw_set_satp(struct opengpu_device *gpu, dma_addr_t root_table,
                        u32 asid);
/* Switch the active address space outside a submission: quiesce, then set
 * `satp`.  `vm == NULL` restores the global ASID-0 identity map. */
int opengpu_hw_activate_vm(struct opengpu_device *gpu,
                           const struct opengpu_vm *vm);
/* Both submit_lock and MMU lock held; caller has proved execution idle. */
int opengpu_hw_disable_mmu_locked(struct opengpu_device *gpu);
int opengpu_hw_flush_tlbs(struct opengpu_device *gpu);
/* Scoped shootdown: drop only the entries for one ASID or one VPN.  Global
 * mappings and other address spaces stay warm in the CU TLBs and the three
 * graphics word clients alike. */
int opengpu_hw_flush_tlb_asid(struct opengpu_device *gpu, u32 asid);
int opengpu_hw_flush_tlb_vpn(struct opengpu_device *gpu, u32 vpn);
/* Caller holds submit_lock until its page-table update and flush finish. */
int opengpu_hw_wait_idle_locked(struct opengpu_device *gpu);
/* Internal GTF1 transport. A successful wait has matched the IRQ command
 * identity and exact acknowledgement flags and popped the completion slot. */
int opengpu_hw_feedback_submit_locked(struct opengpu_device *gpu, const struct opengpu_vm *vm,
    const struct opengpu_feedback_command *command, bool *accepted);
int opengpu_hw_feedback_recover_locked(struct opengpu_device *gpu);
struct opengpu_visibility_command {
    dma_addr_t address;
    u32 context, cookie, target;
};
int opengpu_hw_visibility_query_locked(struct opengpu_device *gpu, const struct opengpu_vm *vm,
    const struct opengpu_visibility_command *command, u32 opcode, bool *submitted, u32 *root);
/* Internal physical cache operation; caller owns submit_lock and the exact
 * retained backing. Waits for real invalidate completion before returning. */
int opengpu_hw_invalidate_buffer_locked(struct opengpu_device *gpu,
    const struct opengpu_buffer *buffer);
/* Returns with submit_lock held; waits without that lock for previous private
 * snapshot retirement. The new private publisher seals its first lease here. */
int opengpu_hw_snapshot_submission_lock(struct opengpu_device *gpu);
int opengpu_hw_wait_idle(struct opengpu_device *gpu);

int opengpu_mmu_init(struct opengpu_device *gpu);
/* Failure retains global tables and wedges the device; do not free backing. */
int opengpu_mmu_fini(struct opengpu_device *gpu);
int opengpu_mmu_set_range_policy(struct opengpu_device *gpu, dma_addr_t base,
                                 size_t size, u32 policy);
/* Per-VM root tables. Create allocates an ASID and an empty root table;
 * activate switches both CU `satp` registers to it;
 * destroy evicts its TLB entries and releases it. */
int opengpu_mmu_vm_create(struct opengpu_device *gpu, struct opengpu_vm *vm);
int opengpu_mmu_vm_activate(struct opengpu_device *gpu,
                            const struct opengpu_vm *vm);
/* Map `size` bytes of 4 KiB-aligned VA (`va`) to PA (`pa`) in this VM's private
 * address space with `policy`.  Mapped leaves are non-global, so only this
 * VM's ASID resolves them, and an ASID-scoped flush drops prior translations.
 * Untouched pages remain unmapped. */
int opengpu_mmu_vm_map(struct opengpu_device *gpu, struct opengpu_vm *vm,
                       dma_addr_t va, dma_addr_t pa, size_t size, u32 policy);
/* Snapshot pages are read-only and non-executable; lengths and addresses are
 * page aligned and existing mappings are never replaced. Verification requires
 * submit_lock and detects writable aliases within this VM. Bare mode verifies
 * identity only. */
int opengpu_mmu_vm_map_snapshot(struct opengpu_device *gpu, struct opengpu_vm *vm,
                                dma_addr_t va, dma_addr_t pa, size_t size, u32 policy);
/* Reserve a complete kernel-owned VA envelope before mapping individual
 * RO/RW resource segments. Unmapped gaps remain unavailable to every ordinary
 * map/unmap; only this exact node authorizes changes. All segments must be
 * unmapped and hardware drained before release. This does not freeze GEM bytes. */
int opengpu_mmu_vm_reserve(struct opengpu_device *gpu,struct opengpu_vm *vm,
    size_t size,struct opengpu_vm_reservation *reservation);
int opengpu_mmu_vm_map_reserved(struct opengpu_device *gpu,
    struct opengpu_vm_reservation *reservation,size_t offset,dma_addr_t pa,
    size_t size,u32 policy,bool writable);
int opengpu_mmu_vm_unmap_reserved(struct opengpu_device *gpu,
    struct opengpu_vm_reservation *reservation,size_t offset,size_t size);
int opengpu_mmu_vm_release_reservation(struct opengpu_device *gpu,
    struct opengpu_vm_reservation *reservation);
int opengpu_mmu_vm_verify_reserved_locked(struct opengpu_device *gpu,
    const struct opengpu_vm_reservation *reservation, size_t offset,
    dma_addr_t pa, size_t size, u32 policy, bool writable);
/* Find a free range across the complete private 32-bit VA space and map under
 * the same submit/MMU lock transaction. No fixed command-slot/count limit. The
 * result is unchanged on failure, including allocation and shootdown rollback. */
int opengpu_mmu_vm_map_snapshot_anywhere(struct opengpu_device *gpu,
    struct opengpu_vm *vm, dma_addr_t pa, size_t size, u32 policy, dma_addr_t *va);
int opengpu_mmu_verify_snapshot_locked(struct opengpu_device *gpu,
                                       const struct opengpu_vm *vm,
                                       dma_addr_t va, dma_addr_t pa, size_t size);
/* GTF1 has one kernel-owned page with a sole owner RW/NX mapping. */
int opengpu_mmu_vm_map_feedback_anywhere(struct opengpu_device *gpu,
    struct opengpu_vm *vm, dma_addr_t pa, dma_addr_t *va);
int opengpu_mmu_verify_feedback_locked(struct opengpu_device *gpu,
    const struct opengpu_vm *vm, dma_addr_t va, dma_addr_t pa);
/* Acquire/release under submit_lock. Both wait for hardware idle before
 * examining all registered VMs. Acquire precedes publication; release follows
 * every mapping's successful revocation. Failures retain the active lease.
 * These APIs alone do not revoke arbitrary caller CPU mappings: only private,
 * unexported producer allocations may be sealed. */
int opengpu_mmu_snapshot_acquire_locked(struct opengpu_device *gpu,
    struct opengpu_snapshot_lease *lease, const struct opengpu_vm *owner,
    dma_addr_t base, size_t size);
int opengpu_mmu_code_snapshot_acquire_locked(struct opengpu_device *gpu,
    struct opengpu_snapshot_lease *lease, const struct opengpu_vm *owner,
    dma_addr_t base, size_t size);
int opengpu_mmu_feedback_acquire_locked(struct opengpu_device *gpu,
    struct opengpu_snapshot_lease *lease, const struct opengpu_vm *owner, dma_addr_t base);
int opengpu_mmu_snapshot_release_locked(struct opengpu_device *gpu,
    struct opengpu_snapshot_lease *lease);
int opengpu_mmu_snapshot_unmap(struct opengpu_device *gpu,
    struct opengpu_snapshot_lease *lease);
/* Immutable executable snapshots require a private VM, R+X without W, exact
 * backing and no writable alias. They never replace an existing mapping. */
int opengpu_mmu_vm_map_code_snapshot(struct opengpu_device *gpu, struct opengpu_vm *vm,
                                     dma_addr_t va, dma_addr_t pa, size_t size, u32 policy);
int opengpu_mmu_vm_map_code_snapshot_anywhere(struct opengpu_device *gpu,
    struct opengpu_vm *vm, dma_addr_t pa, size_t size, u32 policy, dma_addr_t *va);
int opengpu_mmu_verify_code_snapshot_locked(struct opengpu_device *gpu,
                                            const struct opengpu_vm *vm,
                                            dma_addr_t va, dma_addr_t pa, size_t size);
int opengpu_mmu_vm_replace(struct opengpu_device *gpu, struct opengpu_vm *vm,
                           dma_addr_t va, dma_addr_t pa, size_t size, u32 policy,
                           dma_addr_t old_va, size_t old_size);
int opengpu_mmu_vm_unmap(struct opengpu_device *gpu, struct opengpu_vm *vm,
                         dma_addr_t va, size_t size);
/* Failure retains the linked VM, PTs and ASID. Keep its containing context
 * and original backing alive; destruction cannot be treated as successful. */
int opengpu_mmu_vm_destroy(struct opengpu_device *gpu, struct opengpu_vm *vm);
int opengpu_hw_compute_async(struct opengpu_device *gpu,
                             const struct opengpu_kernel_launch *launch,
                             const struct opengpu_buffer *shader,
                             const struct opengpu_buffer *texture_records,
                             const struct opengpu_buffer *storage_records,
                             const struct opengpu_buffer *image_records,
                             const struct opengpu_buffer *counter_records,
                             const struct opengpu_buffer *uniform_snapshot,
                             const struct opengpu_buffer *indirect_snapshot,
                             const struct opengpu_command_events *events,
                             const struct opengpu_vm *vm,
                             struct dma_fence **fence);
int opengpu_hw_display_commit(struct opengpu_device *gpu,
                              const struct opengpu_scanout *scanout);
/* Program SCANOUT_PERIOD / CONTROL.VBLANK_EN when GPU_CAP_HW_VBLANK is set. */
int opengpu_hw_vblank_enable(struct opengpu_device *gpu, bool enable);

int opengpu_buffer_alloc(struct opengpu_device *gpu,
                         struct opengpu_buffer *buffer, size_t size);
void opengpu_buffer_free(struct opengpu_device *gpu,
                         struct opengpu_buffer *buffer);

int opengpu_compute_init(struct opengpu_device *gpu);
void opengpu_compute_fini(struct opengpu_device *gpu);
int opengpu_compute_drm_ioctl(struct drm_device *drm, void *data,
                              struct drm_file *file);
int opengpu_compute_drm_open(struct drm_device *drm, struct drm_file *file);
void opengpu_compute_drm_postclose(struct drm_device *drm,
                                   struct drm_file *file);
int opengpu_compute_context_create_ioctl(struct drm_device *drm, void *data,
                                         struct drm_file *file);
int opengpu_native_binned_ioctl(struct drm_device *drm, void *data, struct drm_file *file);
int opengpu_protected_tessellation_joint_ioctl(struct drm_device *drm, void *data,
                                              struct drm_file *file);
int opengpu_protected_tessellation_joint_geometry_ioctl(struct drm_device *drm, void *data,
                                                       struct drm_file *file);
int opengpu_joint_feedback_ioctl(struct drm_device *drm, void *data, struct drm_file *file);
int opengpu_visibility_query_ioctl(struct drm_device *drm, void *data, struct drm_file *file);
int opengpu_compute_get_param_ioctl(struct drm_device *drm, void *data,
                                    struct drm_file *file);
int opengpu_compute_get_fault_ioctl(struct drm_device *drm, void *data,
                                    struct drm_file *file);
int opengpu_compute_query_ioctl(struct drm_device *drm, void *data,
                                struct drm_file *file);
int opengpu_compute_context_destroy_ioctl(struct drm_device *drm, void *data,
                                          struct drm_file *file);
int opengpu_compute_fault_ioctl(struct drm_device *drm, void *data, struct drm_file *file);
int opengpu_compute_context_reset_ioctl(struct drm_device *drm, void *data, struct drm_file *file);
int opengpu_compute_resource_bind_ioctl(struct drm_device *drm, void *data,
                                        struct drm_file *file);
int opengpu_compute_resource_unbind_ioctl(struct drm_device *drm, void *data,
                                          struct drm_file *file);
int opengpu_compute_blit_ioctl(struct drm_device *drm, void *data,
                               struct drm_file *file);
int opengpu_compute_fill_ioctl(struct drm_device *drm, void *data,
                               struct drm_file *file);
int opengpu_compute_strided_blit_ioctl(struct drm_device *drm, void *data,
                                       struct drm_file *file);
int opengpu_compute_resolve_ioctl(struct drm_device *drm, void *data,
                                  struct drm_file *file);
int opengpu_compute_invalidate_ioctl(struct drm_device *drm, void *data,
                                     struct drm_file *file);
int opengpu_compute_launch_ioctl(struct drm_device *drm, void *data,
                                 struct drm_file *file);
int opengpu_compute_textures_ioctl(struct drm_device *drm, void *data,
                                   struct drm_file *file);

int opengpu_compute_storage_ioctl(struct drm_device *drm, void *data,
                                  struct drm_file *file);

int opengpu_compute_resources_ioctl(struct drm_device *drm, void *data,
                                    struct drm_file *file);
int opengpu_compute_images_ioctl(struct drm_device *drm, void *data,
                                 struct drm_file *file);
int opengpu_compute_counter_resources_ioctl(struct drm_device *drm, void *data,
                                            struct drm_file *file);
int opengpu_compute_uniform_resources_ioctl(struct drm_device *drm, void *data,
                                            struct drm_file *file);
int opengpu_compute_counter_source_resources_ioctl(struct drm_device *drm, void *data,
                                                   struct drm_file *file);
int opengpu_compute_indirect_resources_ioctl(struct drm_device *drm, void *data,
                                             struct drm_file *file);
int opengpu_compute_image_resources_ioctl(struct drm_device *drm, void *data,
                                          struct drm_file *file);
int opengpu_compute_textured_images_ioctl(struct drm_device *drm, void *data,
                                          struct drm_file *file);

int opengpu_display_init(struct opengpu_device *gpu);
void opengpu_display_fini(struct opengpu_device *gpu);
void opengpu_display_handle_vblank(struct opengpu_device *gpu);

#endif /* OPENGPU_DEVICE_H */
