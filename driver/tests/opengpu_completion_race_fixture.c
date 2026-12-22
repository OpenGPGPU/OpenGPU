#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "opengpu_tessellation_completion.h"
#include "opengpu_tessellation_joint_host.h"
#include "opengpu_native_completion.h"
#include "gpu_abi.h"
#include "opengpu_drm.h"
#include "opengpu_unified_completion.h"
typedef uint64_t u64;
#define OPENGPU_DRAW_WAIT_MS 100u
#define OPENGPU_HW_POLL_INTERVAL_MS 1u
static _Thread_local bool pause_at_lock;
static atomic_bool callback_entered, resume_callback;
static void fixture_lock(pthread_mutex_t *lock)
{
    if (pause_at_lock) {
        pause_at_lock = false;
        atomic_store(&callback_entered, true);
        while (!atomic_load(&resume_callback))
            sched_yield();
    }
    pthread_mutex_lock(lock);
}
#define spin_lock_irqsave(lock,flags) do { (flags)=0; fixture_lock(lock); } while (0)
#define spin_unlock_irqrestore(lock,flags) do { (void)(flags); pthread_mutex_unlock(lock); } while (0)
#define container_of(p,t,m) ((t *)((char *)(p)-offsetof(t,m)))
#define to_delayed_work(w) (w)
#include "snapshot.inc"
#define WRITE_ONCE(field, value) ((field) = (value))
#define dev_info(...) ((void)0)
#define dev_err(...) ((void)0)
struct dma_fence { int signals, error, puts; };
struct work_struct { int unused; };
struct opengpu_vm {
    struct opengpu_vm *reset_next;
    u64 owner_cookie;
    u32 reset_status;
    bool reset_lost;
};
struct opengpu_hw {
    u32 capabilities;
    pthread_mutex_t fence_lock;
    unsigned long long regs_size;
    struct dma_fence *unified_fence, *companion_fence, *active_fence;
    u32 companion_command_id;
    bool unified_pair, fault_history;
    u32 unified_command_id, unified_opcode;
    u32 unified_completion_delay_ms, active_completion_delay_ms;
    unsigned int aborting;
    bool reset_pending, wedged;
    u64 reset_owner_cookie;
    u32 reset_command_id, reset_opcode;
    int reset_work;
    struct opengpu_vm *reset_contexts;
    u64 unified_expected_bytes, unified_owner_cookie;
    void *native_pending_owner;
    struct opengpu_tessellation_joint_completion *joint_pending_completion;
    struct opengpu_tessellation_joint_geometry_completion *joint_geometry_pending_completion;
    u32 joint_geometry_context, joint_geometry_pass, joint_geometry_generation;
    struct { bool available; } native_sources;
    u32 native_context, native_pass, native_generation;
    struct opengpu_fault_snapshot last_fault;
    int timeout_work, completion_work, poll_work;
};
struct opengpu_device {
    struct opengpu_hw hw;
    void *dev;
    atomic_int slot, pops, reads_after_pop, status_observers, doorbells, resets;
    u32 completion_override;
    u32 discovery, magic, history_status, history_completion;
    u64 history_bytes, history_cycles;
    unsigned history_pops, history_reads;
    bool stuck_history;
    u64 completion_data;
    bool reset_busy, irq_enabled;
    u32 words[12], native_words[12];
    unsigned native_reads;
    u32 joint_words[16], joint_profile[4];
    unsigned joint_reads, joint_profile_reads;
    u32 geometry_words[46], geometry_padding[4];
    unsigned geometry_reads, geometry_padding_reads;
};

static u32 geometry_address(unsigned word)
{
    return word < 12 ? 0x180u + 4u * word :
        word < 16 ? 0x540u + 4u * (word - 12u) : 0x560u + 4u * (word - 16u);
}

static u32 opengpu_reg_read(struct opengpu_device *g, u32 reg)
{
    if (reg == GPU_REG_UCMD_COMPLETION_POP)
        return g->discovery;
    if (reg >= GPU_REG_UCMD_FAULT_MAGIC && reg <= GPU_REG_UCMD_FAULT_TIME_HI) {
        ++g->history_reads;
        if (reg == GPU_REG_UCMD_FAULT_MAGIC) return g->magic;
        if (reg == GPU_REG_UCMD_FAULT_STATUS) return g->history_status;
        assert(atomic_load(&g->slot) && g->history_status == 1);
        if (reg == GPU_REG_UCMD_FAULT_COMPLETION) return g->history_completion;
        if (reg == GPU_REG_UCMD_FAULT_BYTES_LO) return (u32)g->history_bytes;
        if (reg == GPU_REG_UCMD_FAULT_BYTES_HI) return g->history_bytes >> 32;
        if (reg == GPU_REG_UCMD_FAULT_TIME_LO) return (u32)g->history_cycles;
        if (reg == GPU_REG_UCMD_FAULT_TIME_HI) return g->history_cycles >> 32;
        assert(0);
    }
    if (reg == GPU_REG_UCMD_STATUS) {
        u32 present = atomic_load(&g->slot);
        struct timespec delay = {0, 1000000};
        atomic_fetch_add(&g->status_observers, 1);
        /* Give the other caller a chance to observe the same held slot. */
        for (int i = 0; i < 50 && atomic_load(&g->status_observers) < 2; i++)
            nanosleep(&delay, NULL);
        return g->reset_busy ? GPU_UCMD_STATUS_RESET_BUSY : present ? GPU_UCMD_STATUS_COMPLETION : 0;
    }
    if (reg == GPU_REG_UCMD_COMPLETION)
        return g->completion_override ? g->completion_override :
            17u | (7u << 8) | (3u << 11) | (1u << 16);
    if (reg == GPU_REG_UCMD_COMPLETION_BYTES_LO)
        return (u32)g->completion_data;
    if (reg == GPU_REG_UCMD_COMPLETION_BYTES_HI)
        return (u32)(g->completion_data >> 32);
    if (reg >= 0x550 && reg < 0x560) {
        ++g->joint_profile_reads;
        return g->joint_profile[(reg - 0x550) / 4];
    }
    if (g->hw.joint_pending_completion &&
        ((reg >= 0x180 && reg < 0x1b0) || (reg >= 0x540 && reg < 0x550))) {
        assert(atomic_load(&g->slot));
        ++g->joint_reads;
        return g->joint_words[reg < 0x540 ? (reg - 0x180) / 4 : 12 + (reg - 0x540) / 4];
    }
    if (g->hw.joint_geometry_pending_completion) {
        for (unsigned i = 0; i < 46; ++i) {
            if (reg == geometry_address(i)) {
                if (!atomic_load(&g->slot))
                    atomic_fetch_add(&g->reads_after_pop, 1);
                ++g->geometry_reads;
                return g->geometry_words[i];
            }
        }
        for (unsigned i = 0; i < 4; ++i) {
            if (reg == 0x5d8u + 4u * i) {
                if (!atomic_load(&g->slot))
                    atomic_fetch_add(&g->reads_after_pop, 1);
                ++g->geometry_padding_reads;
                return g->geometry_padding[i];
            }
        }
    }
    if (g->hw.unified_opcode == GPU_UCMD_OP_NATIVE_BINNED_RENDER &&
        reg >= OPENGPU_NATIVE_BINNED_COMPLETION_BASE &&
        reg < OPENGPU_NATIVE_BINNED_COMPLETION_BASE + 48) {
        assert(atomic_load(&g->slot));
        ++g->native_reads;
        return g->native_words[(reg - OPENGPU_NATIVE_BINNED_COMPLETION_BASE) / 4];
    }
    if (reg >= 0x180 && reg < 0x1b0) {
        if (!atomic_load(&g->slot))
            atomic_fetch_add(&g->reads_after_pop, 1);
        return g->words[(reg - 0x180) / 4];
    }
    assert(0);
    return 0;
}
static u32 opengpu_mmio_read_callback(void *g, u32 reg) { return opengpu_reg_read(g, reg); }
static void opengpu_reg_write(struct opengpu_device *g, u32 reg, u32 value)
{
    if (reg == GPU_REG_UCMD_FAULT_POP) {
        u32 count = GPU_UCMD_FAULT_COUNT(g->history_status);
        assert(count && value == 1);
        ++g->history_pops;
        if (!g->stuck_history)
            g->history_status = count == 1 ? 0 : (count - 1) | (g->history_status & GPU_UCMD_FAULT_OVERFLOW);
        return;
    }
    if (reg == GPU_REG_IRQ) {
        g->irq_enabled = !!(value & GPU_IRQ_ENABLE);
        return;
    }
    if (reg == GPU_REG_UCMD_RESET) {
        assert(value == GPU_UCMD_RESET_REQUEST && g->hw.aborting && g->hw.reset_pending);
        atomic_fetch_add(&g->resets, 1);
        return;
    }
    if (reg == GPU_REG_UCMD_SUBMIT) {
        assert(value == 1);
        assert(__atomic_load_n(&g->hw.timeout_work, __ATOMIC_SEQ_CST) == OPENGPU_DRAW_WAIT_MS);
        assert(__atomic_load_n(&g->hw.poll_work, __ATOMIC_SEQ_CST) == OPENGPU_HW_POLL_INTERVAL_MS);
        atomic_store(&g->slot, 1);
        atomic_fetch_add(&g->doorbells, 1);
        return;
    }
    assert(reg == GPU_REG_UCMD_COMPLETION_POP && value == 1);
    atomic_fetch_add(&g->pops, 1);
    atomic_store(&g->slot, 0);
}
static void opengpu_mmio_write_callback(void *g, u32 reg, u32 value) { opengpu_reg_write(g, reg, value); }
static int opengpu_hw_unified_result_error(u32 opcode, u32 status)
{
    (void)opcode;
    return status ? -EIO : 0;
}
static void dma_fence_set_error(struct dma_fence *f, int error) { f->error = error; }
static void dma_fence_signal_locked(struct dma_fence *f) { f->signals++; }
static void dma_fence_put(struct dma_fence *f) { f->puts++; }
static void cancel_delayed_work(int *work) { __atomic_store_n(work, 0, __ATOMIC_SEQ_CST); }
static atomic_bool block_cancel, cancel_entered, release_cancel;
static void cancel_delayed_work_sync(int *work)
{
    if (atomic_load(&block_cancel)) {
        atomic_store(&cancel_entered, true);
        while (!atomic_load(&release_cancel)) sched_yield();
    }
    cancel_delayed_work(work);
}
#define delayed_work_pending(work) (__atomic_load_n((work), __ATOMIC_SEQ_CST) != 0)
#define system_dfl_wq NULL
#define msecs_to_jiffies(ms) (ms)
static void mod_delayed_work(void *queue, int *work, u32 delay)
{
    (void)queue;
    __atomic_store_n(work, (int)delay, __ATOMIC_SEQ_CST);
}
#include "drain_under_test.inc"

