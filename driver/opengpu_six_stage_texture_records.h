/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_SIX_STAGE_TEXTURE_RECORDS_H
#define OPENGPU_SIX_STAGE_TEXTURE_RECORDS_H
#include "opengpu_compute_texture_records.h"
#include "opengpu_six_stage_texture_abi.h"

/* Trusted stage captures indexed by slot. The mask distinguishes an inactive
 * slot from an active slot bound to API unit zero. */
struct opengpu_six_stage_texture_map {
    u32 active_mask;
    u32 units[OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE];
};

static inline u32 opengpu_six_stage_texture_attachment_word(u32 stage)
{
    const u32 split = OPENGPU_SIX_STAGE_TEXTURE_ATTACHMENT_STAGE_SPLIT;
    const u32 stride = OPENGPU_SIX_STAGE_TEXTURE_ATTACHMENT_STAGE_WORDS;

    return stage < split ? OPENGPU_SIX_STAGE_TEXTURE_ATTACHMENT_STAGE_LOW_BASE_WORD + stage * stride :
        OPENGPU_SIX_STAGE_TEXTURE_ATTACHMENT_STAGE_HIGH_BASE_WORD + (stage - split) * stride;
}

static inline u32 opengpu_six_stage_texture_map_word(const struct opengpu_six_stage_texture_map *map, u32 index)
{
    u32 word = 0;

    for (u32 lane = 0; lane < 4; ++lane)
        word |= map->units[index * 4 + lane] << (lane * 7);
    return word;
}

/* OR the units from a previously validated attachment map into the stage's
 * own three-word instruction permission set. */
static inline void opengpu_six_stage_texture_authorize_units(const struct opengpu_six_stage_texture_map *map, u32 units[3])
{
    for (u32 slot = 0; slot < OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE; ++slot)
        if (map->active_mask & (1u << slot))
            units[map->units[slot] / 32u] |= 1u << (map->units[slot] % 32u);
}

static inline bool opengpu_six_stage_texture_map_count(
    const struct opengpu_six_stage_texture_map *map, u32 *count)
{
    u32 seen[(OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS + 31u) / 32u] = {0};
    u32 active = 0;

    for (u32 slot = 0; slot < OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE; ++slot) {
        u32 unit = map->units[slot];
        if (!(map->active_mask & (1u << slot))) {
            if (unit)
                return false;
        } else {
            u32 bit = 1u << (unit % 32u);
            if (unit >= OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS ||
                (seen[unit / 32u] & bit))
                return false;
            seen[unit / 32u] |= bit;
            ++active;
        }
    }
    *count = active;
    return true;
}

static inline bool opengpu_six_stage_texture_namespace_valid(
    const struct opengpu_six_stage_texture_map maps[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT])
{
    u32 total = 0;

    if (!maps)
        return false;
    for (u32 stage = 0; stage < OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT; ++stage) {
        u32 active;
        if (!opengpu_six_stage_texture_map_count(&maps[stage], &active))
            return false;
        total += active;
    }
    return total <= OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS;
}

/* Word 2 remains the common layout version. The independent resource
 * reference selects the new root and binding magics. */
static inline bool opengpu_encode_six_stage_texture_root(
    u32 words[OPENGPU_SIX_STAGE_TEXTURE_ROOT_WORDS],
    const struct opengpu_compute_texture_root_config *root, u32 stage,
    const struct opengpu_six_stage_texture_map *map)
{
    u32 active;

    if (!root || !map || stage >= OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT ||
        root->count > OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE ||
        ((unsigned long long)map->active_mask >> root->count) ||
        !opengpu_six_stage_texture_map_count(map, &active) || !active ||
        !opengpu_encode_compute_texture_root(words, root))
        return false;
    words[0] = OPENGPU_SIX_STAGE_TEXTURE_ROOT_MAGIC;
    words[OPENGPU_SIX_STAGE_TEXTURE_ROOT_STAGE_WORD] = stage;
    words[OPENGPU_SIX_STAGE_TEXTURE_ROOT_ACTIVEMASK_WORD] = map->active_mask;
    for (u32 index = 0; index < OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE / 4u; ++index)
        words[OPENGPU_SIX_STAGE_TEXTURE_ROOT_APIMAP_0_WORD + index] =
            opengpu_six_stage_texture_map_word(map, index);
    return true;
}

static inline bool opengpu_encode_six_stage_texture_binding(
    u32 words[OPENGPU_SIX_STAGE_TEXTURE_BINDING_WORDS],
    const struct opengpu_compute_texture_binding_config *binding, u32 stage)
{
    return stage < OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT &&
        opengpu_encode_texture_binding_record(words, binding,
            OPENGPU_SIX_STAGE_TEXTURE_BINDING_MAGIC, stage,
            OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS);
}
#endif
