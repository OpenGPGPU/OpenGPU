// SPDX-License-Identifier: GPL-2.0
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/types.h>
#include <asm/byteorder.h>
#include "gpu_abi.h"
#include "opengpu_protected_feedback.h"

#define OPENGPU_FEEDBACK_LIMIT (1ULL << 32)

bool opengpu_feedback_layout_valid(const struct opengpu_feedback_layout *layout)
{
    unsigned i, max_components, active;

    if (layout->kind > 2 || !layout->buffers || layout->buffers > OPENGPU_TF_BINDINGS ||
        (layout->interleaved && layout->buffers != 1))
        return false;
    max_components = layout->interleaved ? OPENGPU_TF_INTERLEAVED_COMPONENTS :
        OPENGPU_TF_SEPARATE_COMPONENTS;
    for (i = 0; i < OPENGPU_TF_BINDINGS; i++) {
        u32 base = layout->views[i].base;
        u64 limit = layout->views[i].limit;

        if (i >= layout->buffers) {
            if (layout->components[i] || base || limit)
                return false;
        } else if (!layout->components[i] || layout->components[i] > max_components ||
                   ((base | limit) & 3u) || base > limit || limit > OPENGPU_FEEDBACK_LIMIT) {
            return false;
        }
    }
    for (i = 0; i < OPENGPU_TF_INTERLEAVED_COMPONENTS; i++) {
        if (layout->interleaved)
            active = i < layout->components[0];
        else
            active = i / OPENGPU_TF_SEPARATE_COMPONENTS < layout->buffers &&
                i % OPENGPU_TF_SEPARATE_COMPONENTS < layout->components[i / OPENGPU_TF_SEPARATE_COMPONENTS];
        if (active ? layout->selectors[i] >= OPENGPU_FEEDBACK_SOURCE_WORDS : layout->selectors[i] != 0)
            return false;
    }
    return true;
}

/* The kernel starts counters at zero and describes an append by retaining its
 * original view and committed cursor. Only complete primitives advance it. */
static bool feedback_checkpoint_valid(const struct opengpu_feedback_layout *layout,
    const struct opengpu_feedback_checkpoint *checkpoint)
{
    u32 kind_width = layout->kind + 1;
    unsigned i;

    /* At least one word is written per vertex, so the 32-bit views bound
     * these products even when decoding a forged 64-bit counter. */
    if (checkpoint->status > 4 || checkpoint->primitives > OPENGPU_FEEDBACK_LIMIT / 4 ||
        checkpoint->vertices != checkpoint->primitives * kind_width)
        return false;
    for (i = 0; i < OPENGPU_TF_BINDINGS; i++) {
        u32 stride = layout->components[i] * 4u;
        u64 bytes = layout->views[i].limit - layout->views[i].base;

        if (i >= layout->buffers) {
            if (checkpoint->offsets[i])
                return false;
        } else if (checkpoint->vertices * stride > bytes ||
                   checkpoint->offsets[i] != checkpoint->vertices * stride) {
            return false;
        }
    }
    return true;
}

static bool feedback_control_valid(const struct opengpu_feedback_control *control)
{
    return control && control->action <= OPENGPU_TF_ACTION_EVICT &&
        control->context && control->cookie && control->program && (control->root & GPU_SATP_ENABLE) &&
        opengpu_feedback_layout_valid(&control->layout) &&
        feedback_checkpoint_valid(&control->layout, &control->checkpoint) &&
        (control->action != OPENGPU_TF_ACTION_BEGIN ||
         (!control->checkpoint.vertices && !control->checkpoint.status && !control->checkpoint.paused));
}

static u32 feedback_expected_flags(u32 action)
{
    u32 flags = OPENGPU_TF_DATA_RECORD_COMPLETE | OPENGPU_TF_DATA_APPLIED;

    if (action != OPENGPU_TF_ACTION_END && action != OPENGPU_TF_ACTION_EVICT)
        flags |= OPENGPU_TF_DATA_ACTIVE;
    return flags;
}

static void feedback_write_record(const struct opengpu_feedback_control *control,
    struct opengpu_transform_feedback_record *record)
{
    const struct opengpu_feedback_layout *layout = &control->layout;
    const struct opengpu_feedback_checkpoint *checkpoint = &control->checkpoint;
    unsigned i;