/* Linux clears WORK_STRUCT_PENDING before entering a work function. */
static void dispatch_reset(struct opengpu_device *g)
{
    assert(__atomic_exchange_n(&g->hw.reset_work, 0, __ATOMIC_SEQ_CST) > 0);
    opengpu_reset_work((struct work_struct *)&g->hw.reset_work);
}

static void *delayed_reset(void *arg)
{
    pause_at_lock = true;
    dispatch_reset(arg);
    return NULL;
}

static void test_reset_rearm(void)
{
    for (int busy = 0; busy < 2; ++busy) {
        struct dma_fence first = {0}, second = {0};
        struct opengpu_vm old = {.owner_cookie = 41};
        struct opengpu_vm current = {.owner_cookie = 42, .reset_next = &old};
        struct opengpu_device g = {
            .hw.capabilities = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_UNIFIED_RESET,
            .hw.reset_contexts = &old, .hw.unified_owner_cookie = old.owner_cookie,
            .hw.unified_fence = &first, .hw.unified_command_id = 17,
            .hw.unified_opcode = GPU_UCMD_OP_TESSELLATION,
        };
        pthread_t worker;
        const struct opengpu_fault_snapshot *fault = &g.hw.last_fault;

        assert(!pthread_mutex_init(&g.hw.fence_lock, NULL));
        atomic_store(&g.status_observers, 2);
        atomic_store(&callback_entered, false);
        atomic_store(&resume_callback, false);
        opengpu_timeout_work((struct work_struct *)&g.hw.timeout_work);
        assert(old.reset_status == OPENGPU_CONTEXT_RESET_GUILTY);
        assert(!pthread_create(&worker, NULL, delayed_reset, &g));
        while (!atomic_load(&callback_entered))
            sched_yield();

        /* The poller acknowledges the first drain after its deadline work
         * was dequeued. A fresh VM then times out before that work takes the lock. */
        assert(!opengpu_hw_unified_reset_pending(&g));
        assert(!g.hw.reset_pending && !g.hw.wedged);
        old.reset_status = 0;
        g.hw.reset_contexts = &current;
        g.hw.unified_owner_cookie = current.owner_cookie;
        g.hw.unified_fence = &second;
        g.hw.unified_command_id = 18;
        g.hw.unified_opcode = GPU_UCMD_OP_KERNEL;
        opengpu_timeout_work((struct work_struct *)&g.hw.timeout_work);
        g.reset_busy = busy;
        const int reads = atomic_load(&g.status_observers);
        atomic_store(&resume_callback, true);
        assert(!pthread_join(worker, NULL));
        assert(g.hw.reset_pending && !g.hw.wedged && g.hw.reset_work == OPENGPU_RESET_WAIT_MS);
        assert(atomic_load(&g.status_observers) == reads);
        assert(fault->sequence == 2 && fault->error == -ETIMEDOUT);

        dispatch_reset(&g);
        assert(!g.hw.reset_pending && g.hw.wedged == busy);
        assert(fault->sequence == (busy ? 3u : 2u) && fault->error == (busy ? -EIO : -ETIMEDOUT));
        assert(fault->owner_cookie == current.owner_cookie && fault->command_id == 18);
        assert(fault->opcode == GPU_UCMD_OP_KERNEL && !!(fault->flags & OPENGPU_FAULT_RESET_TIMEOUT) == busy);
        assert(current.reset_status == OPENGPU_CONTEXT_RESET_GUILTY && !old.reset_status);
        assert(first.signals == 1 && second.signals == 1 && first.puts == 1 && second.puts == 1);
        assert(atomic_load(&g.resets) == 2);
        assert(!pthread_mutex_destroy(&g.hw.fence_lock));
    }
}

