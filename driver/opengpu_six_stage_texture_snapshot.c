/* SPDX-License-Identifier: GPL-2.0 */
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/vmalloc.h>
#include "opengpu_compute_texture_bound_view.h"
#include "opengpu_device.h"
#include "opengpu_private_snapshot.h"
#include "opengpu_six_stage_texture_snapshot.h"
#include "opengpu_texture_image_binding_abi.h"
#include "opengpu_texture_image_level_abi.h"

#define TEXTURE_ADDRESS_END (1ULL << 32)

struct texture_binding_capture {
    struct opengpu_six_stage_texture_binding_source source;
    struct opengpu_compute_texture_level_config levels[OPENGPU_COMPUTE_TEXTURE_LEVEL_SLOTS];
    struct opengpu_compute_texture_level_config bound[OPENGPU_COMPUTE_TEXTURE_LEVEL_SLOTS];
    u32 resource;
};

struct texture_stage_capture {
    u32 count;
    struct texture_binding_capture bindings[OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE];
    struct opengpu_compute_texture_table_entry entries[OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE];
};

static int texture_capture(struct texture_stage_capture *captured,
    const struct opengpu_six_stage_texture_stage_source *source,
    const struct opengpu_six_stage_texture_map *map)
{
    if (!map->active_mask)
        return source->binding_count || source->bindings ? -EINVAL : 0;
    u32 count = source->binding_count;
    if (!source->bindings || !opengpu_compute_texture_table_bytes(count) ||
        ((u64)map->active_mask >> count))
        return -EINVAL;
    for (u32 slot = 0; slot < count; ++slot) {
        struct texture_binding_capture *binding = &captured->bindings[slot];
        const struct opengpu_six_stage_texture_binding_source value = source->bindings[slot];
        const struct drm_opengpu_compute_uniform_view *texels = &value.texels;
        if (!(map->active_mask & (1u << slot))) {
            if (texels->handle || texels->offset || texels->bytes || value.levels || value.level_count)
                return -EINVAL;
            continue;
        }
        if (!texels->handle || !texels->bytes || !value.levels || !value.level_count ||
            value.level_count > OPENGPU_COMPUTE_TEXTURE_LEVEL_SLOTS)
            return -EINVAL;
        binding->source = value;
        memcpy(binding->levels, value.levels, value.level_count * sizeof(*value.levels));
        binding->source.levels = binding->levels;
        for (u32 i = 1; i < value.level_count; ++i) {
            const struct opengpu_compute_texture_level_config level = binding->levels[i];
            u32 j = i;
            for (; j > 0 && binding->levels[j - 1].level > level.level; --j)
                binding->levels[j] = binding->levels[j - 1];
            binding->levels[j] = level;
        }
    }
    captured->count = count;
    return 0;
}

static int texture_map_binding(struct opengpu_private_snapshot *owner, struct texture_binding_capture *binding,
    struct opengpu_compute_texture_table_entry *entry, opengpu_six_stage_texture_resolve resolve, void *resolve_context)
{
    const struct opengpu_six_stage_texture_binding_source *source = &binding->source;
    const struct drm_opengpu_compute_uniform_view *texels = &source->texels;
    struct opengpu_native_frame_backing backing;
    const u64 page_mask = OPENGPU_MMU_PAGE_SIZE - 1u;
    u64 page_offset = texels->offset & ~page_mask;
    u32 delta = texels->offset & page_mask;
    u64 mapped = ((u64)delta + texels->bytes + page_mask) & ~page_mask;
    int ret = resolve(resolve_context, texels, &backing);

    if (ret)
        return ret;
    if (!backing.bytes || ((backing.physical | backing.bytes) & page_mask) ||
        backing.bytes > TEXTURE_ADDRESS_END || backing.physical > TEXTURE_ADDRESS_END - backing.bytes ||
        page_offset > backing.bytes || mapped > backing.bytes - page_offset || mapped > (u64)~(size_t)0 ||
        !opengpu_compute_texture_bound_view(entry, binding->bound, OPENGPU_COMPUTE_TEXTURE_LEVEL_SLOTS,
            &source->image, &source->sampler, source->levels, source->level_count, delta, texels->bytes) ||
        binding->bound[0].level != entry->image.base_level)
        return -EINVAL;
    if (entry->image.target != OPENGPU_TEXTURE_BUFFER_TARGET && entry->sampler.min_filter >= 2u &&
        !opengpu_validate_compute_texture_levels(&entry->image, entry->levels, entry->level_count,
                                                 entry->image.base_level, true))
        return -EINVAL;
    ret = opengpu_private_snapshot_resource(owner, (size_t)mapped, &binding->resource);
    if (ret)
        return ret;
    return opengpu_private_snapshot_resource_map(owner, binding->resource, 0,
                                                 backing.physical + page_offset, (size_t)mapped, false);
}

