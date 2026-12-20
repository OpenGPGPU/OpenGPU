/* Production unified submit, with mock MMIO, VM and fence primitives. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include "opengpu_atomic_counter_command.h"
#include "opengpu_compute_texture_command.h"
#include "opengpu_compute_uniform_command.h"
#include "opengpu_storage_command.h"
#include "opengpu_shader_image_command.h"
typedef uint64_t u64;
#define GFP_KERNEL 0
#define READ_ONCE(v) (v)
#define lower_32_bits(v) ((u32)(v))
#define spin_lock_irqsave(lock, flags) do { (void)(lock); (flags) = 0; } while (0)
#define spin_unlock_irqrestore(lock, flags) do { (void)(lock); (void)(flags); } while (0)
struct dma_fence { int unused; };
struct opengpu_fence { struct dma_fence base; };
struct opengpu_vm { bool enabled; u64 owner_cookie; };
struct opengpu_kernel_launch { bool buffer_bounds; u32 indirect_base,indirect_bytes,indirect_offset;
    u64 kernel_pc, kernarg; u32 grid[3], local[3]; bool texture_enabled, indirect_enabled;
    struct opengpu_compute_texture_command_context texture;
    bool storage_enabled; struct opengpu_storage_command_context storage;
    bool image_enabled; struct opengpu_image_command_context image;
    bool counter_enabled; struct opengpu_atomic_counter_command_context counter;
    bool uniform_enabled; struct opengpu_compute_uniform_command_context uniform;
};
struct opengpu_command_events { u32 flags, wait_event, signal_event; };
#include "opengpu_tessellation_joint_host.h"
struct opengpu_device {
    struct { bool compute_texture_transport, compute_storage_transport, compute_image_transport, compute_counter_transport, compute_uniform_transport, compute_indirect_transport, wedged, reset_pending;
        u32 capabilities, compute_resource_flags;
        bool tessellation_transport, tessellation_feedback_transport;
        u32 tessellation_engines;
        struct dma_fence *unified_fence, *companion_fence, *active_fence;
        u32 companion_command_id;
        bool unified_pair;
        struct opengpu_tessellation_joint_completion *joint_pending_completion;
        struct opengpu_private_snapshot *feedback_owner;
        struct opengpu_protected_tessellation_joint_geometry_profile joint_geometry;
        struct opengpu_tessellation_joint_geometry_completion *joint_geometry_pending_completion;
        u32 joint_geometry_context,joint_geometry_pass,joint_geometry_generation;
        u32 native_context,native_pass,native_generation;
        u32 aborting, unified_command_id, unified_opcode, unified_completion_delay_ms;
        u64 unified_expected_bytes, unified_owner_cookie, fence_context, fence_seqno; int fence_lock, submit_lock;
    } hw;
    u32 regs[1024], texture_writes, storage_writes, image_writes, counter_writes, uniform_writes, kicks, captured[5], captured_storage[7], captured_image[7], captured_counter[7], captured_uniform[8];
    bool activated;
    int idle_error, idle_calls;
};
static const int opengpu_fence_ops;
static void *kzalloc(size_t n, int flags) { (void)flags; return calloc(1, n); }
static void dma_fence_init(struct dma_fence *f, const int *o, int *l, u64 c, u64 s)
{ (void)f; (void)o; (void)l; (void)c; (void)s; }
static struct dma_fence *dma_fence_get(struct dma_fence *f) { return f; }
static void dma_fence_put(struct dma_fence *f) { free(f); }
static u64 dma_fence_context_alloc(unsigned count) { assert(count == 1); return 2; }
static void dma_fence_set_error(struct dma_fence *f, int error) { (void)f; (void)error; assert(0); }
static void dma_fence_signal_locked(struct dma_fence *f) { (void)f; assert(0); }
#define OPENGPU_DRAW_WAIT_MS 30000u
#define OPENGPU_HW_POLL_INTERVAL_MS 5u
#define system_dfl_wq NULL
#define msecs_to_jiffies(ms) (ms)
#define mod_delayed_work(q, w, t) do { assert(0); } while (0)
static int opengpu_hw_unified_quiesce_timeout(struct opengpu_device *g) { (void)g; return 0; }
static int opengpu_hw_wait_idle_locked(struct opengpu_device *g)
{ g->idle_calls++; return g->idle_error; }
static int opengpu_hw_activate_vm_locked(struct opengpu_device *g, const struct opengpu_vm *v)
{ (void)v; g->activated = true; return 0; }
static u32 opengpu_reg_read(struct opengpu_device *g, u32 a) { return g->regs[a / 4]; }
static void opengpu_reg_write(struct opengpu_device *g, u32 a, u32 v)
{ assert(g->activated); g->regs[a / 4] = v; if (a >= 0x480 && a < 0x494) g->texture_writes++; if (a >= 0x420 && a < 0x43c) g->storage_writes++; if (a >= 0x3e0 && a < 0x3fc) g->image_writes++; if (a >= 0x4a0 && a < 0x4bc) g->counter_writes++; if (a >= 0x440 && a < 0x460) g->uniform_writes++; }
static void opengpu_mmio_write_callback(void *g, u32 a, u32 v) { opengpu_reg_write(g, a, v); }
static u32 opengpu_next_job_id(struct opengpu_device *g) { (void)g; return 9; }
static void opengpu_hw_unified_kick(struct opengpu_device *g, struct dma_fence *f)
{ (void)f; for (u32 i = 0; i < 5; ++i) g->captured[i] = g->regs[(0x480 / 4) + i]; for (u32 i = 0; i < 7; ++i) { g->captured_storage[i] = g->regs[(0x420 / 4) + i]; g->captured_image[i] = g->regs[(0x3e0 / 4) + i]; g->captured_counter[i] = g->regs[(0x4a0 / 4) + i]; } for(u32 i=0;i<8;++i)g->captured_uniform[i]=g->regs[0x440/4+i]; g->kicks++; }
#include "submit_under_test.inc"
static int submit(struct opengpu_device *g, const struct opengpu_kernel_launch *launch, u32 opcode)
{
    struct dma_fence *f = NULL;
    int ret = opengpu_hw_unified_submit_locked(g, launch, NULL, opcode,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, NULL, 0, NULL, &f);
    if (!ret) { assert(f == g->hw.unified_fence); dma_fence_put(f); g->hw.unified_fence = NULL; }
    else assert(!f);
    return ret;
}
int main(void)
{
    struct opengpu_device g = {0};
    struct opengpu_kernel_launch l = { .texture_enabled = true,
        .texture = { .version = 1, .root = 0x1000, .context = 7, .pass = 11, .generation = 13 } };
    g.regs[GPU_REG_UCMD_STATUS / 4] = GPU_UCMD_STATUS_READY;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EINVAL && !g.kicks && !g.texture_writes);
    g.hw.compute_texture_transport = true; l.texture.root++;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EINVAL && !g.kicks && !g.texture_writes);
    l.texture.root--;
    assert(submit(&g, &l, GPU_UCMD_OP_INVALIDATE) == -EINVAL && !g.kicks && !g.texture_writes);
    g.hw.reset_pending = true;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EBUSY && !g.kicks && !g.texture_writes);
    g.hw.reset_pending = false;
    g.idle_error = -ETIMEDOUT;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -ETIMEDOUT);
    assert(g.idle_calls == 1 && !g.activated && !g.kicks && !g.texture_writes);
    g.idle_error = 0;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == 0);
    assert(g.kicks == 1 && g.texture_writes == 5 && g.captured[0] == 0x101);
    assert(g.captured[1] == 0x1000 && g.captured[2] == 7 && g.captured[3] == 11 && g.captured[4] == 13);
    l.texture.context = 42;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == 0 && g.captured[2] == 42);
    assert(submit(&g, NULL, GPU_UCMD_OP_KERNEL) == 0 && g.captured[0] == 0);
    assert(g.kicks == 3 && g.texture_writes == 11);
    g.hw.compute_texture_transport = false;
    assert(submit(&g, NULL, GPU_UCMD_OP_KERNEL) == 0 && g.texture_writes == 11);

    l.texture_enabled = false;
    l.storage_enabled = true;
    l.storage = (struct opengpu_storage_command_context) {
        .version = 1, .base = 0x2000, .limit = 0x2100,
        .context = 7, .pass = 11, .generation = 13,
    };
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EINVAL && !g.storage_writes);
    g.hw.compute_storage_transport = true;
    l.storage.base++;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EINVAL && !g.storage_writes);
    l.storage.base--;
    assert(submit(&g, &l, GPU_UCMD_OP_INVALIDATE) == -EINVAL && !g.storage_writes);
    g.hw.reset_pending = true;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EBUSY && !g.storage_writes);
    g.hw.reset_pending = false;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == 0);
    assert(g.storage_writes == 7 && g.captured_storage[0] == 0x101);
    assert(g.captured_storage[1] == 0x2000 && g.captured_storage[2] == 0x2100);
    assert(g.captured_storage[3] == 0 && g.captured_storage[4] == 7);
    assert(g.captured_storage[5] == 11 && g.captured_storage[6] == 13);
    assert(submit(&g, NULL, GPU_UCMD_OP_KERNEL) == 0);
    assert(g.storage_writes == 8 && g.captured_storage[0] == 0);
    g.hw.compute_storage_transport = false;
    assert(submit(&g, NULL, GPU_UCMD_OP_KERNEL) == 0 && g.storage_writes == 8);

    l.storage_enabled = false;
    l.image_enabled = true;
    l.image = (struct opengpu_image_command_context) {
        .version = 1, .base = 0x3000, .limit = 0x3100,
        .context = 17, .pass = 19, .generation = 23,
    };
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EINVAL && !g.image_writes);
    g.hw.compute_image_transport = true;
    l.image.limit--;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EINVAL && !g.image_writes);
    l.image.limit++;
    assert(submit(&g, &l, GPU_UCMD_OP_INVALIDATE) == -EINVAL && !g.image_writes);
    g.hw.reset_pending = true;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EBUSY && !g.image_writes);
    g.hw.reset_pending = false;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == 0);
    assert(g.image_writes == 7 && g.captured_image[0] == 0x101);
    assert(g.captured_image[1] == 0x3000 && g.captured_image[2] == 0x3100);
    assert(g.captured_image[3] == 0 && g.captured_image[4] == 17);
    assert(g.captured_image[5] == 19 && g.captured_image[6] == 23);
    assert(submit(&g, NULL, GPU_UCMD_OP_KERNEL) == 0);
    assert(g.image_writes == 8 && g.captured_image[0] == 0);
    g.hw.compute_image_transport = false;
    assert(submit(&g, NULL, GPU_UCMD_OP_KERNEL) == 0 && g.image_writes == 8);
    l.image_enabled = false;
    l.counter_enabled = true;
    l.counter = (struct opengpu_atomic_counter_command_context) {
        .version = 1, .base = 0x4000, .limit = 0x4040,
        .context = 31, .pass = 37, .generation = 41,
    };
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EINVAL && !g.counter_writes);
    g.hw.compute_counter_transport = true;
    l.counter.limit--;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EINVAL && !g.counter_writes);
    l.counter.limit++;
    assert(submit(&g, &l, GPU_UCMD_OP_INVALIDATE) == -EINVAL && !g.counter_writes);
    g.hw.reset_pending = true;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == -EBUSY && !g.counter_writes);
    g.hw.reset_pending = false;
    assert(submit(&g, &l, GPU_UCMD_OP_KERNEL) == 0);
    assert(g.counter_writes == 7 && g.captured_counter[0] == 0x101);
    assert(g.captured_counter[1] == 0x4000 && g.captured_counter[2] == 0x4040);
    assert(g.captured_counter[3] == 0 && g.captured_counter[4] == 31);
    assert(g.captured_counter[5] == 37 && g.captured_counter[6] == 41);
    assert(submit(&g, NULL, GPU_UCMD_OP_INVALIDATE) == 0);
    assert(g.counter_writes == 8 && g.captured_counter[0] == 0);
    g.hw.compute_counter_transport = false;
    assert(submit(&g, NULL, GPU_UCMD_OP_KERNEL) == 0 && g.counter_writes == 8);
    l.counter_enabled=false;l.uniform_enabled=true;
    l.uniform=(struct opengpu_compute_uniform_command_context){.version=1,.root=0x5000,
        .context=43,.pass=47,.generation=53,.private_base=0x6000,.private_limit=0x7000};
    assert(submit(&g,&l,GPU_UCMD_OP_KERNEL)==-EINVAL&&!g.uniform_writes);
    g.hw.compute_uniform_transport=true;
    assert(submit(&g,&l,GPU_UCMD_OP_KERNEL)==-EINVAL&&!g.uniform_writes);
    g.hw.capabilities=GPU_CAP_PROTECTED_VM_STATE;
    assert(submit(&g,&l,GPU_UCMD_OP_INVALIDATE)==-EINVAL&&!g.uniform_writes);
    assert(submit(&g,&l,GPU_UCMD_OP_KERNEL)==0&&g.uniform_writes==8);
    assert(g.captured_uniform[0]==0x101&&g.captured_uniform[1]==0x5000&&g.captured_uniform[2]==43);
    assert(g.captured_uniform[3]==47&&g.captured_uniform[4]==53&&g.captured_uniform[5]==0x6000);
    assert(g.captured_uniform[6]==0x7000&&g.captured_uniform[7]==0);
    l.uniform.private_limit=(1ULL<<32)+1;
    assert(submit(&g,&l,GPU_UCMD_OP_KERNEL)==-EINVAL&&g.uniform_writes==8);
    assert(submit(&g,NULL,GPU_UCMD_OP_INVALIDATE)==0&&g.uniform_writes==9&&g.captured_uniform[0]==0);
    g.hw.compute_uniform_transport=false;
    assert(submit(&g,NULL,GPU_UCMD_OP_KERNEL)==0&&g.uniform_writes==9);

    /* Every publisher, then the same descriptors in strict mode. */
    l.uniform.private_limit=0x7000;
    l.buffer_bounds=l.storage_enabled=l.counter_enabled=true;
    g.hw.compute_storage_transport=g.hw.compute_counter_transport=g.hw.compute_uniform_transport=true;
    g.hw.capabilities|=GPU_CAP_UNIFIED_COMMANDS;
    g.hw.compute_resource_flags=OPENGPU_COMPUTE_RESOURCE_STORAGE_COMMANDS |
        OPENGPU_COMPUTE_RESOURCE_ATOMIC_COUNTER_COMMANDS | OPENGPU_COMPUTE_RESOURCE_UNIFORM_COMMANDS;
    unsigned kicks=g.kicks, sw=g.storage_writes, cw=g.counter_writes, uw=g.uniform_writes;
    assert(submit(&g,&l,GPU_UCMD_OP_KERNEL)==-EINVAL);
    g.hw.compute_resource_flags|=OPENGPU_COMPUTE_RESOURCE_BUFFER_BOUNDS_V1;
    l.storage.version=2;
    assert(submit(&g,&l,GPU_UCMD_OP_KERNEL)==-EINVAL);
    l.storage.version=1;
    assert(g.kicks==kicks&&g.storage_writes==sw&&g.counter_writes==cw&&g.uniform_writes==uw);
    assert(!submit(&g,&l,GPU_UCMD_OP_KERNEL));
    assert(g.captured_storage[0]==0x201&&g.captured_counter[0]==0x201&&g.captured_uniform[0]==0x501);
    assert(l.storage.version==1&&l.counter.version==1&&l.uniform.version==1);
    l.buffer_bounds=false;
    assert(!submit(&g,&l,GPU_UCMD_OP_KERNEL));
    assert(g.captured_storage[0]==0x101&&g.captured_counter[0]==0x101&&g.captured_uniform[0]==0x101);
    l.storage_enabled=l.counter_enabled=l.uniform_enabled=false;
    l.buffer_bounds=true;
    assert(submit(&g,&l,GPU_UCMD_OP_KERNEL)==-EINVAL&&g.kicks==kicks+2);
    return 0;
}