static void test_joint_profile(void)
{
    struct opengpu_device g = {
        .joint_profile = {0x474a5001, 0x7ff, 0x08100207, 4},
    };
    struct opengpu_native_source_limits native = {
        .engines = 4, .lanes = 16, .warps = 8, .available = true,
    };
    struct opengpu_protected_tessellation_joint_profile profile = {0};
    const u32 flags = OPENGPU_COMPUTE_RESOURCE_NATIVE_PROTECTED_SOURCES_V1 |
        OPENGPU_COMPUTE_RESOURCE_JOINT_TESSELLATION_V1;
    const u32 caps = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE |
        GPU_CAP_COMPUTE_SCALAR_FPU;

    native.frame.words[4] = (16u << 16) | (16u << 21) | (16u << 26);
    native.frame.words[6] = (4u << 21) | (4u << 24);
    native.frame.words[7] = 2;
    assert(opengpu_read_tessellation_joint_profile(0, caps, 0, NULL, false, false,
        &g, NULL, &profile) && !profile.available && !g.joint_profile_reads);
    assert(!opengpu_read_tessellation_joint_profile(flags, caps, 0x55f, &native, true, true,
        &g, opengpu_mmio_read_callback, &profile) && !g.joint_profile_reads);
    assert(!opengpu_read_tessellation_joint_profile(flags | OPENGPU_COMPUTE_RESOURCE_TESSELLATION_COMMANDS,
        caps, 0x560, &native, true, true, &g, opengpu_mmio_read_callback, &profile) &&
        !g.joint_profile_reads);
    assert(opengpu_read_tessellation_joint_profile(flags, caps, 0x560, &native, true, true,
        &g, opengpu_mmio_read_callback, &profile) && g.joint_profile_reads == 4);
    assert(profile.available && profile.version == 1 && profile.domains == 7 &&
        profile.compute_units == 2 && profile.lanes == 16 && profile.warps == 8 && profile.engines == 4);
    assert(profile.scalar_fpu && profile.advanced_blend && profile.sample_inputs &&
        profile.transform_feedback && profile.owned_patch_reads && profile.whole_owner_retirement);
    assert(!opengpu_read_tessellation_joint_profile(flags, caps, 0x560, &native, true, false,
        &g, opengpu_mmio_read_callback, &profile) && profile.sample_inputs);
    g.joint_profile[1] ^= 1u;
    assert(!opengpu_read_tessellation_joint_profile(flags, caps, 0x560, &native, true, true,
        &g, opengpu_mmio_read_callback, &profile) && profile.available);
    g.joint_profile[1] ^= 1u;
    g.joint_profile[3] = 1;
    assert(!opengpu_read_tessellation_joint_profile(flags, caps, 0x560, &native, true, true,
        &g, opengpu_mmio_read_callback, &profile) && profile.engines == 4);
}

static void test_joint_completion(void)
{
    for (unsigned mode = 0; mode < 9; ++mode) {
        struct opengpu_tessellation_joint_completion result = {0};
        struct dma_fence fence = {0};
        struct opengpu_device g = {
            .hw.capabilities = GPU_CAP_UNIFIED_COMMANDS,
            .hw.regs_size = mode == 7 ? 0x54f : 0x550,
            .hw.unified_fence = &fence, .hw.unified_command_id = 17, .hw.unified_opcode = 15,
            .hw.native_context = 42, .hw.native_pass = 8, .hw.native_generation = 9,
            .hw.joint_pending_completion = &result,
            .completion_data = 0x100000040ull,
            .joint_words = {0x474e5a02, 0x40, 0, 42, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19},
        };
        const u32 status = mode == 1 ? 3u : mode == 2 ? 4u : 0u;

        assert(!pthread_mutex_init(&g.hw.fence_lock, NULL));
        g.completion_override = (mode == 3 ? 18u : 17u) | (7u << 8) | (1u << 16) |
            (status << 11) | ((!status && mode != 8) ? (1u << 15) : 0u);
        g.joint_words[1] |= status;
        if (mode == 1) {
            g.joint_words[1] |= 6u << 3;
            g.joint_words[2] = 0xfedcba00u;
        }
        if (mode == 4)
            g.joint_words[4]++;
        if (mode == 5)
            g.joint_words[0] = OPENGPU_NATIVE_TESSELLATION_COMPLETION_MAGIC;
        if (mode == 6)
            g.joint_words[1] |= 1u << 7;
        atomic_store(&g.slot, 1);
        atomic_store(&g.status_observers, 2);
        assert(opengpu_hw_unified_drain(&g) && !g.hw.joint_pending_completion);
        assert(atomic_load(&g.pops) == 1 && fence.signals == 1 && fence.puts == 1);
        assert(fence.error == (mode == 0 ? 0 : mode == 2 ? -ECANCELED : -EIO));
        assert(result.valid == (mode <= 2));
        if (result.valid) {
            assert(g.joint_reads == 16 && result.status == status && result.clear_only);
            assert(result.context == 42 && result.pass == 8 && result.generation == 9);
            assert(result.fault_stage == (mode == 1 ? 6u : 0u));
            assert(result.fault_address == (mode == 1 ? 0xfedcba00u : 0u));
            assert(result.read_bytes == 0x100000040ull && result.captured_entries == 10 &&
                result.retired_ranges == 11 && result.retired_patches == ((13ull << 32) | 12) &&
                result.published == ((15ull << 32) | 14) && result.stored_bytes == ((17ull << 32) | 16) &&
                result.resolved_bytes == ((19ull << 32) | 18));
        } else {
            assert(g.joint_reads == (mode == 4 || mode == 6 ? 12u : mode == 5 ? 1u : 0u));
            assert(g.hw.last_fault.flags & OPENGPU_FAULT_BYTES_MISMATCH);
        }
        assert(!g.hw.last_fault.tessellation_valid && !g.hw.last_fault.native_valid);
        assert(!pthread_mutex_destroy(&g.hw.fence_lock));
    }
}

static void geometry_words(u32 words[46], u32 status)
{
    memset(words, 0, 46 * sizeof(*words));
    words[0] = OPENGPU_JOINT_GEOMETRY_COMPLETION_MAGIC;
    words[1] = 0x80u | status;
    words[3] = 42;
    words[4] = 8;
    words[5] = 9;
}