    memset(record, 0, sizeof(*record));
    record->magic = cpu_to_le32(OPENGPU_TF_RECORD_MAGIC);
    record->bytes = cpu_to_le32(OPENGPU_TF_RECORD_BYTES);
    record->version = cpu_to_le32(OPENGPU_TF_RECORD_VERSION);
    record->action = cpu_to_le32(control->action);
    record->context = cpu_to_le32(control->context);
    record->cookie = cpu_to_le32(control->cookie);
    record->program = cpu_to_le32(control->program);
    record->root = cpu_to_le32(control->root);
    record->kind = cpu_to_le32(layout->kind);
    record->layout_flags = cpu_to_le32((layout->interleaved ? OPENGPU_TF_LAYOUT_INTERLEAVED : 0) |
        (checkpoint->paused ? OPENGPU_TF_LAYOUT_PAUSED : 0));
    record->buffers = cpu_to_le32(layout->buffers);
    for (i = 0; i < OPENGPU_TF_BINDINGS; i++) {
        record->components[i] = cpu_to_le32(layout->components[i]);
        record->views[i].base = cpu_to_le32(layout->views[i].base);
        record->views[i].limit_lo = cpu_to_le32((u32)layout->views[i].limit);
        record->views[i].limit_hi = cpu_to_le32((u32)(layout->views[i].limit >> 32));
        record->offsets[i].lo = cpu_to_le32((u32)checkpoint->offsets[i]);
        record->offsets[i].hi = cpu_to_le32((u32)(checkpoint->offsets[i] >> 32));
    }
    record->primitives_lo = cpu_to_le32((u32)checkpoint->primitives);
    record->primitives_hi = cpu_to_le32((u32)(checkpoint->primitives >> 32));
    record->vertices_lo = cpu_to_le32((u32)checkpoint->vertices);
    record->vertices_hi = cpu_to_le32((u32)(checkpoint->vertices >> 32));
    record->state_status = cpu_to_le32(checkpoint->status);
    for (i = 0; i < OPENGPU_TF_INTERLEAVED_COMPONENTS; i++)
        record->selectors[i] = cpu_to_le32(layout->selectors[i]);
}

int opengpu_feedback_control_encode(const struct opengpu_feedback_control *control, u32 address,
    struct opengpu_transform_feedback_record *record, struct opengpu_feedback_command *command)
{
    u64 limit = (u64)address + OPENGPU_TF_RECORD_BYTES;

    if (!record || !command || !feedback_control_valid(control) ||
        (address & (OPENGPU_TF_RECORD_ALIGNMENT - 1u)) || limit > OPENGPU_FEEDBACK_LIMIT)
        return -EINVAL;
    feedback_write_record(control, record);
    *command = (struct opengpu_feedback_command) {
        .address = address, .limit_lo = (u32)limit, .limit_hi = (u32)(limit >> 32),
        .bytes = OPENGPU_TF_RECORD_BYTES, .context = control->context,
        .cookie = control->cookie, .program = control->program,
        .expected_flags = feedback_expected_flags(control->action),
    };
    return 0;
}

static u64 feedback_read64(__le32 lo, __le32 hi)
{
    return (u64)le32_to_cpu(lo) | ((u64)le32_to_cpu(hi) << 32);
}

int opengpu_feedback_control_decode(const struct opengpu_feedback_control *control,
    const struct opengpu_transform_feedback_record *record, u64 completion_flags,
    struct opengpu_feedback_checkpoint *checkpoint)
{
    struct opengpu_transform_feedback_record expected;
    struct opengpu_feedback_checkpoint result = {0};
    bool paused, can_advance;
    unsigned i;

    if (!record || !checkpoint || !feedback_control_valid(control))
        return -EINVAL;
    if (completion_flags != feedback_expected_flags(control->action) ||
        le32_to_cpu(record->operation_flags) != completion_flags || le32_to_cpu(record->operation_status))
        return -EIO;
    feedback_write_record(control, &expected);
    paused = control->action == OPENGPU_TF_ACTION_PAUSE || control->action == OPENGPU_TF_ACTION_EVICT ||
        (control->action == OPENGPU_TF_ACTION_RESTORE && control->checkpoint.paused);
    if (paused)
        expected.layout_flags |= cpu_to_le32(OPENGPU_TF_LAYOUT_PAUSED);
    else
        expected.layout_flags &= cpu_to_le32(~OPENGPU_TF_LAYOUT_PAUSED);
    /* The command may advance counters or change the pause bit. Addresses and
     * selectors must still be exactly the kernel's resolved capture layout. */
    if (memcmp(record, &expected, offsetof(struct opengpu_transform_feedback_record, offsets)) ||
        record->root != expected.root ||
        memcmp(record->reserved44, expected.reserved44, sizeof(record->reserved44)) ||
        memcmp(record->selectors, expected.selectors, sizeof(record->selectors)) ||
        memcmp(record->reserved112, expected.reserved112, sizeof(record->reserved112)))
        return -EIO;

    for (i = 0; i < OPENGPU_TF_BINDINGS; i++)
        result.offsets[i] = feedback_read64(record->offsets[i].lo, record->offsets[i].hi);
    result.primitives = feedback_read64(record->primitives_lo, record->primitives_hi);
    result.vertices = feedback_read64(record->vertices_lo, record->vertices_hi);
    result.status = le32_to_cpu(record->state_status);
    result.paused = paused;
    can_advance = control->action == OPENGPU_TF_ACTION_PAUSE ||
        (control->action == OPENGPU_TF_ACTION_END && !control->checkpoint.paused);
    if (!feedback_checkpoint_valid(&control->layout, &result) ||
        result.vertices < control->checkpoint.vertices ||
        (control->checkpoint.status && result.status != control->checkpoint.status) ||
        (control->action == OPENGPU_TF_ACTION_END && result.status) ||
        (!can_advance &&
         (result.vertices != control->checkpoint.vertices || result.status != control->checkpoint.status)))
        return -EIO;
    *checkpoint = result;
    return 0;
}
