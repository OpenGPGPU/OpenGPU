// SPDX-License-Identifier: GPL-2.0
/* Private GIR1/GIR2 publication for a checked native GFS state. Included after
 * the native job's little-endian word and relocation helpers. */
#include "opengpu_fragment_publication.h"
#include "opengpu_storage_descriptor.h"
#include "opengpu_image_view_descriptor.h"

#define FRAGMENT_IMAGE_UNIT_BYTES (4u * OPENGPU_COMPUTE_IMAGE_DESCRIPTOR_WORDS)
#define FRAGMENT_IMAGE_TABLE_BYTES (OPENGPU_COMPUTE_IMAGE_UNITS * FRAGMENT_IMAGE_UNIT_BYTES)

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

static int fragment_image_map(struct opengpu_private_snapshot *owner,
    const struct opengpu_native_job_copy *copy, const struct opengpu_native_job_source *s,
    const struct drm_opengpu_compute_image_view *v, unsigned unit,
    struct fragment_buffer_mapping *map, unsigned char *record)
{
    struct opengpu_native_frame_backing backing = {0};
    const u64 page = v->offset & ~4095ULL;
    unsigned long long end;
    u32 words[OPENGPU_COMPUTE_IMAGE_DESCRIPTOR_WORDS];
    u64 bytes;
    int ret;
    if (!v->slot) {
        /* Unbound GIU1 records retain their identity and unit number. */
        put(record, 0, 0x47495501u); put(record, 1, FRAGMENT_IMAGE_UNIT_BYTES); put(record, 2, 1);
        put(record, 3, s->context); put(record, 4, s->pass); put(record, 5, s->generation);
        put(record, 6, unit);
        return 0;
    }
    ret = copy->resolve(copy->context, v->slot, &backing);
    if (ret) return ret;
    if (((backing.bytes | backing.physical) & 4095u) || backing.bytes > (1ULL << 32) ||
        backing.physical > (1ULL << 32) - backing.bytes ||
        !opengpu_build_image_view_descriptor(words, v, s->context, s->pass, s->generation,
            OPENGPU_FRAGMENT_PUBLICATION_STAGE_FRAGMENT, unit, 0, backing.bytes, &end))
        return -EINVAL;
    /* Publish only the cache lines covering this level, even if the
     * containing GEM has additional levels in the same mapped pages. */
    map->base = v->offset - page;
    map->allocation_base = map->base & ~63ULL;
    map->allocation_limit = (end - page + 63) & ~63ULL;
    bytes = (map->allocation_limit + 4095) & ~4095ULL;
    if ((u64)(size_t)bytes != bytes) return -ERANGE;
    for (unsigned i=0; i<OPENGPU_COMPUTE_IMAGE_DESCRIPTOR_WORDS; i++) put(record, i, words[i]);
    ret = opengpu_private_snapshot_resource(owner, bytes, &map->resource);
    if (ret) return ret;
    return opengpu_private_snapshot_resource_map(owner, map->resource, 0,
        backing.physical + page, bytes, !!(v->flags & OPENGPU_COMPUTE_IMAGE_WRITE));
}

static int fragment_image_relocate(struct opengpu_private_snapshot *owner,
    u32 segment, size_t offset, const struct fragment_buffer_mapping *map)
{
    /* GIU1 view.allocationBase, view.allocationLimit and view.base. */
    const u32 words[] = {22, 23, 25};
    const u64 addends[] = {map->allocation_base, map->allocation_limit, map->base};
    for (unsigned i=0; i<3; i++) {
        int ret = opengpu_private_snapshot_relocate_resource(owner, segment, offset + 4u*words[i],
            map->resource, addends[i], i==1 ? OPENGPU_PRIVATE_SNAPSHOT_LIMIT33 : OPENGPU_PRIVATE_SNAPSHOT_VA32);
        if (ret) return ret;
    }
    return 0;
}

