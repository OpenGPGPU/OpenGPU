/* CPU peer for the actual DRM query implementation and unified staging. */
#include "opengpu_visibility_query_features.h"

static void compute_mmio_query_peer(struct opengpu_device *gpu, struct compute_mmio_state *m, u32 opcode)
{
    const u32 *regs = m->regs;
    const u32 address = regs[GPU_REG_UCMD_SOURCE / 4];
    const u32 root = regs[GPU_REG_UCMD_VECTOR_SATP / 4];
    const u32 context = regs[GPU_REG_UCMD_WIDTH / 4];
    const u32 cookie = regs[GPU_REG_UCMD_HEIGHT / 4];
    const u32 pattern = regs[GPU_REG_UCMD_PATTERN / 4];
    const bool counted = pattern & (1u << OPENGPU_QUERY_COUNTED_PATTERN_BIT);
    const bool end = opcode == OPENGPU_QUERY_OP_END;
    struct compute_mmio_query_scope *scope = NULL, *unused = NULL;
    struct opengpu_vm *vm;
    struct fixture_buffer_record *page;
    u32 flags, status = 0;
    u64 physical;

    assert(root & GPU_SATP_ENABLE);
    assert(root == regs[GPU_REG_UCMD_INSTRUCTION_SATP / 4]);
    assert(!(pattern & ~6u) && cookie && context &&
        !(address % OPENGPU_QUERY_RECORD_BYTES));
    assert(regs[GPU_REG_UCMD_BYTES / 4] == OPENGPU_QUERY_RECORD_BYTES);
    assert(regs[GPU_REG_UCMD_DESTINATION / 4] == address + OPENGPU_QUERY_RECORD_BYTES);
    for (vm = gpu->mmu.vms; vm; vm = vm->next)
        if ((vm->asid << GPU_SATP_ASID_SHIFT) == (root & 0x7fc00000u))
            break;
    assert(vm && (vm->root.dma >> 12) == (root & 0x000fffffu));
    physical = translate(vm, address, &flags);
    assert((flags & 0xf) == 7u); /* valid, read/write and non-executable */
    for (page = fixture_buffers; page; page = page->next)
        if (page->dma == physical)
            break;
    assert(page && page->size >= OPENGPU_QUERY_RECORD_BYTES);
    for (unsigned i = 0; i < ARRAY_SIZE(m->query_scopes); ++i) {
        struct compute_mmio_query_scope *candidate = &m->query_scopes[i];
        if (candidate->root == root && candidate->context == context)
            scope = candidate;
        if (!candidate->root)
            unused = candidate;
    }
    if (end) {
        if (!scope || scope->cookie != cookie || scope->pattern != pattern)
            status = 5;
        else {
            scope->root = 0;
            if (m->query_store_fault) {
                m->query_store_fault = false;
                status = 3;
            }
        }
    } else if (scope) {
        status = 5;
    } else if (!unused) {
        status = 6;
    } else {
        *unused = (struct compute_mmio_query_scope){root, context, cookie, pattern};
    }
    if (!status) {
        u32 *record = page->cpu;
        memset(record, 0, OPENGPU_QUERY_RECORD_BYTES);
        record[0] = counted ? OPENGPU_QUERY_COUNTED_RECORD_MAGIC : OPENGPU_QUERY_RECORD_MAGIC;
        record[1] = OPENGPU_QUERY_RECORD_BYTES;
        record[2] = context;
        record[3] = cookie + (end && m->query_bad_cookie);
        record[4] = (pattern & 2u) | end;
        record[5] = end ? counted ? 7 : 1 : 0;
        if (counted)
            record[6] = end ? 256 : 0;
        record[counted ? 7 : 6] = root;
    }
    ++m->query_commands;
    m->regs[GPU_REG_UCMD_STATUS / 4] = GPU_UCMD_STATUS_COMPLETION | GPU_UCMD_STATUS_VM_BUSY;
    m->regs[GPU_REG_UCMD_COMPLETION / 4] =
        regs[GPU_REG_UCMD_ID / 4] | ((opcode & 7u) << 8) | (1u << OPENGPU_QUERY_OPCODE_HIGH_BIT) |
        (status << 11) | (status ? 0u : 1u << 15);
    m->regs[GPU_REG_UCMD_COMPLETION_BYTES_LO / 4] = !status && end ? 3 : 0;
}

static int compute_host_visibility(struct compute_host_session *s, u32 context, u32 op, u32 id, u32 target,
                                   struct drm_opengpu_visibility_query *result)
{
    *result = (struct drm_opengpu_visibility_query){
        .version = OPENGPU_VISIBILITY_QUERY_VERSION, .operation = op,
        .context_id = context, .query_id = id, .target = target,
    };
    return opengpu_visibility_query_ioctl(&s->drm, result, &s->file);
}