static void test_pair_fault_order(void)
{
    enum { BOTH_FAULT, WATCHDOG, ADMIN_ABORT, SYNC_TIMEOUT };
    for (int action = BOTH_FAULT; action <= SYNC_TIMEOUT; ++action)
    for (int first = 0; first < 2; ++first) {
        struct dma_fence fences[2] = {0};
        struct opengpu_tessellation_joint_geometry_completion report = {0};
        struct opengpu_vm peer = {.owner_cookie = 43};
        struct opengpu_vm owner = {.owner_cookie = 42, .reset_next = &peer};
        struct opengpu_device g = {
            .hw.unified_owner_cookie = owner.owner_cookie,
            .hw.reset_contexts = &owner,
            .hw.capabilities = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_UNIFIED_RESET,
            .hw.regs_size = 0x5e8, .hw.unified_pair = true,
            .hw.unified_fence = &fences[0], .hw.unified_command_id = 17,
            .hw.unified_opcode = GPU_UCMD_OP_TESSELLATION,
            .hw.companion_fence = &fences[1], .hw.companion_command_id = 18,
            .hw.joint_geometry_pending_completion = &report,
            .hw.joint_geometry_context = 42, .hw.joint_geometry_pass = 8,
            .hw.joint_geometry_generation = 9, .hw.timeout_work = 100,
        };
        assert(!pthread_mutex_init(&g.hw.fence_lock, NULL));
        atomic_store(&g.status_observers, 2);
        geometry_words(g.geometry_words, 3);
        g.geometry_words[1] = 3u | (6u << 3);
        g.geometry_words[2] = 0x1240u;
        for (int step = 0; step < (action == BOTH_FAULT ? 2 : 1); ++step) {
            int index = first ^ step;
            g.completion_override = index ?
                18u | (GPU_UCMD_OP_KERNEL << 8) | (3u << 11) :
                17u | (7u << 8) | (1u << 16) | (3u << 11);
            atomic_store(&g.slot, 1);
            assert(opengpu_hw_unified_drain(&g));
            assert(g.hw.last_fault.flags == (OPENGPU_FAULT_VALID | OPENGPU_FAULT_COMPLETION_ERROR));
            assert(g.hw.last_fault.owner_cookie == owner.owner_cookie);
            assert(fences[index].error == -EIO && fences[index].signals == 1);
            assert(fences[!index].signals == step && g.hw.timeout_work == (step ? 0 : 100));
            assert(!atomic_load(&g.resets) && !owner.reset_lost && !peer.reset_lost);
            assert(!owner.reset_status && !peer.reset_status);
            if (!index)
                assert(report.valid && report.fault_stage == 6 && report.fault_address == 0x1240u);
        }
        if (action == ADMIN_ABORT || action == SYNC_TIMEOUT)
            opengpu_hw_abort(&g, action == ADMIN_ABORT ? -ECANCELED : -ETIMEDOUT);
        /* A late watchdog after the second completion or abort owns no fence. */
        opengpu_timeout_work((struct work_struct *)&g.hw.timeout_work);
        assert(!g.hw.unified_pair && !g.hw.unified_fence && !g.hw.companion_fence);
        assert(!g.hw.joint_geometry_pending_completion && !g.hw.aborting);
        assert(fences[first].error == -EIO);
        assert(fences[!first].error == (action == BOTH_FAULT ? -EIO :
               action == ADMIN_ABORT ? -ECANCELED : -ETIMEDOUT));
        for (int i = 0; i < 2; ++i)
            assert(fences[i].signals == 1 && fences[i].puts == 1);
        assert(atomic_load(&g.resets) == (action != BOTH_FAULT));
        if (action == BOTH_FAULT) {
            assert(!owner.reset_lost && !peer.reset_lost && !owner.reset_status && !peer.reset_status);
        } else {
            assert(g.hw.reset_owner_cookie == owner.owner_cookie && owner.reset_lost && peer.reset_lost);
            assert(owner.reset_status == (action == ADMIN_ABORT ? OPENGPU_CONTEXT_RESET_UNKNOWN :
                                          OPENGPU_CONTEXT_RESET_GUILTY));
            assert(peer.reset_status == (action == ADMIN_ABORT ? OPENGPU_CONTEXT_RESET_UNKNOWN :
                                         OPENGPU_CONTEXT_RESET_INNOCENT));
        }
        if (action != BOTH_FAULT) {
            /* Acknowledgement via either the poller or the deadline worker
             * must preserve the abort diagnostic, even with a stale callback. */
            const u64 sequence = g.hw.last_fault.sequence;
            assert(g.hw.reset_pending && !g.hw.wedged);
            if (first) {
                assert(!opengpu_hw_unified_reset_pending(&g));
                assert(!g.hw.reset_work);
            } else {
                dispatch_reset(&g);
            }
            assert(!g.hw.reset_pending && !g.hw.wedged);
            g.reset_busy = true;
            opengpu_reset_work((struct work_struct *)&g.hw.reset_work);
            assert(!g.hw.wedged && g.hw.last_fault.sequence == sequence);
        }
        assert(!pthread_mutex_destroy(&g.hw.fence_lock));
    }
}

static void test_pair_reset(void)
{
    for (unsigned mode = 0; mode < 6; ++mode) {
        struct dma_fence geometry = {0}, compute = {0};
        struct opengpu_tessellation_joint_geometry_completion report = {0};
        struct opengpu_vm peer = {.owner_cookie = 43};
        struct opengpu_vm owner = {.owner_cookie = 42, .reset_next = &peer};
        struct opengpu_device g = {
            .hw.unified_owner_cookie = owner.owner_cookie,
            .hw.reset_contexts = &owner,
            .hw.capabilities = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_UNIFIED_RESET,
            .hw.regs_size = 0x5e8, .hw.unified_pair = true,
            .hw.unified_fence = &geometry, .hw.unified_command_id = 17,
            .hw.unified_opcode = GPU_UCMD_OP_TESSELLATION,
            .hw.companion_fence = &compute, .hw.companion_command_id = 18,
            .hw.joint_geometry_pending_completion = &report,
            .hw.joint_geometry_context = 42, .hw.joint_geometry_pass = 8,
            .hw.joint_geometry_generation = 9, .hw.timeout_work = 100,
        };
        bool geometry_done = mode % 3 == 1, compute_done = mode % 3 == 2;
        int error = mode < 3 ? -ECANCELED : -ETIMEDOUT;

        assert(!pthread_mutex_init(&g.hw.fence_lock, NULL));
        atomic_store(&g.status_observers, 2);
        if (geometry_done || compute_done) {
            geometry_words(g.geometry_words, 0);
            g.completion_override = geometry_done ?
                17u | (7u << 8) | (1u << 15) | (1u << 16) :
                18u | (GPU_UCMD_OP_KERNEL << 8) | (1u << 15);
            atomic_store(&g.slot, 1);
            assert(opengpu_hw_unified_drain(&g) && g.hw.timeout_work == 100);
            assert(geometry.signals == geometry_done && compute.signals == compute_done);
        }
        if (error == -ETIMEDOUT)
            opengpu_timeout_work((struct work_struct *)&g.hw.timeout_work);
        else
            opengpu_hw_abort(&g, error);
        assert(!g.hw.unified_fence && !g.hw.companion_fence && !g.hw.unified_pair);
        assert(!g.hw.joint_geometry_pending_completion && report.valid == geometry_done);
        assert(geometry.signals == 1 && geometry.puts == 1 && geometry.error == (geometry_done ? 0 : error));
        assert(compute.signals == 1 && compute.puts == 1 && compute.error == (compute_done ? 0 : error));
        assert(atomic_load(&g.resets) == 1 && !g.hw.aborting);
        assert(g.hw.last_fault.owner_cookie == owner.owner_cookie && g.hw.reset_owner_cookie == owner.owner_cookie);
        assert(owner.reset_lost && peer.reset_lost);
        assert(owner.reset_status == (error == -ETIMEDOUT ? OPENGPU_CONTEXT_RESET_GUILTY :
                                     OPENGPU_CONTEXT_RESET_UNKNOWN));
        assert(peer.reset_status == (error == -ETIMEDOUT ? OPENGPU_CONTEXT_RESET_INNOCENT :
                                    OPENGPU_CONTEXT_RESET_UNKNOWN));
        const struct opengpu_fault_snapshot *fault = &g.hw.last_fault;
        const u32 id = geometry_done ? 18 : 17;
        const u32 opcode = geometry_done ? GPU_UCMD_OP_KERNEL : GPU_UCMD_OP_TESSELLATION;
        assert(fault->command_id == id && fault->opcode == opcode && fault->error == error);
        assert(g.hw.reset_pending && g.hw.reset_work == OPENGPU_RESET_WAIT_MS);
        g.reset_busy = true;
        assert(opengpu_hw_unified_reset_pending(&g));
        /* A second abort with no remaining fences has no owner. It must
         * not replace the original request or reissue a consumed cause. */
        owner.reset_status = 0;
        g.hw.reset_work = 1; /* one tick remaining */
        opengpu_hw_abort(&g, -ECANCELED);
        assert(atomic_load(&g.resets) == 1 && g.hw.reset_work == 1);
        assert(g.irq_enabled && g.hw.poll_work == OPENGPU_HW_POLL_INTERVAL_MS);
        assert(!owner.reset_status && owner.reset_lost && peer.reset_lost);
        assert(peer.reset_status == (error == -ETIMEDOUT ? OPENGPU_CONTEXT_RESET_INNOCENT :
                                    OPENGPU_CONTEXT_RESET_UNKNOWN));
        dispatch_reset(&g);
        assert(!g.hw.reset_pending && g.hw.wedged && fault->error == -EIO);
        assert(fault->sequence == 2 && fault->owner_cookie == owner.owner_cookie);
        assert(fault->command_id == id && fault->expected_command_id == id);
        assert(fault->opcode == opcode && fault->expected_opcode == opcode);
        assert(fault->status == GPU_UCMD_STATUS_RESET_BUSY);
        opengpu_reset_work((struct work_struct *)&g.hw.reset_work);
        assert(fault->sequence == 2 && !owner.reset_status && g.hw.wedged);
        assert(geometry.signals == 1 && compute.signals == 1);
        assert(fault->flags == (OPENGPU_FAULT_VALID | OPENGPU_FAULT_RESET_ISSUED | OPENGPU_FAULT_RESET_TIMEOUT));
        assert(!pthread_mutex_destroy(&g.hw.fence_lock));
    }
}