static int native_fragment_buffers_append(struct opengpu_private_snapshot *owner,
    const struct opengpu_native_job_copy *copy, const struct opengpu_native_job_source *s,
    u32 handle, u32 states)
{
    const struct drm_opengpu_native_fragment_buffers *b = opengpu_native_job_fragment_buffers(s, handle);
    const bool images = opengpu_native_job_image_mask(s, handle, OPENGPU_COMPUTE_IMAGE_READ | OPENGPU_COMPUTE_IMAGE_WRITE);
    const bool storage = b->readable || b->writable;
    const bool counter = b->counter.handle != 0;
    const u32 version = s->fragment_buffer_bounds ? 2 : 1;
    const u32 storage_offset = OPENGPU_FRAGMENT_PUBLICATION_BYTES;
    const u32 counter_offset = storage_offset + (storage ? OPENGPU_FRAGMENT_PUBLICATION_STORAGE_BYTES : 0);
    const u32 image_offset = counter_offset + (counter ? OPENGPU_FRAGMENT_PUBLICATION_COUNTER_BYTES : 0);
    const u32 bytes = image_offset + (images ? FRAGMENT_IMAGE_TABLE_BYTES : 0);
    const struct opengpu_fragment_publication_desc desc = {
        .context=s->context, .pass=s->pass, .generation=s->generation,
        .image_version=images ? 1 : 0, .image_base=images ? image_offset : 0, .image_limit=images ? bytes : 0,
        .storage_version=storage ? version : 0, .storage_base=storage ? storage_offset : 0,
        .counter_version=counter ? version : 0, .counter_base=counter ? counter_offset : 0,
    };
    struct opengpu_fragment_publication root;
    struct fragment_buffer_mapping mappings[5 + OPENGPU_COMPUTE_IMAGE_UNITS];
    unsigned char *data;
    u32 segment;
    int ret;

    /* Root and enabled tables occupy a single read-only, non-executable
     * segment. Staging offsets become VAs only during owner preparation. */
    if (!opengpu_encode_fragment_root(&root, 0, &desc)) return -EINVAL;
    data = kvzalloc(bytes, GFP_KERNEL);
    if (!data) return -ENOMEM;
    for (unsigned i=0; i<OPENGPU_FRAGMENT_PUBLICATION_WORDS; i++) put(data, i, root.words[i]);
    for (unsigned i=0; i<5; i++) {
        if (i==4 ? !counter : !b->storage[i].handle) continue;
        u32 at = i==4 ? counter_offset : storage_offset + i*4u*OPENGPU_STORAGE_DESCRIPTOR_WORDS;
        ret = fragment_buffer_map(owner, copy, s, b, i, &mappings[i], data + at);
        if (ret) goto done;
    }
    if (images) for (unsigned i=0; i<OPENGPU_COMPUTE_IMAGE_UNITS; i++) {
        ret = fragment_image_map(owner, copy, s, &s->fragment_resources[handle].images[i], i,
            &mappings[5+i], data + image_offset + i*FRAGMENT_IMAGE_UNIT_BYTES);
        if (ret) goto done;
    }
    ret = opengpu_private_snapshot_append(owner, data, bytes, &segment);
    if (!ret && images)
        ret = reloc(owner, segment, 0, OPENGPU_FRAGMENT_PUBLICATION_TABLE_BASE_WORD, segment, image_offset, false);
    if (!ret && images)
        ret = reloc(owner, segment, 0, OPENGPU_FRAGMENT_PUBLICATION_TABLE_LIMIT_WORD, segment, bytes, true);
    for (unsigned i=0; !ret && images && i<OPENGPU_COMPUTE_IMAGE_UNITS; i++)
        if (s->fragment_resources[handle].images[i].slot)
            ret = fragment_image_relocate(owner, segment, image_offset + i*FRAGMENT_IMAGE_UNIT_BYTES, &mappings[5+i]);
    if (!ret && storage)
        ret = reloc(owner, segment, 0, OPENGPU_FRAGMENT_PUBLICATION_STORAGE_BASE_WORD, segment, storage_offset, false);
    if (!ret && counter)
        ret = reloc(owner, segment, 0, OPENGPU_FRAGMENT_PUBLICATION_COUNTER_BASE_WORD, segment, counter_offset, false);
    for (unsigned i=0; !ret && i<5; i++) {
        if (i==4 ? !counter : !b->storage[i].handle) continue;
        u32 at = i==4 ? counter_offset : storage_offset + i*4u*OPENGPU_STORAGE_DESCRIPTOR_WORDS;
        ret = fragment_buffer_relocate(owner, segment, at, &mappings[i]);
    }
    if (!ret) ret = reloc(owner, states, (u64)handle*512u, F(IMAGE_ADDRESS), segment, 0, false);
done:
    kvfree(data);
    return ret;
}