static void test_compute_host_visibility(void)
{
    struct compute_host_session *s = compute_host_create(7, test_profile, ARRAY_SIZE(test_profile));
    struct drm_opengpu_visibility_query result;
    u32 second, features, predicate, counted, primary;

    assert(s);
    primary = s->context_id;
    struct compute_mmio_state *m = compute_mmio_state(&s->gpu);
    assert(compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_CREATE, 0,
        OPENGPU_VISIBILITY_QUERY_PREDICATE, &result) == -EOPNOTSUPP);
    const u32 words[] = {0x47515601, 8, 0x0b0a0908, 0x47514f01, 64, 8, 0x01001001, 31};
    const u32 caps = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_UNIFIED_RESET | GPU_CAP_PROTECTED_VM_STATE;
    memcpy(&m->regs[OPENGPU_QUERY_CAPABILITIES / 4], words, sizeof(words));
    const size_t actions = m->count;
    assert(opengpu_read_visibility_query_features(false, caps, 0x1000,
        &s->gpu, opengpu_mmio_read_callback, &features) && !features && m->count == actions);
    assert(!opengpu_read_visibility_query_features(true, caps, 0x25f,
        &s->gpu, opengpu_mmio_read_callback, &features) && m->count == actions);
    assert(opengpu_read_visibility_query_features(true, caps, 0x1000,
        &s->gpu, opengpu_mmio_read_callback, &s->gpu.hw.native_visibility_features));
    m->regs[(OPENGPU_QUERY_CAPABILITIES / 4) + 7] |= 64u;
    assert(!opengpu_read_visibility_query_features(true, caps, 0x1000,
        &s->gpu, opengpu_mmio_read_callback, &features) && !features);
    m->regs[(OPENGPU_QUERY_CAPABILITIES / 4) + 7] &= ~64u;
    assert(compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_CREATE, 0,
        OPENGPU_VISIBILITY_QUERY_SAMPLES_PASSED, &result) == -EOPNOTSUPP);
    m->regs[(OPENGPU_QUERY_CAPABILITIES / 4) + 7] |= OPENGPU_QUERY_COUNTED;
    assert(opengpu_read_visibility_query_features(true, caps, 0x1000,
        &s->gpu, opengpu_mmio_read_callback, &s->gpu.hw.native_visibility_features));
    assert(!compute_host_context_create(s, &second) && second != primary);
    assert(!compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_CREATE, 0,
        OPENGPU_VISIBILITY_QUERY_SAMPLES_PASSED, &result));
    counted = result.query_id;
    assert(!compute_host_visibility(s, second, OPENGPU_VISIBILITY_QUERY_CREATE, 0,
        OPENGPU_VISIBILITY_QUERY_CONSERVATIVE_PREDICATE, &result));
    predicate = result.query_id;
    assert(!compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_BEGIN, counted, 0, &result));
    assert(compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_BEGIN, counted, 0, &result) == -EBUSY);
    assert(!compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_RESULT, counted, 0, &result) &&
        !result.available && !result.result);
    assert(!compute_host_visibility(s, second, OPENGPU_VISIBILITY_QUERY_BEGIN, predicate, 0, &result));
    struct opengpu_render_context *context = opengpu_context_lookup(&s->render, primary);
    context->last_fence = calloc(1, sizeof(*context->last_fence));
    assert(context->last_fence);
    context->last_fence->refs = 1;
    s->wait_error = -EINTR;
    const unsigned submitted = m->query_commands;
    assert(compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_END, counted, 0, &result) == -EINTR);
    assert(m->query_commands == submitted && context->last_fence);
    s->wait_error = 0;
    dma_fence_signal(context->last_fence);
    assert(!compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_END, counted, 0, &result));
    assert(!context->last_fence);
    assert(!compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_RESULT, counted, 0, &result) &&
        result.available && result.result == ((UINT64_C(1) << 40) | 7));
    assert(!compute_host_visibility(s, second, OPENGPU_VISIBILITY_QUERY_END, predicate, 0, &result));
    assert(!compute_host_visibility(s, second, OPENGPU_VISIBILITY_QUERY_RESULT, predicate, 0, &result) &&
        result.available && result.result == 1);
    assert(!compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_BEGIN, counted, 0, &result));
    m->query_store_fault = true;
    const unsigned before_end = m->query_commands;
    assert(compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_END, counted, 0, &result) == -EIO);
    assert(m->query_commands == before_end + 2);
    assert(compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_RESULT, counted, 0, &result) == -EIO);
    assert(!compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_BEGIN, counted, 0, &result));
    m->query_bad_cookie = true;
    assert(compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_END, counted, 0, &result) == -EIO);
    m->query_bad_cookie = false;
    assert(!compute_host_visibility(s, primary, OPENGPU_VISIBILITY_QUERY_DESTROY, counted, 0, &result));
    assert(!compute_host_visibility(s, second, OPENGPU_VISIBILITY_QUERY_BEGIN, predicate, 0, &result));
    assert(!compute_host_visibility(s, second, OPENGPU_VISIBILITY_QUERY_DESTROY, predicate, 0, &result));
    assert(!compute_host_visibility(s, second, OPENGPU_VISIBILITY_QUERY_CREATE, 0,
        OPENGPU_VISIBILITY_QUERY_PREDICATE, &result));
    predicate = result.query_id;
    assert(!compute_host_visibility(s, second, OPENGPU_VISIBILITY_QUERY_BEGIN, predicate, 0, &result));
    assert(!compute_host_context_destroy(s, second));
    assert(!compute_host_context_destroy(s, primary));
    for (unsigned i = 0; i < ARRAY_SIZE(m->query_scopes); ++i)
        assert(!m->query_scopes[i].root);
    assert(!compute_host_destroy(s) && !live_allocations && !fixture_buffers);
    puts("Native visibility DRM/MMU/staging/retirement CPU transport: PASS");
}
