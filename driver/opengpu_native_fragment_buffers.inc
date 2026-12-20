// SPDX-License-Identifier: GPL-2.0
/* Private GIR2 publication for a checked native GFS state. Included after
 * the native job's little-endian word and relocation helpers. */
#include "opengpu_fragment_publication.h"
#include "opengpu_storage_descriptor.h"

struct fragment_buffer_mapping {
    u32 resource;
    u64 base, limit, allocation_base, allocation_limit;
};

static int fragment_buffer_map(struct opengpu_private_snapshot *owner,
    const struct opengpu_native_job_copy *copy, const struct opengpu_native_job_source *s,
    const struct drm_opengpu_native_fragment_buffers *b, unsigned slot,
    struct fragment_buffer_mapping *map, unsigned char *record)
{
    const bool counter = slot == 4;
    const struct drm_opengpu_compute_uniform_view *view = counter ? &b->counter : &b->storage[slot];
    struct opengpu_native_frame_backing backing = {0};
    const u64 page_mask = 4095;
    u32 words[OPENGPU_STORAGE_DESCRIPTOR_WORDS];
    u64 page, bytes;
    int ret = copy->resolve(copy->context, view->handle, &backing);
    if (ret) return ret;
    if (!backing.bytes || ((backing.bytes | backing.physical) & page_mask) ||
        backing.bytes > (1ULL << 32) || backing.physical > (1ULL << 32) - backing.bytes ||
        !view->bytes || view->offset >= backing.bytes || view->bytes > backing.bytes - view->offset)
        return -EINVAL;

    page = view->offset & ~page_mask;
    map->base = view->offset - page;
    map->limit = map->base + view->bytes;
    map->allocation_base = map->base & ~63ULL;
    map->allocation_limit = (map->limit + 63) & ~63ULL;
    bytes = (map->limit + page_mask) & ~page_mask;
    if ((u64)(size_t)bytes != bytes) return -ERANGE;
    /* The page-aligned VA will preserve the alignment and line bounds
     * checked here. Only the descriptor's logical view is shader-visible. */
    const struct opengpu_storage_descriptor descriptor = {
        .context=s->context, .pass=s->pass, .generation=s->generation,
        .binding=counter ? 0 : slot,
        .base=map->base, .limit=map->limit,
        .allocation_base=map->allocation_base, .allocation_limit=map->allocation_limit,
        .readable=counter || (b->readable & (1u << slot)),
        .writable=counter || (b->writable & (1u << slot)),
    };
    if (!(counter ? opengpu_encode_atomic_counter_descriptor(words, &descriptor) :
                    opengpu_encode_storage_descriptor(words, &descriptor))) return -EINVAL;
    for (unsigned i=0; i<OPENGPU_STORAGE_DESCRIPTOR_WORDS; i++) put(record, i, words[i]);
    ret = opengpu_private_snapshot_resource(owner, bytes, &map->resource);
    if (ret) return ret;
    return opengpu_private_snapshot_resource_map(owner, map->resource, 0,
        backing.physical + page, bytes, descriptor.writable);
}

static int fragment_buffer_relocate(struct opengpu_private_snapshot *owner,
    u32 segment, size_t offset, const struct fragment_buffer_mapping *map)
{
    const u32 words[] = {OPENGPU_STORAGE_DESCRIPTOR_BASE_WORD, OPENGPU_STORAGE_DESCRIPTOR_LIMIT_WORD,
        OPENGPU_STORAGE_DESCRIPTOR_ALLOCATION_BASE_WORD, OPENGPU_STORAGE_DESCRIPTOR_ALLOCATION_LIMIT_WORD};
    const u64 addends[] = {map->base, map->limit, map->allocation_base, map->allocation_limit};
    for (unsigned i=0; i<4; i++) {
        int ret = opengpu_private_snapshot_relocate_resource(owner, segment, offset + 4u*words[i],
            map->resource, addends[i], i & 1 ? OPENGPU_PRIVATE_SNAPSHOT_LIMIT33 : OPENGPU_PRIVATE_SNAPSHOT_VA32);
        if (ret) return ret;
    }
    return 0;
}

static int native_fragment_buffers_append(struct opengpu_private_snapshot *owner,
    const struct opengpu_native_job_copy *copy, const struct opengpu_native_job_source *s,
    u32 handle, u32 states)
{
    const struct drm_opengpu_native_fragment_buffers *b = &s->fragment_buffers[handle];
    const bool storage = b->readable || b->writable;
    const bool counter = b->counter.handle != 0;
    const u32 version = s->fragment_buffer_bounds ? 2 : 1;
    const u32 storage_offset = OPENGPU_FRAGMENT_PUBLICATION_BYTES;
    const u32 counter_offset = storage_offset + (storage ? OPENGPU_FRAGMENT_PUBLICATION_STORAGE_BYTES : 0);
    const u32 bytes = counter_offset + (counter ? OPENGPU_FRAGMENT_PUBLICATION_COUNTER_BYTES : 0);
    const struct opengpu_fragment_publication_desc desc = {
        .context=s->context, .pass=s->pass, .generation=s->generation,
        .storage_version=storage ? version : 0, .storage_base=storage ? storage_offset : 0,
        .counter_version=counter ? version : 0, .counter_base=counter ? counter_offset : 0,
    };
    struct opengpu_fragment_publication root;
    struct fragment_buffer_mapping mappings[5];
    unsigned char data[OPENGPU_FRAGMENT_PUBLICATION_BYTES + OPENGPU_FRAGMENT_PUBLICATION_STORAGE_BYTES +
        OPENGPU_FRAGMENT_PUBLICATION_COUNTER_BYTES] = {0};
    u32 segment;
    int ret;

    /* Root and enabled tables occupy a single read-only, non-executable
     * segment. Staging offsets become VAs only during owner preparation. */
    if (!opengpu_encode_fragment_publication(&root, 0, &desc)) return -EINVAL;
    for (unsigned i=0; i<OPENGPU_FRAGMENT_PUBLICATION_WORDS; i++) put(data, i, root.words[i]);
    for (unsigned i=0; i<5; i++) {
        if (i==4 ? !counter : !b->storage[i].handle) continue;
        u32 at = i==4 ? counter_offset : storage_offset + i*4u*OPENGPU_STORAGE_DESCRIPTOR_WORDS;
        ret = fragment_buffer_map(owner, copy, s, b, i, &mappings[i], data + at);
        if (ret) return ret;
    }
    ret = opengpu_private_snapshot_append(owner, data, bytes, &segment);
    if (!ret && storage)
        ret = reloc(owner, segment, 0, OPENGPU_FRAGMENT_PUBLICATION_STORAGE_BASE_WORD, segment, storage_offset, false);
    if (!ret && counter)
        ret = reloc(owner, segment, 0, OPENGPU_FRAGMENT_PUBLICATION_COUNTER_BASE_WORD, segment, counter_offset, false);
    for (unsigned i=0; !ret && i<5; i++) {
        if (i==4 ? !counter : !b->storage[i].handle) continue;
        u32 at = i==4 ? counter_offset : storage_offset + i*4u*OPENGPU_STORAGE_DESCRIPTOR_WORDS;
        ret = fragment_buffer_relocate(owner, segment, at, &mappings[i]);
    }
    if (ret) return ret;
    return reloc(owner, states, (u64)handle*512u, F(IMAGE_ADDRESS), segment, 0, false);
}
