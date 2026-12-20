#define OPENGPU_PRIVATE_SNAPSHOT_TEST_MAIN private_snapshot_regression_main
#include "opengpu_private_snapshot_test.c"
#undef OPENGPU_PRIVATE_SNAPSHOT_TEST_MAIN
#include "../opengpu_six_stage_texture_snapshot.c"

struct texture_fixture {
    struct opengpu_buffer original[2];
    struct opengpu_compute_texture_level_config *caller_levels;
    struct opengpu_compute_texture_sampler_config *caller_sampler;
    u32 resolves;
};

static int resolve_texture(void *opaque, const struct drm_opengpu_compute_uniform_view *view,
    struct opengpu_native_frame_backing *backing)
{
    struct texture_fixture *fixture = opaque;
    u32 handle = view->handle;

    ++fixture->resolves;
    if (!handle || handle > 2)
        return -ENOENT;
    /* BUILD must have captured both stages before the first source access. */
    if (fixture->caller_levels)
        fixture->caller_levels[0].base = 0xffffffffu;
    if (fixture->caller_sampler)
        fixture->caller_sampler->border_float[2] = 0xdeadc0deu;
    backing->physical = fixture->original[handle - 1].dma;
    backing->bytes = fixture->original[handle - 1].size;
    return 0;
}

static void verify_texture_stage(struct opengpu_private_snapshot *owner,
    const struct opengpu_render_context *context, u32 id, u32 stage, u32 slot, u64 physical, u32 target, u32 format,
    bool border, bool bounded)
{
    u32 root, bindings, images, image, levels, texels, base;
    u32 *leaves, pte, index;
    const struct snapshot_segment *segment = snapshot_segment_find(owner, id);
    const bool buffer = target == OPENGPU_TEXTURE_BUFFER_TARGET;
    const bool cube_array = target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY;
    const bool stencil = format == OPENGPU_TEXTURE_FORMAT_STENCIL_INDEX8;

    assert(!opengpu_private_snapshot_address(owner, id, &root));
    assert(!verify_snapshot(context->gpu, &context->vm, root, segment->backing.dma, segment->bytes));
    const u32 marker = bounded ? 0x80u : 0u;
    assert(read_word(owner, id, 0) == (0x47585202u | marker));
    assert(read_word(owner, id, 8) == (1u | marker));
    assert(read_word(owner, id, 12) == 7 && read_word(owner, id, 16) == 11 &&
           read_word(owner, id, 20) == 13 && read_word(owner, id, 24) == stage);
    assert(read_word(owner, id, 28) == 32 && read_word(owner, id, 72) == (1u << slot));
    bindings = read_word(owner, id, 32) - root;
    images = read_word(owner, id, 44) - root;
    assert(bindings == 128 && images == bindings + 32 * 64);
    assert(read_word(owner, id, 36) == root + images);
    assert(read_word(owner, id, bindings + slot * 64) == 0x47584202u);
    assert(read_word(owner, id, bindings + slot * 64 + 28) == 95);
    assert(read_word(owner, id, bindings + slot * 64 + 4 * OPENGPU_SIX_STAGE_TEXTURE_BINDING_TARGET_WORD) == target);
    assert(!read_word(owner, id, bindings));
    image = images + slot * 128;
    assert(read_word(owner, id, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_FORMAT_WORD) == format);
    levels = read_word(owner, id, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_LEVELSBASE_WORD) - root;
    assert(levels < segment->bytes && levels == images + 32 * (128 + (border ? 128 : 64)) + slot * 2048);
    texels = read_word(owner, id, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_ALLOCATIONBASE_WORD);
    assert(read_word(owner, id, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_ALLOCATIONLIMIT_WORD) ==
           texels + (buffer || stencil ? 8u : cube_array ? 1216u : 512u));
    assert(read_word(owner, id, levels + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BASE_WORD) == texels);
    if (border) {
        const u32 samplers = read_word(owner, id, 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_SAMPLERSBASE_WORD) - root;
        const u32 handle = read_word(owner, id, bindings + slot * 64 + 4 * OPENGPU_SIX_STAGE_TEXTURE_BINDING_SAMPLERHANDLE_WORD);
        assert(handle == 2 * slot);
        const u32 sampler = samplers + 64 * handle;
        assert(read_word(owner, id, sampler) == OPENGPU_TEXTURE_SAMPLER_COLOR_MAGIC);
        assert(read_word(owner, id, sampler + 4 * OPENGPU_TEXTURE_SAMPLER_STATE_WRAPS_WORD) == 3);
        assert(read_word(owner, id, sampler + 4 * OPENGPU_TEXTURE_SAMPLER_BORDERFLOAT_B_WORD) == 0x3f400000u);
        assert(read_word(owner, id, sampler + 4 * OPENGPU_TEXTURE_SAMPLER_BORDERINT_G_WORD) == 0xfffffff0u);
        assert(read_word(owner, id, 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_SAMPLERSLIMIT_WORD) == root + sampler + 128);
    }
    if (buffer) {
        assert(!read_word(owner, id, 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_SAMPLERSBASE_WORD));
        assert(!read_word(owner, id, 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_SAMPLERSLIMIT_WORD));
        assert(read_word(owner, id, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_BUFFERTEXELS_WORD) == 2);
        assert(read_word(owner, id, levels + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BUFFERBYTES_WORD) == 8);
    } else if (stencil) {
        assert(read_word(owner, id, levels + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_LAYERS_WORD) == 2);
        assert(read_word(owner, id, levels + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_LAYERPITCH_WORD) == 4);
        assert(read_word(owner, id, levels + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BLOCKBYTES_WORD) == 1);
    } else {
        assert(read_word(owner, id, levels + 128 + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BASE_WORD) ==
               texels + (cube_array ? 1024u : 256u));
        if (cube_array) {
            assert(read_word(owner, id, levels + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_LAYERS_WORD) == 2);
            assert(read_word(owner, id, levels + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_LAYERPITCH_WORD) == 64);
            assert(read_word(owner, id, levels + 128 + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_LAYERPITCH_WORD) == 16);
        }
    }
    base = texels & ~(MMU_PAGE_SIZE - 1u);
    leaves = vm_live_l1(&context->vm, base / MMU_SUPERPAGE_SIZE)->cpu;
    index = (base % MMU_SUPERPAGE_SIZE) / MMU_PAGE_SIZE;
    pte = le32_to_cpu(leaves[index]);
    assert((pte & (MMU_PTE_V | MMU_PTE_R | MMU_PTE_W | MMU_PTE_X)) == (MMU_PTE_V | MMU_PTE_R));
    assert(((u64)(pte >> 10) << 12) + texels - base == physical);
}

