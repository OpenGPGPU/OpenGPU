/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_FRAGMENT_PUBLICATION_H
#define OPENGPU_FRAGMENT_PUBLICATION_H

#ifndef __KERNEL__
#include <stdbool.h>
#endif
#include "gpu_abi.h"
#include "opengpu_fragment_publication_abi.h"

/* Addresses are in the submitting VM. The publisher owns allocation bounds,
 * physical aliases, GFS1/scratch exclusion and retention through drain. */
struct opengpu_fragment_publication_desc {
    u32 context, pass, generation;
    u32 image_version, image_base;
    unsigned long long image_limit;
    u32 storage_version, storage_base;
    u32 counter_version, counter_base;
};

/* Only GIR2 uses this encoder. Leave the destination untouched on failure. */
static inline bool opengpu_encode_fragment_publication(
    struct opengpu_fragment_publication *out, u32 address,
    const struct opengpu_fragment_publication_desc *d)
{
    struct opengpu_fragment_publication record = {{0}};
    const unsigned long long end = 1ULL << 32;
    struct span { u32 base; unsigned long long limit; } ranges[4];
    unsigned count = 0, i, j;

    if (!d || !out || (!d->storage_version && !d->counter_version) ||
        d->storage_version > 2 || d->counter_version > 2 ||
        (!d->storage_version && d->storage_base) ||
        (!d->counter_version && d->counter_base))
        return false;
    ranges[count++] = (struct span){address,
        (unsigned long long)address + OPENGPU_FRAGMENT_PUBLICATION_BYTES};
    if (d->image_version) {
        if (d->image_version != 1 || d->image_limit <= d->image_base ||
            (d->image_limit - d->image_base) % 256)
            return false;
        ranges[count++] = (struct span){d->image_base, d->image_limit};
    } else if (d->image_base || d->image_limit) {
        return false;
    }
    if (d->storage_version)
        ranges[count++] = (struct span){d->storage_base,
            (unsigned long long)d->storage_base + OPENGPU_FRAGMENT_PUBLICATION_STORAGE_BYTES};
    if (d->counter_version)
        ranges[count++] = (struct span){d->counter_base,
            (unsigned long long)d->counter_base + OPENGPU_FRAGMENT_PUBLICATION_COUNTER_BYTES};
    for (i = 0; i < count; ++i) {
        if (ranges[i].base % OPENGPU_FRAGMENT_PUBLICATION_ALIGNMENT ||
            ranges[i].limit > end)
            return false;
        for (j = 0; j < i; ++j)
            if (ranges[i].base < ranges[j].limit && ranges[j].base < ranges[i].limit)
                return false;
    }

    record.words[0] = OPENGPU_FRAGMENT_PUBLICATION_MAGIC;
    record.words[1] = OPENGPU_FRAGMENT_PUBLICATION_BYTES;
    record.words[2] = OPENGPU_FRAGMENT_PUBLICATION_VERSION;
    record.words[OPENGPU_FRAGMENT_PUBLICATION_IDENTITY_CONTEXT_WORD] = d->context;
    record.words[OPENGPU_FRAGMENT_PUBLICATION_IDENTITY_PASS_WORD] = d->pass;
    record.words[OPENGPU_FRAGMENT_PUBLICATION_IDENTITY_GENERATION_WORD] = d->generation;
    record.words[OPENGPU_FRAGMENT_PUBLICATION_STAGE_WORD] = OPENGPU_FRAGMENT_PUBLICATION_STAGE_FRAGMENT;
    record.words[OPENGPU_FRAGMENT_PUBLICATION_TABLE_VERSION_WORD] = d->image_version;
    record.words[OPENGPU_FRAGMENT_PUBLICATION_TABLE_BASE_WORD] = d->image_base;
    record.words[OPENGPU_FRAGMENT_PUBLICATION_TABLE_LIMIT_WORD] = (u32)d->image_limit;
    record.words[OPENGPU_FRAGMENT_PUBLICATION_TABLE_LIMIT_WORD + 1] = (u32)(d->image_limit >> 32);
    record.words[OPENGPU_FRAGMENT_PUBLICATION_STORAGE_VERSION_WORD] = d->storage_version;
    record.words[OPENGPU_FRAGMENT_PUBLICATION_STORAGE_BASE_WORD] = d->storage_base;
    record.words[OPENGPU_FRAGMENT_PUBLICATION_COUNTER_VERSION_WORD] = d->counter_version;
    record.words[OPENGPU_FRAGMENT_PUBLICATION_COUNTER_BASE_WORD] = d->counter_base;
    *out = record;
    return true;
}
#endif