static void test_geometry_completion(void)
{
    for (unsigned mode = 0; mode < 12; ++mode) {
        struct opengpu_tessellation_joint_completion old_result = {0};
        struct opengpu_tessellation_joint_geometry_completion result = {0};
        struct dma_fence fence = {0};
        struct opengpu_device g = {
            .hw.capabilities = GPU_CAP_UNIFIED_COMMANDS,
            .hw.regs_size = mode == 7 ? 0x5e7 : 0x5e8,
            .hw.unified_fence = &fence, .hw.unified_command_id = 17,
            .hw.unified_opcode = GPU_UCMD_OP_TESSELLATION,
            .hw.joint_geometry_pending_completion = &result,
            .hw.joint_geometry_context = 42, .hw.joint_geometry_pass = 8,
            .hw.joint_geometry_generation = 9,
            .completion_data = mode == 11 ? 0 : 4096,
        };
        const u32 status = mode == 1 ? 3u : mode == 2 ? 4u : 0u;

        assert(!pthread_mutex_init(&g.hw.fence_lock, NULL));
        geometry_words(g.geometry_words, status);
        if (mode == 1) {
            g.geometry_words[1] = 3u | (6u << 3);
            g.geometry_words[2] = 0x1240u;
        }
        if (mode == 4)
            g.geometry_words[5]++;
        if (mode == 5)
            g.geometry_words[0] = OPENGPU_TESS_JOINT_HOST_COMPLETION_MAGIC;
        if (mode == 6)
            g.geometry_words[1] |= 0x100u;
        if (mode == 8)
            g.geometry_words[1] = 0;
        if (mode == 9)
            g.geometry_padding[2] = 1;
        if (mode == 11) {
            g.hw.joint_pending_completion = &old_result;
            g.hw.native_context = 42;
            g.joint_words[0] = OPENGPU_TESS_JOINT_HOST_COMPLETION_MAGIC;
            g.joint_words[1] = 0x40;
            g.joint_words[3] = 42;
        }
        g.completion_override = (mode == 3 ? 18u : 17u) | (7u << 8) | (1u << 16) |
            (status << 11) | ((!status && mode != 10) ? (1u << 15) : 0u);
        atomic_store(&g.slot, 1);
        atomic_store(&g.status_observers, 2);
        assert(opengpu_hw_unified_drain(&g));
        assert(!g.hw.joint_geometry_pending_completion && !g.hw.joint_pending_completion);
        assert(atomic_load(&g.pops) == 1 && fence.signals == 1 && fence.puts == 1);
        assert(fence.error == (mode == 0 ? 0 : mode == 2 ? -ECANCELED : -EIO));
        assert(result.valid == (mode <= 2));
        assert(!old_result.valid && !g.joint_reads && atomic_load(&g.reads_after_pop) == 0);
        if (result.valid) {
            assert(g.geometry_reads == 46 && g.geometry_padding_reads == 4);
            assert(result.status == status && result.context == 42 && result.pass == 8 &&
                result.generation == 9 && result.read_bytes == 4096);
            assert(result.fault_stage == (mode == 1 ? 6u : 0u));
            assert(result.fault_address == (mode == 1 ? 0x1240u : 0u));
        } else {
            unsigned reads = mode == 3 || mode == 7 || mode == 10 || mode == 11 ? 0u :
                mode == 5 ? 1u : 46u;
            assert(g.geometry_reads == reads);
            assert(g.hw.last_fault.flags & OPENGPU_FAULT_BYTES_MISMATCH);
        }
        assert(g.hw.last_fault.joint_geometry_valid == (mode == 1 || mode == 2));
        assert(!pthread_mutex_destroy(&g.hw.fence_lock));
    }
}

static void test_geometry_cleanup(void)
{
    for (unsigned timeout = 0; timeout < 2; ++timeout) {
        struct opengpu_tessellation_joint_geometry_completion result = {0};
        struct dma_fence fence = {0};
        struct opengpu_device g = {
            .hw.capabilities = GPU_CAP_UNIFIED_COMMANDS,
            .hw.unified_fence = &fence, .hw.unified_command_id = 17,
            .hw.unified_opcode = GPU_UCMD_OP_TESSELLATION,
            .hw.joint_geometry_pending_completion = &result,
        };

        assert(!pthread_mutex_init(&g.hw.fence_lock, NULL));
        atomic_store(&g.slot, 1);
        atomic_store(&g.status_observers, 2);
        if (timeout)
            opengpu_timeout_work((struct work_struct *)&g.hw.timeout_work);
        else
            opengpu_hw_abort(&g, -ECANCELED);
        assert(!g.hw.unified_fence && !g.hw.joint_geometry_pending_completion &&
            !g.hw.joint_pending_completion && !result.valid && !g.geometry_reads);
        assert(fence.signals == 1 && fence.puts == 1);
        assert(fence.error == (timeout ? -ETIMEDOUT : -ECANCELED));
        assert(atomic_load(&g.pops) == (timeout ? 0 : 1));
        assert(!atomic_load(&g.resets) && !g.hw.reset_pending);
        assert(!pthread_mutex_destroy(&g.hw.fence_lock));
    }
    {
        struct opengpu_tessellation_joint_geometry_completion result = {0};
        struct dma_fence fence = {0};
        struct opengpu_device g = {
            .hw.capabilities = GPU_CAP_UNIFIED_COMMANDS,
            .hw.regs_size = 0x5e8,
            .hw.unified_fence = &fence, .hw.unified_command_id = 17,
            .hw.unified_opcode = GPU_UCMD_OP_TESSELLATION,
            .hw.unified_completion_delay_ms = 50,
            .hw.joint_geometry_pending_completion = &result,
            .hw.joint_geometry_context = 42, .hw.joint_geometry_pass = 8,
            .hw.joint_geometry_generation = 9,
        };

        assert(!pthread_mutex_init(&g.hw.fence_lock, NULL));
        geometry_words(g.geometry_words, 0);
        g.completion_override = 17u | (7u << 8) | (1u << 16) | (1u << 15);
        atomic_store(&g.slot, 1);
        atomic_store(&g.status_observers, 2);
        assert(opengpu_hw_unified_drain(&g));
        assert(result.valid && g.geometry_reads == 46 &&
            !g.hw.joint_geometry_pending_completion && g.hw.active_fence == &fence);
        opengpu_hw_abort(&g, -ECANCELED);
        assert(!g.hw.joint_geometry_pending_completion && fence.signals == 1 &&
            fence.puts == 1 && fence.error == -ECANCELED);
        assert(!pthread_mutex_destroy(&g.hw.fence_lock));
    }
}