static void check_direct_texture_scope(struct opengpu_render_context *context, struct texture_fixture *fixture,
    const struct opengpu_six_stage_texture_binding_source *bindings, bool bounded)
{
    const u32 vs = OPENGPU_SIX_STAGE_TEXTURE_STAGE_VERTEX;
    const u32 tcs = OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS;
    const struct opengpu_six_stage_texture_snapshot_roots untouched = {.stage_mask = 0xabcdef};
    struct opengpu_six_stage_texture_source source = {0};
    struct opengpu_six_stage_texture_snapshot_roots roots = untouched;
    struct opengpu_private_snapshot *owner = opengpu_private_snapshot_create(context->gpu, context);
    const u32 before = fixture->resolves;

    assert(!IS_ERR(owner));
    assert(!opengpu_private_snapshot_texel_fetch_bounds(owner));
    if (bounded) assert(!opengpu_private_snapshot_enable_texel_fetch_bounds(owner));
    assert(opengpu_native_draw_texture_snapshot_append(owner, &source, 7, 11, 13,
        resolve_texture, fixture, &roots) == -EINVAL);
    source.stages[vs] = (struct opengpu_six_stage_texture_stage_source){bindings, 32};
    source.maps[vs].active_mask = 1u << 17;
    source.maps[vs].units[17] = 95;
    assert(opengpu_native_draw_texture_snapshot_append(owner, &source, 7, 11, 13,
        resolve_texture, fixture, &roots) == -EINVAL);
    source.maps[vs].units[17] = 17;
    source.stages[tcs] = source.stages[vs];
    assert(opengpu_native_draw_texture_snapshot_append(owner, &source, 7, 11, 13,
        resolve_texture, fixture, &roots) == -EINVAL);
    assert(fixture->resolves == before && !memcmp(&roots, &untouched, sizeof(roots)));
    source.stages[tcs] = (struct opengpu_six_stage_texture_stage_source){0};
    assert(!opengpu_native_draw_texture_snapshot_append(owner, &source, 7, 11, 13,
        resolve_texture, fixture, &roots));
    assert(roots.stage_mask == (1u << vs) && fixture->resolves == before + 1);
    assert(opengpu_private_snapshot_enable_texel_fetch_bounds(owner) == -EINVAL);
    assert(opengpu_private_snapshot_texel_fetch_bounds(owner) == bounded);
    assert(!opengpu_private_snapshot_prepare(owner));
    assert(!opengpu_private_snapshot_publish(owner));
    const u32 marker = bounded ? 0x80u : 0u;
    assert(read_word(owner, roots.segments[vs], 0) == (0x47585201u | marker));
    assert(read_word(owner, roots.segments[vs], 8) == (1u | marker));
    assert(!opengpu_private_snapshot_retire(owner));
    assert(context->references == 1 && !context->vm.reservations && !context->gpu->mmu.snapshot_leases);
}

