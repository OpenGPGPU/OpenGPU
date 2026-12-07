/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OPENGPU_PROTECTED_FEEDBACK_H
#define OPENGPU_PROTECTED_FEEDBACK_H

#include "opengpu_transform_feedback_transport.h"

/* Resolved kernel views in the submitting Sv32 address space. */
struct opengpu_feedback_layout {
    u32 kind, buffers;
    bool interleaved;
    u32 components[OPENGPU_TF_BINDINGS];
    u32 selectors[OPENGPU_TF_INTERLEAVED_COMPONENTS];
    struct {
        u32 base;
        u64 limit;
    } views[OPENGPU_TF_BINDINGS];
};

bool opengpu_feedback_layout_valid(const struct opengpu_feedback_layout *layout);

/* The kernel retains the original GEMs and reserves their fences. The layout
 * contains physical bounds which BUILD maps into the private draw owner. */
struct opengpu_native_feedback_source {
    struct opengpu_feedback_layout layout;
    u64 program_physical;
    u32 program_bytes, program_entry;
    u32 cookie, program;
};

struct opengpu_feedback_checkpoint {
    u64 offsets[OPENGPU_TF_BINDINGS], primitives, vertices;
    u32 status;
    bool paused;
};

/* A saved, evicted checkpoint may be restored for one protected draw.
 * On success checkpoint is replaced after the updated state is evicted. */
struct opengpu_joint_feedback_draw {
    struct opengpu_feedback_checkpoint checkpoint;
    bool restore, raster_discard;
};

struct opengpu_feedback_control {
    u32 action, context, cookie, program, root;
    struct opengpu_feedback_layout layout;
    struct opengpu_feedback_checkpoint checkpoint;
};

struct opengpu_feedback_command {
    u32 address, limit_lo, limit_hi, bytes, context, cookie, program;
    u32 expected_flags;
};

/* Original GEM views already registered as resources in a private owner.
 * The owner retains this configuration through its final acknowledged end
 * or eviction. Offsets and lengths describe the logical byte views. */
struct opengpu_private_feedback_capture {
    u32 cookie, program, kind, buffers;
    bool interleaved;
    u32 components[OPENGPU_TF_BINDINGS];
    u32 selectors[OPENGPU_TF_INTERLEAVED_COMPONENTS];
    struct {
        u32 resource;
        size_t offset, bytes;
    } targets[OPENGPU_TF_BINDINGS];
};

/* Build the private GTF1 record and matching MMIO witnesses before enqueue.
 * The caller supplies only its verified writable record address and exact
 * resolved buffer views. Failure leaves both outputs untouched. */
int opengpu_feedback_control_encode(const struct opengpu_feedback_control *control, u32 address,
    struct opengpu_transform_feedback_record *record, struct opengpu_feedback_command *command);

/* Read the final committed record after its successful IRQ and POP. Never
 * use bytes from a failed command, even when its commit line was written. */
int opengpu_feedback_control_decode(const struct opengpu_feedback_control *control,
    const struct opengpu_transform_feedback_record *record, u64 completion_flags,
    struct opengpu_feedback_checkpoint *checkpoint);

#endif