struct worker { struct opengpu_device *g; atomic_int *ready, *go; bool result, abort; };
struct quiesce_worker { struct opengpu_device *g; atomic_bool done; int result; };
static void *quiesce_timeout(void *arg)
{
    struct quiesce_worker *w = arg;
    w->result = opengpu_hw_unified_quiesce_timeout(w->g);
    atomic_store(&w->done, true);
    return NULL;
}
static void *drain_immediately(void *arg)
{
    struct opengpu_device *g = arg;
    while (!atomic_load(&g->doorbells)) sched_yield();
    assert(opengpu_hw_unified_drain(g));
    return NULL;
}
static void *run(void *arg)
{
    struct worker *w = arg;
    atomic_fetch_add(w->ready, 1);
    while (!atomic_load(w->go))
        sched_yield();
    if (w->abort)
        opengpu_hw_abort(w->g, -ECANCELED);
    else
        w->result = opengpu_hw_unified_drain(w->g);
    return NULL;
}

static bool probe_history(struct opengpu_device *g)
{
    return opengpu_fault_history_init(g->hw.capabilities, g->hw.regs_size, g,
        opengpu_mmio_read_callback, opengpu_mmio_write_callback);
}

static void test_history_tag_reuse(void)
{
    struct dma_fence first = {0}, next = {0}, last = {0};
    struct opengpu_device g = {
        .hw.capabilities = GPU_CAP_UNIFIED_COMMANDS, .hw.fault_history = true,
        .hw.unified_command_id = 17, .hw.unified_opcode = GPU_UCMD_OP_KERNEL,
        .hw.unified_fence = &first, .hw.unified_owner_cookie = 43, .hw.unified_pair = true,
        .completion_override = 18 | (3u << 11), .history_status = 1, .history_cycles = 91,
    };

    assert(!pthread_mutex_init(&g.hw.fence_lock, NULL));
    atomic_store(&g.status_observers, 2);
    g.history_completion = g.completion_override;
    atomic_store(&g.slot, 1);
    assert(opengpu_hw_unified_drain(&g));
    assert(!first.signals && !g.hw.last_fault.sequence && !g.history_status && g.history_pops == 1);

    g.history_completion = g.completion_override = 17 | (3u << 11);
    g.history_status = 1;
    g.history_cycles = 92;
    atomic_store(&g.slot, 1);
    assert(opengpu_hw_unified_drain(&g));
    assert(first.error == -EIO && first.signals == 1 && g.history_pops == 2);
    assert(g.hw.last_fault.device_cycles_valid && g.hw.last_fault.device_cycles == 92);

    /* Same tag, bytes and result from another owner, with no new log entry. */
    g.hw.unified_fence = &next;
    g.hw.unified_owner_cookie = 44;
    atomic_store(&g.slot, 1);
    assert(opengpu_hw_unified_drain(&g));
    assert(next.error == -EIO && next.signals == 1 && g.history_pops == 2);
    assert(g.hw.last_fault.owner_cookie == 44 && g.hw.last_fault.sequence == 2);
    assert(!g.hw.last_fault.device_cycles_valid && !g.hw.last_fault.device_cycles);

    /* A fresh diagnostic at cycle zero is different from no diagnostic. */
    g.hw.unified_fence = &last;
    g.history_cycles = 0;
    g.history_status = 1;
    atomic_store(&g.slot, 1);
    assert(opengpu_hw_unified_drain(&g));
    assert(last.error == -EIO && last.signals == 1 && g.history_pops == 3);
    assert(g.hw.last_fault.device_cycles_valid && !g.hw.last_fault.device_cycles);
    assert(!pthread_mutex_destroy(&g.hw.fence_lock));
}

static void test_fault_history(void)
{
    struct opengpu_device boot = { .hw.regs_size = 0x660, .discovery = 0x640,
        .magic = 0x47444601, .history_status = 56 };

    assert(!probe_history(&boot) && !boot.history_reads);
    boot.hw.capabilities = GPU_CAP_UNIFIED_COMMANDS;
    boot.hw.regs_size--;
    assert(!probe_history(&boot) && !boot.history_reads);
    boot.hw.regs_size++;
    boot.discovery = 0;
    assert(!probe_history(&boot) && !boot.history_reads);
    boot.discovery = 0x640;
    boot.magic++;
    assert(!probe_history(&boot) && boot.history_reads == 1 && !boot.history_pops);
    boot.magic--;
    assert(probe_history(&boot) && boot.history_pops == 8 && !boot.history_status);

    for (unsigned mode = 0; mode < 10; ++mode) {
        struct dma_fence fence = {0};
        struct opengpu_device g = {
            .hw.capabilities = GPU_CAP_UNIFIED_COMMANDS, .hw.fault_history = true,
            .hw.unified_command_id = 17, .hw.unified_opcode = GPU_UCMD_OP_KERNEL,
            .hw.unified_fence = &fence, .hw.unified_owner_cookie = 123,
            .completion_override = 17 | (3u << 11), .completion_data = 0x12345678abcdef01ull,
            .history_status = 1, .history_cycles = 0x8000000112345678ull,
        };
        atomic_int ready = 0, go = 0;
        struct worker a = { .g = &g, .ready = &ready, .go = &go }, b = a;
        pthread_t irq, poll;

        assert(!pthread_mutex_init(&g.hw.fence_lock, NULL));
        g.history_completion = g.completion_override;
        g.history_bytes = g.completion_data;
        g.hw.last_fault.device_cycles_valid = true;
        g.hw.last_fault.device_cycles = 100;
        switch (mode) {
        case 1: g.history_completion ^= 1u << 16; break;
        case 2: g.history_bytes ^= 1; break;
        case 3: g.history_bytes ^= 1ull << 32; break;
        case 4: g.history_status = 2; break;
        case 5: g.history_status = 33; break;
        case 6: g.history_status = 0; break;
        case 7: g.hw.unified_command_id++; break;
        case 8: g.stuck_history = true; break;
        case 9: g.history_status = 15; break;
        }
        atomic_store(&g.slot, 1);
        atomic_store(&g.status_observers, 2);
        assert(!pthread_create(&irq, NULL, run, &a));
        assert(!pthread_create(&poll, NULL, run, &b));
        while (atomic_load(&ready) != 2) sched_yield();
        atomic_store(&go, 1);
        assert(!pthread_join(irq, NULL) && !pthread_join(poll, NULL));
        assert(a.result != b.result && atomic_load(&g.pops) == 1);
        assert(fence.signals == 1 && fence.puts == 1 && fence.error == -EIO);
        assert(g.hw.last_fault.sequence == 1 && g.hw.last_fault.owner_cookie == 123);
        assert(g.hw.last_fault.device_cycles_valid == (mode == 0));
        assert(g.hw.last_fault.device_cycles == (mode == 0 ? g.history_cycles : 0));
        assert(g.hw.fault_history == (mode < 8));
        assert(g.history_pops == (mode == 4 || mode == 8 ? 2 : mode == 6 || mode == 9 ? 0 : 1));
        assert(!pthread_mutex_destroy(&g.hw.fence_lock));
    }
}