int main(void)
{
    enum { tcs = OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS, tes = OPENGPU_SIX_STAGE_TEXTURE_STAGE_TES };
    struct opengpu_device gpu = {0};
    struct opengpu_render_context context = {.gpu = &gpu, .references = 1, .id = 7};
    struct texture_fixture fixture = {0};
    struct opengpu_six_stage_texture_map maps[6] = {0};
    struct opengpu_six_stage_texture_stage_source stages[6] = {0};
    struct opengpu_six_stage_texture_binding_source control[32] = {0}, evaluation[32] = {0};
    struct opengpu_compute_texture_level_config levels[] = {
        {.level = 1, .width = 2, .height = 2, .depth = 1, .layers = 1, .base = 256,
         .row_pitch = 8, .block_bytes = 4},
        {.level = 0, .width = 4, .height = 4, .depth = 1, .layers = 1,
         .row_pitch = 16, .block_bytes = 4},
    };
    struct opengpu_compute_texture_level_config evaluation_levels[2];
    struct opengpu_six_stage_texture_snapshot_roots roots;

    gpu.hw.capabilities = GPU_CAP_UNIFIED_COMMANDS;
    assert(!opengpu_mmu_init(&gpu));
    assert(!opengpu_mmu_vm_create(&gpu, &context.vm));
    copy_gpu = &gpu;
    for (u32 i = 0; i < 2; ++i) {
        assert(!opengpu_buffer_alloc(&gpu, &fixture.original[i], 2 * MMU_PAGE_SIZE));
        memset(fixture.original[i].cpu, 0x79 + i, fixture.original[i].size);
    }
    maps[tcs].active_mask = 1u << 17;
    maps[tcs].units[17] = 95;
    maps[tes].active_mask = 1u << 31;
    maps[tes].units[31] = 95;
    control[17] = (struct opengpu_six_stage_texture_binding_source) {
        .texels = {.handle = 1, .offset = MMU_PAGE_SIZE + 128, .bytes = 512},
        .image = {.format = OPENGPU_TEXTURE_FORMAT_RGBA8, .width = 4, .height = 4,
                  .depth = 1, .layers = 1, .max_level = 1},
        .sampler = {.min_filter = 4},
        .levels = levels, .level_count = 2,
    };
    assert(opengpu_private_snapshot_enable_texel_fetch_bounds(NULL) == -EINVAL);
    check_direct_texture_scope(&context, &fixture, control, false);
    check_direct_texture_scope(&context, &fixture, control, true);
    check_direct_texture_scope(&context, &fixture, control, false);
    evaluation[31] = control[17];
    evaluation[31].texels.handle = 2;
    evaluation[31].texels.offset = 64;
    evaluation[31].levels = evaluation_levels;
    stages[tcs] = (struct opengpu_six_stage_texture_stage_source) {control, 32};
    stages[tes] = (struct opengpu_six_stage_texture_stage_source) {evaluation, 32};
    const struct opengpu_six_stage_texture_binding_source ordinary_evaluation = evaluation[31];
    for (u32 attempt = 0; attempt < 11; ++attempt) {
        struct opengpu_private_snapshot *owner = opengpu_private_snapshot_create(&gpu, &context);
        const struct opengpu_six_stage_texture_snapshot_roots sentinel = {.stage_mask = 0xdeadbeef};
        int expected = attempt < 3 || attempt == 7 ? -EINVAL : 0;
        const bool cube_array = attempt == 6 || attempt == 7;
        const bool buffer = attempt == 8;
        const bool stencil = attempt == 9;
        const bool border = attempt == 10;
        u32 previous_resolves = fixture.resolves;
        assert(!IS_ERR(owner));
        const bool bounded = (attempt & 1u) == 0;
        if (bounded) assert(!opengpu_private_snapshot_enable_texel_fetch_bounds(owner));
        roots = sentinel;
        evaluation[31] = ordinary_evaluation;
        memcpy(evaluation_levels, levels, sizeof(levels));
        fixture.caller_levels = attempt >= 3 ? evaluation_levels : NULL;
        fixture.caller_sampler = border ? &evaluation[31].sampler : NULL;
        if (attempt == 0) {
            maps[tcs].active_mask |= 1u << 18;
            maps[tcs].units[18] = 95;
        } else if (attempt == 1) {
            evaluation[31].texels.offset = 2 * MMU_PAGE_SIZE;
        } else if (attempt == 2) {
            evaluation_levels[0].level = 0;
        } else if (cube_array) {
            evaluation[31].texels.bytes = attempt == 7 ? 1215 : 1216;
            evaluation[31].image.target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY;
            evaluation[31].image.layers = 2;
            for (u32 i = 0; i < evaluation[31].level_count; ++i) {
                evaluation_levels[i].target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY;
                evaluation_levels[i].layers = 2;
                evaluation_levels[i].layer_pitch = evaluation_levels[i].row_pitch * evaluation_levels[i].height;
            }
            evaluation_levels[0].base = 1024;
        } else if (buffer) {
            evaluation[31].texels.bytes = 8;
            evaluation[31].image = (struct opengpu_compute_texture_image_config) {
                .target = OPENGPU_TEXTURE_BUFFER_TARGET, .format = OPENGPU_TEXTURE_FORMAT_R32F,
                .width = 1, .height = 1, .depth = 1, .layers = 1, .buffer_texels = 2, .buffer_bytes = 8
            };
            evaluation_levels[0] = (struct opengpu_compute_texture_level_config) {
                .target = OPENGPU_TEXTURE_BUFFER_TARGET, .width = 1, .height = 1, .depth = 1, .layers = 1,
                .block_bytes = 4, .buffer_texels = 2, .buffer_bytes = 8
            };
            evaluation[31].level_count = 1;
        } else if (stencil) {
            evaluation[31].texels.bytes = 8;
            evaluation[31].image = (struct opengpu_compute_texture_image_config) {
                .target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY, .format = OPENGPU_TEXTURE_FORMAT_STENCIL_INDEX8,
                .width = 2, .height = 2, .depth = 1, .layers = 2,
            };
            evaluation[31].sampler = (struct opengpu_compute_texture_sampler_config){0};
            evaluation_levels[0] = (struct opengpu_compute_texture_level_config) {
                .target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY, .width = 2, .height = 2, .depth = 1,
                .layers = 2, .row_pitch = 2, .layer_pitch = 4, .block_bytes = 1,
            };
            evaluation[31].level_count = 1;
        } else if (border) {
            evaluation[31].sampler.has_border_color = true;
            evaluation[31].sampler.wrap_s = OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER;
            evaluation[31].sampler.border_float[2] = 0x3f400000u;
            evaluation[31].sampler.border_int[1] = 0xfffffff0u;
        }
        assert(opengpu_six_stage_texture_snapshot_append(owner, maps, stages, 7, 11, 13,
            resolve_texture, &fixture, &roots) == expected);
        maps[tcs].active_mask = 1u << 17;
        maps[tcs].units[18] = 0;
        evaluation[31].texels.offset = 64;
        assert(!context.vm.reservations && !gpu.mmu.snapshot_leases);
        if (expected) {
            assert(!memcmp(&roots, &sentinel, sizeof(roots)));
            if (!attempt)
                assert(fixture.resolves == previous_resolves);
        } else if (attempt == 3) {
            mmu_fail_private_maps = 1;
            assert(opengpu_private_snapshot_prepare(owner) == -ENOMEM);
        } else {
            assert(roots.stage_mask == ((1u << tcs) | (1u << tes)));
            assert(evaluation_levels[0].base == 0xffffffffu);
            assert(!opengpu_private_snapshot_prepare(owner));
            assert(!opengpu_private_snapshot_publish(owner));
            mutex_lock(&gpu.hw.submit_lock);
            assert(!opengpu_private_snapshot_verify_locked(owner, &gpu, &context));
            mutex_unlock(&gpu.hw.submit_lock);
            verify_texture_stage(owner, &context, roots.segments[tcs], tcs, 17,
                                 fixture.original[0].dma + MMU_PAGE_SIZE + 128, 0, OPENGPU_TEXTURE_FORMAT_RGBA8, false, bounded);
            verify_texture_stage(owner, &context, roots.segments[tes], tes, 31,
                                 fixture.original[1].dma + 64, evaluation[31].image.target, evaluation[31].image.format, border, bounded);
        }
        assert(!opengpu_private_snapshot_retire(owner));
        assert(context.references == 1 && !context.vm.reservations && !gpu.mmu.snapshot_leases);
    }
    for (u32 i = 0; i < 2; ++i) {
        for (size_t byte = 0; byte < fixture.original[i].size; ++byte)
            assert(((const u8 *)fixture.original[i].cpu)[byte] == 0x79 + i);
        opengpu_buffer_free(&gpu, &fixture.original[i]);
    }
    assert(!opengpu_mmu_vm_destroy(&gpu, &context.vm));
    assert(!opengpu_mmu_fini(&gpu) && !live_allocations);
    puts("six-stage texture owner: sparse API 95, RO/NX mip, cube-array, stencil, samplerless and border snapshot, rollback/reuse PASS");
    return 0;
}