struct texture_relocation {
    u32 word;
    bool limit;
};

static int texture_relocate(struct opengpu_private_snapshot *owner, u32 source, u32 record,
    u32 target, bool resource, const struct texture_relocation *fields, u32 count)
{
    for (u32 i = 0; i < count; ++i) {
        size_t offset = record + 4u * fields[i].word;
        u32 lo, hi = 0;
        int ret = opengpu_private_snapshot_read32(owner, source, offset, &lo);
        if (!ret && fields[i].limit)
            ret = opengpu_private_snapshot_read32(owner, source, offset + 4, &hi);
        if (ret)
            return ret;
        u64 addend = ((u64)hi << 32) | lo;
        enum opengpu_private_snapshot_relocation kind =
            fields[i].limit ? OPENGPU_PRIVATE_SNAPSHOT_LIMIT33 : OPENGPU_PRIVATE_SNAPSHOT_VA32;
        ret = resource ?
            opengpu_private_snapshot_relocate_resource(owner, source, offset, target, addend, kind) :
            opengpu_private_snapshot_relocate(owner, source, offset, target, addend, kind);
        if (ret)
            return ret;
    }
    return 0;
}

static int texture_relocate_stage(struct opengpu_private_snapshot *owner, u32 segment,
    const struct texture_stage_capture *stage)
{
    static const struct texture_relocation root[] = {
        {OPENGPU_SIX_STAGE_TEXTURE_ROOT_BINDINGSBASE_WORD, false},
        {OPENGPU_SIX_STAGE_TEXTURE_ROOT_BINDINGSLIMIT_WORD, true},
        {OPENGPU_SIX_STAGE_TEXTURE_ROOT_IMAGESBASE_WORD, false},
        {OPENGPU_SIX_STAGE_TEXTURE_ROOT_IMAGESLIMIT_WORD, true},
        {OPENGPU_SIX_STAGE_TEXTURE_ROOT_SAMPLERSBASE_WORD, false},
        {OPENGPU_SIX_STAGE_TEXTURE_ROOT_SAMPLERSLIMIT_WORD, true},
    };
    static const struct texture_relocation image_levels[] = {
        {OPENGPU_TEXTURE_IMAGE_BINDING_LEVELSBASE_WORD, false},
        {OPENGPU_TEXTURE_IMAGE_BINDING_LEVELSLIMIT_WORD, true},
    };
    static const struct texture_relocation image_data[] = {
        {OPENGPU_TEXTURE_IMAGE_BINDING_ALLOCATIONBASE_WORD, false},
        {OPENGPU_TEXTURE_IMAGE_BINDING_ALLOCATIONLIMIT_WORD, true},
    };
    static const struct texture_relocation level_data[] = {
        {OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_ALLOCATIONBASE_WORD, false},
        {OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_ALLOCATIONLIMIT_WORD, true},
        {OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BASE_WORD, false},
    };
    u32 samplers, images, levels;
    int ret = opengpu_private_snapshot_read32(owner, segment,
        4u * OPENGPU_SIX_STAGE_TEXTURE_ROOT_SAMPLERSBASE_WORD, &samplers);
    if (!ret)
        ret = opengpu_private_snapshot_read32(owner, segment,
            4u * OPENGPU_SIX_STAGE_TEXTURE_ROOT_IMAGESBASE_WORD, &images);
    if (!ret)
        ret = texture_relocate(owner, segment, 0, segment, false, root, samplers ? 6 : 4);
    if (ret)
        return ret;
    for (u32 slot = 0; slot < stage->count; ++slot) {
        const struct opengpu_compute_texture_table_entry *entry = &stage->entries[slot];
        u32 image = images + OPENGPU_TEXTURE_IMAGE_BINDING_BYTES * slot;
        u32 resource = stage->bindings[slot].resource;
        if (!entry->present)
            continue;
        ret = opengpu_private_snapshot_read32(owner, segment,
            image + 4u * OPENGPU_TEXTURE_IMAGE_BINDING_LEVELSBASE_WORD, &levels);
        if (!ret)
            ret = texture_relocate(owner, segment, image, segment, false, image_levels, 2);
        if (!ret)
            ret = texture_relocate(owner, segment, image, resource, true, image_data, 2);
        if (ret)
            return ret;
        for (u32 i = 0; i < entry->level_count; ++i) {
            u32 record = levels + OPENGPU_TEXTURE_IMAGE_LEVEL_BYTES * entry->levels[i].level;
            ret = texture_relocate(owner, segment, record, resource, true, level_data, 3);
            if (ret)
                return ret;
        }
    }
    return 0;
}