int main(void)
{
    test_fault_history();
    test_history_tag_reuse();
    test_reset_rearm();
    /* This is the production drain body, including its held-slot lock and POP.
     * A native source-profile owner is necessary even on a large aperture. */
    for (unsigned scenario = 0; scenario < 11; ++scenario) {
        struct opengpu_device g = {0}; struct dma_fence f = {0};
        assert(!pthread_mutex_init(&g.hw.fence_lock, NULL));
        g.hw.capabilities = GPU_CAP_UNIFIED_COMMANDS;
        g.hw.regs_size = 0x500;
        g.hw.unified_fence = &f; g.hw.unified_command_id = 17;
        g.hw.unified_opcode = GPU_UCMD_OP_NATIVE_BINNED_RENDER;
        g.hw.native_pending_owner = &g;
        g.hw.native_sources.available = true;
        g.hw.native_context = 7; g.hw.native_pass = 8; g.hw.native_generation = 9;
        g.native_words[0] = OPENGPU_NATIVE_BINNED_COMPLETION_MAGIC;
        g.native_words[6] = 7; g.native_words[7] = 8; g.native_words[8] = 9;
        g.completion_override = 17u | (7u << 8) | (1u << 15);
        g.completion_data = 128;
        if (scenario == 1) g.hw.native_pending_owner = NULL; /* old GBJ */
        if (scenario == 2) g.hw.native_sources.available = false;
        if (scenario == 3) g.native_words[8] = 10; /* wrong generation */
        if (scenario == 4) g.completion_data = 65;
        if (scenario == 5) { /* legal early error can have no decoded identity */
            g.completion_override = 17u | (7u << 8) | (3u << 11);
            g.native_words[1] = 3; g.native_words[6] = g.native_words[7] = g.native_words[8] = 0;
        }
        if (scenario == 6) g.completion_override = 18u | (7u << 8) | (1u << 15);
        if (scenario == 7) g.hw.regs_size = OPENGPU_NATIVE_BINNED_COMPLETION_BASE + 44;
        if (scenario == 8) { g.hw.native_pending_owner = NULL; g.completion_data = 0; }
        if (scenario == 9) g.native_words[11] = 1;
        if (scenario == 10) g.completion_data = 1ULL << 33; /* bounded scan+execution telemetry */
        atomic_store(&g.slot, 1);
        assert(opengpu_hw_unified_drain(&g));
        bool success = scenario == 0 || scenario == 8 || scenario == 10;
        if (f.error != (success ? 0 : -EIO) || f.signals != 1 || f.puts != 1)
            fprintf(stderr,"native scenario=%u error=%d flags=%u reads=%u signals=%d puts=%d\n",scenario,f.error,g.hw.last_fault.flags,g.native_reads,f.signals,f.puts);
        assert(f.error == (success ? 0 : -EIO) && f.signals == 1 && f.puts == 1);
        unsigned reads = scenario == 1 || scenario == 2 || scenario == 4 || scenario == 6 ||
            scenario == 7 || scenario == 8 ? 0 : 12;
        assert(g.native_reads == reads && atomic_load(&g.pops) == 1);
        assert(!g.hw.native_pending_owner && !opengpu_hw_unified_drain(&g));
        assert(g.hw.last_fault.native_valid == (scenario == 5));
        if (scenario == 5) assert(g.hw.last_fault.native.append_read_bytes == 128 &&
            g.hw.last_fault.native.info.words[1] == 3);
        assert(!pthread_mutex_destroy(&g.hw.fence_lock));
    }
    /* Actual completion drain: successful visibility queries carry flags in
     * the bytes window, unlike ordinary DMA byte counts. */
    for (u32 opcode = GPU_UCMD_OP_QUERY_BEGIN; opcode <= GPU_UCMD_OP_QUERY_RESULT; opcode++) {
        const u64 data[] = { 0, 2, 3, 1, 4, 1ull << 32 };
        for (unsigned i = 0; i < sizeof(data)/sizeof(data[0]); i++) {
            struct opengpu_device g = {0}; struct dma_fence f = {0};
            assert(pthread_mutex_init(&g.hw.fence_lock, NULL) == 0);
            g.hw.capabilities = GPU_CAP_UNIFIED_COMMANDS;
            g.hw.unified_fence = &f; g.hw.unified_command_id = 17;
            g.hw.unified_opcode = opcode; g.hw.unified_expected_bytes = 64;
            g.completion_override = 17u | ((opcode & 7u) << 8) |
                (1u << 15) | ((opcode >> 3) << 16);
            g.completion_data = data[i]; atomic_store(&g.slot, 1);
            assert(opengpu_hw_unified_drain(&g));
            assert(f.signals == 1 && f.puts == 1);
            assert(f.error == (i < 3 ? 0 : -EIO));
            assert(!!(g.hw.last_fault.flags & OPENGPU_FAULT_BYTES_MISMATCH) == (i >= 3));
            assert(pthread_mutex_destroy(&g.hw.fence_lock) == 0);
        }
    }
    {
        struct opengpu_device g = {0}; struct dma_fence f = {0};
        assert(pthread_mutex_init(&g.hw.fence_lock, NULL) == 0);
        g.hw.capabilities = GPU_CAP_UNIFIED_COMMANDS;
        g.hw.unified_fence = &f; g.hw.unified_command_id = 17;
        g.hw.unified_opcode = GPU_UCMD_OP_COPY; g.hw.unified_expected_bytes = 64;
        g.completion_override = 17u | (GPU_UCMD_OP_COPY << 8) | (1u << 15);
        g.completion_data = 63; atomic_store(&g.slot, 1);
        assert(opengpu_hw_unified_drain(&g) && f.error == -EIO);
        assert(g.hw.last_fault.flags & OPENGPU_FAULT_BYTES_MISMATCH);
        assert(pthread_mutex_destroy(&g.hw.fence_lock) == 0);
    }
    {
        struct opengpu_device g = {0};
        struct dma_fence f = {0}, other = {0};
        struct quiesce_worker wait = { .g = &g };
        pthread_t irq, waiter;
        assert(pthread_mutex_init(&g.hw.fence_lock, NULL) == 0);
        g.hw.capabilities = GPU_CAP_UNIFIED_COMMANDS;
        g.hw.unified_fence = &f;
        g.hw.unified_command_id = 17;
        g.hw.unified_opcode = 7;
        g.completion_override = 17u | (7u << 8) | (1u << 15);
        g.hw.timeout_work = 100;
        assert(opengpu_hw_unified_quiesce_timeout(&g) == -EBUSY);
        assert(g.hw.timeout_work == 100);
        g.hw.unified_fence = NULL;
        g.hw.active_fence = &f;
        assert(opengpu_hw_unified_quiesce_timeout(&g) == -EBUSY);
        assert(g.hw.timeout_work == 100);
        g.hw.active_fence = NULL;
        g.hw.aborting = 1;
        assert(opengpu_hw_unified_quiesce_timeout(&g) == -EBUSY);
        assert(g.hw.timeout_work == 100);
        g.hw.aborting = 0;
        atomic_store(&block_cancel, true);
        assert(pthread_create(&waiter, NULL, quiesce_timeout, &wait) == 0);
        while (!atomic_load(&cancel_entered)) sched_yield();
        assert(!atomic_load(&wait.done));
        atomic_store(&release_cancel, true);
        assert(pthread_join(waiter, NULL) == 0 && wait.result == 0);
        atomic_store(&block_cancel, false);
        assert(g.hw.timeout_work == 0);
        g.hw.unified_fence = &f;
        opengpu_hw_unified_kick(&g, &other);
        g.hw.aborting = 1;
        opengpu_hw_unified_kick(&g, &f);
        assert(atomic_load(&g.doorbells) == 0 && g.hw.timeout_work == 0);
        g.hw.aborting = 0;
        assert(pthread_create(&irq, NULL, drain_immediately, &g) == 0);
        opengpu_hw_unified_kick(&g, &f);
        assert(pthread_join(irq, NULL) == 0);
        assert(atomic_load(&g.doorbells) == 1 && f.signals == 1 && f.puts == 1);
        assert(__atomic_load_n(&g.hw.timeout_work, __ATOMIC_SEQ_CST) == 0);
        assert(pthread_mutex_destroy(&g.hw.fence_lock) == 0);
    }
    /* Explicitly exercise both expiry and cancellation after the hardware
     * slot has been consumed but before the delayed fence has signaled. */
    for (int scenario = 0; scenario < 4; scenario++) {
        bool cancel = scenario & 1;
        bool success = scenario & 2;
        struct opengpu_device g = {0};
        struct dma_fence f = {0};
        assert(pthread_mutex_init(&g.hw.fence_lock, NULL) == 0);
        g.hw.capabilities = GPU_CAP_UNIFIED_COMMANDS;
        g.hw.unified_fence = &f;
        g.hw.unified_command_id = 17;
        g.hw.unified_opcode = success ? 7 : 15;
        if (success) g.completion_override = 17u | (7u << 8) | (1u << 15);
        g.hw.unified_completion_delay_ms = 50;
        atomic_store(&g.slot, 1);
        assert(opengpu_hw_unified_drain(&g));
        assert(g.hw.active_fence == &f && f.signals == 0 && f.puts == 0);
        assert(__atomic_load_n(&g.hw.completion_work, __ATOMIC_SEQ_CST) == 50);
        if (cancel)
            opengpu_hw_abort(&g, -ECANCELED);
        else
            opengpu_hw_complete(&g, 0);
        opengpu_hw_complete(&g, 0); /* a late worker cannot signal twice */
        assert(f.signals == 1 && f.puts == 1);
        assert(f.error == (cancel ? -ECANCELED : success ? 0 : -EIO));
        assert(pthread_mutex_destroy(&g.hw.fence_lock) == 0);
    }
    for (int i = 0; i < 256; i++) {
        bool joint = i >= 128 && i < 192;
        bool geometry = i >= 192;
        bool native = i >= 64 && !joint && !geometry;
        struct opengpu_device g = {0};
        struct dma_fence f = {0};
        struct opengpu_tessellation_joint_completion joint_result = {0};
        struct opengpu_tessellation_joint_geometry_completion geometry_result = {0};
        pthread_t a, b;
        atomic_int ready = 0, go = 0;
        struct worker x = {&g, &ready, &go, false, false};
        struct worker y = {&g, &ready, &go, false, (i % 32) < 16};
        assert(pthread_mutex_init(&g.hw.fence_lock, NULL) == 0);
        g.hw.capabilities = GPU_CAP_UNIFIED_COMMANDS;
        g.hw.regs_size = geometry ? 0x5e8 : joint ? 0x550 : 0x1b0;
        g.hw.unified_fence = &f;
        g.hw.unified_command_id = 17;
        g.hw.unified_opcode = native ? 7 : 15;
        g.hw.unified_completion_delay_ms = (i % 64) >= 32 ? 50 : 0;
        if (native) {
            g.hw.native_pending_owner = &g; g.hw.native_sources.available = true;
            g.native_words[0] = OPENGPU_NATIVE_BINNED_COMPLETION_MAGIC;
            g.native_words[1] = 3; g.native_words[6] = 42;
            g.completion_override = 17u | (7u << 8) | (3u << 11);
        }
        if (joint) {
            g.hw.joint_pending_completion = &joint_result;
            g.hw.native_context = 42;
            g.joint_words[0] = OPENGPU_TESS_JOINT_HOST_COMPLETION_MAGIC;
            g.joint_words[1] = 3u | (6u << 3);
            g.joint_words[2] = 0x1240u;
            g.joint_words[3] = 42;
            g.completion_override = 17u | (7u << 8) | (1u << 16) | (3u << 11);
        }
        if (geometry) {
            g.hw.joint_geometry_pending_completion = &geometry_result;
            g.hw.joint_geometry_context = 42;
            g.hw.joint_geometry_pass = 8;
            g.hw.joint_geometry_generation = 9;
            geometry_words(g.geometry_words, 3);
            g.geometry_words[1] = 3u | (6u << 3);
            g.geometry_words[2] = 0x1240u;
            g.completion_override = 17u | (7u << 8) | (1u << 16) | (3u << 11);
        }
        g.words[0] = OPENGPU_NATIVE_TESSELLATION_COMPLETION_MAGIC;
        g.words[1] = 3;
        g.words[6] = 42;
        atomic_store(&g.slot, 1);
        assert(pthread_create(&a, NULL, run, &x) == 0);
        assert(pthread_create(&b, NULL, run, &y) == 0);
        while (atomic_load(&ready) != 2)
            sched_yield();
        atomic_store(&go, 1);
        assert(pthread_join(a, NULL) == 0);
        assert(pthread_join(b, NULL) == 0);
        if (g.hw.active_fence) {
            assert((i % 64) >= 32 && !y.abort && f.signals == 0 && f.puts == 0);
            assert(__atomic_load_n(&g.hw.completion_work, __ATOMIC_SEQ_CST) == 50);
            opengpu_hw_complete(&g, 0);
        }
        bool captured = geometry ? (geometry_result.valid &&
            geometry_result.fault_address == 0x1240u && g.geometry_reads == 46 &&
            g.hw.last_fault.joint_geometry_valid) : joint ?
            (joint_result.valid && joint_result.fault_address == 0x1240u &&
            g.joint_reads == 16) : native ? (g.hw.last_fault.native_valid &&
            g.hw.last_fault.native.info.words[6] == 42) :
            (g.hw.last_fault.tessellation_valid && g.hw.last_fault.tessellation.context == 42);
        if (atomic_load(&g.pops) != 1 || atomic_load(&g.reads_after_pop) != 0 ||
            f.signals != 1 || f.puts != 1 || f.error == 0 ||
            (!y.abort && (!captured || x.result == y.result)) ||
            (y.abort && x.result && !captured)) {
            fprintf(stderr, "FAIL i=%d pops=%d reads_after_pop=%d signals=%d puts=%d geometry=%d valid=%d reads=%u flags=%u error=%d results=%d,%d\n",
                i, atomic_load(&g.pops), atomic_load(&g.reads_after_pop), f.signals,
                f.puts, g.hw.last_fault.joint_geometry_valid, geometry_result.valid,
                g.geometry_reads, g.hw.last_fault.flags, f.error, x.result, y.result);
            return 1;
        }
        assert(pthread_mutex_destroy(&g.hw.fence_lock) == 0);
    }
    test_joint_profile();
    test_joint_completion();
    test_geometry_completion();
    test_geometry_cleanup();
    test_pair_reset();
    test_pair_fault_order();
    puts("completion race: PASS");
    return 0;
}