/* Check the same private namespace used to build the ordinary draw roots.
 * Vertex and fragment sampler slots are direct indices on this path. */
static bool direct_texture_scope_valid(
    const struct opengpu_six_stage_texture_map maps[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT],
    const struct opengpu_six_stage_texture_stage_source stages[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT])
{
    const u32 vertex = OPENGPU_SIX_STAGE_TEXTURE_STAGE_VERTEX;
    const u32 fragment = OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT;

    if (!maps[vertex].active_mask && !maps[fragment].active_mask)
        return false;
    for (u32 stage = 0; stage < OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT; ++stage) {
        const struct opengpu_six_stage_texture_map *map = &maps[stage];
        if (stage > fragment && (map->active_mask || stages[stage].binding_count || stages[stage].bindings))
            return false;
        for (u32 i = 0; i < OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE; ++i)
            if ((map->active_mask & (1u << i)) && map->units[i] != i)
                return false;
    }
    return true;
}

static int texture_snapshot_append(struct opengpu_private_snapshot *owner,
    const struct opengpu_six_stage_texture_map maps[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT],
    const struct opengpu_six_stage_texture_stage_source stages[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT],
    u32 context, u32 pass, u32 generation, opengpu_six_stage_texture_resolve resolve,
    void *resolve_context, struct opengpu_six_stage_texture_snapshot_roots *roots, bool direct_draw)
{
    struct opengpu_six_stage_texture_map scope[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT];
    struct opengpu_six_stage_texture_snapshot_roots result = {0};
    struct texture_stage_capture *captured;
    const u32 count = direct_draw ? OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT + 1 :
        OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT;
    int ret;

    if (!maps || !stages || !resolve || !roots || opengpu_private_snapshot_build_context(owner, context))
        return -EINVAL;
    memcpy(scope, maps, sizeof(scope));
    if (!opengpu_six_stage_texture_namespace_valid(scope) ||
        (direct_draw && !direct_texture_scope_valid(scope, stages)))
        return -EINVAL;
    captured = kvcalloc(count, sizeof(*captured), GFP_KERNEL);
    if (!captured)
        return -ENOMEM;
    for (u32 stage = 0; stage < count; ++stage) {
        ret = texture_capture(&captured[stage], &stages[stage], &scope[stage]);
        if (ret)
            goto done;
    }
    for (u32 stage = 0; stage < count; ++stage) {
        struct texture_stage_capture *description = &captured[stage];
        const u32 slots = description->count;
        if (!slots)
            continue;
        for (u32 slot = 0; slot < slots; ++slot) {
            if (!(scope[stage].active_mask & (1u << slot)))
                continue;
            ret = texture_map_binding(owner, &description->bindings[slot], &description->entries[slot],
                                      resolve, resolve_context);
            if (ret)
                goto done;
        }
        size_t bytes = (size_t)opengpu_six_stage_texture_table_bytes(description->entries, slots);
        u8 *data = kvzalloc(bytes, GFP_KERNEL);
        if (!data) {
            ret = -ENOMEM;
            goto done;
        }
        if (!opengpu_build_texture_tables(data, bytes, 0, context, pass, generation,
                description->entries, slots, stage, direct_draw ? NULL : &scope[stage],
                opengpu_private_snapshot_texel_fetch_bounds(owner)))
            ret = -EINVAL;
        else
            ret = opengpu_private_snapshot_append(owner, data, bytes, &result.segments[stage]);
        kvfree(data);
        if (!ret)
            ret = texture_relocate_stage(owner, result.segments[stage], description);
        if (ret)
            goto done;
        result.stage_mask |= 1u << stage;
    }
    *roots = result;
    ret = 0;
done:
    kvfree(captured);
    return ret;
}

int opengpu_six_stage_texture_snapshot_append(struct opengpu_private_snapshot *owner,
    const struct opengpu_six_stage_texture_map maps[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT],
    const struct opengpu_six_stage_texture_stage_source stages[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT],
    u32 context, u32 pass, u32 generation, opengpu_six_stage_texture_resolve resolve,
    void *resolve_context, struct opengpu_six_stage_texture_snapshot_roots *roots)
{
    return texture_snapshot_append(owner, maps, stages, context, pass, generation, resolve,
                                   resolve_context, roots, false);
}

int opengpu_native_draw_texture_snapshot_append(struct opengpu_private_snapshot *owner,
    const struct opengpu_six_stage_texture_source *source, u32 context, u32 pass, u32 generation,
    opengpu_six_stage_texture_resolve resolve, void *resolve_context,
    struct opengpu_six_stage_texture_snapshot_roots *roots)
{
    if (!source)
        return -EINVAL;
    return texture_snapshot_append(owner, source->maps, source->stages, context, pass, generation,
                                   resolve, resolve_context, roots, true);
}
