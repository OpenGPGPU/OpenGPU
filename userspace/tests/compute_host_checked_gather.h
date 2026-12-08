#ifndef OPENGPU_COMPUTE_HOST_CHECKED_GATHER_H
#define OPENGPU_COMPUTE_HOST_CHECKED_GATHER_H

static void checked_gather_bind(struct pipe_screen *screen, struct pipe_context *pipe, void *frontend)
{
    struct pipe_sampler_view *views[3];
    const unsigned bindings[] = {8, 9, 43};
    for (unsigned unit = 0; unit < 3; ++unit) {
        assert(cs_frontend_sampler_binding(frontend, unit) == bindings[unit]);
        const bool buffer_view = unit == 2;
        struct pipe_resource shape = {
            .target = buffer_view ? PIPE_BUFFER : PIPE_TEXTURE_2D,
            .format = buffer_view ? PIPE_FORMAT_R32_UINT : PIPE_FORMAT_R8G8B8A8_UINT,
            .width0 = buffer_view ? 64 : 2, .height0 = buffer_view ? 1 : 2,
            .depth0 = 1, .array_size = 1, .bind = PIPE_BIND_SAMPLER_VIEW,
        };
        struct pipe_resource *resource = screen->resource_create(screen, &shape);
        assert(resource);
        struct pipe_opengpu_resource *gpu = opengpu_resource(resource)->gpu;
        texture_handles[unit] = pipe_opengpu_resource_handle(gpu);
        uint8_t *bytes = pipe_opengpu_resource_map(gpu);
        assert(bytes);
        struct pipe_sampler_view view = {
            .target = shape.target, .format = shape.format, .swizzle_r = PIPE_SWIZZLE_X,
            .swizzle_g = PIPE_SWIZZLE_Y, .swizzle_b = PIPE_SWIZZLE_Z, .swizzle_a = PIPE_SWIZZLE_W,
        };
        if (buffer_view) {
            ((uint32_t *)bytes)[1] = 0x13579bdf;
            view.swizzle_g = view.swizzle_b = PIPE_SWIZZLE_0;
            view.swizzle_a = PIPE_SWIZZLE_1;
            view.u.buf.offset = 4;
            view.u.buf.size = 32;
        } else {
            const struct opengpu_image_level *level = &opengpu_resource(resource)->image.level[0];
            assert(level->offset == 0 && level->row_pitch == 64);
            for (unsigned y = 0; y < 2; ++y)
                for (unsigned x = 0; x < 2; ++x)
                    bytes[y * level->row_pitch + x * 4 + 1] = 16 + 40 * unit + 7 * y + 3 * x;
        }
        views[unit] = pipe->create_sampler_view(pipe, resource, &view);
        assert(views[unit]);
        pipe_resource_reference(&resource, NULL);
    }
    const struct pipe_sampler_state nearest = {
        .wrap_s = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .wrap_t = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .min_mip_filter = PIPE_TEX_MIPFILTER_NONE,
    };
    void *sampler = pipe->create_sampler_state(pipe, &nearest);
    assert(sampler);
    void *samplers[] = {sampler, sampler};
    if (checked_gather_border) {
        struct pipe_sampler_state border = nearest;
        border.wrap_s = PIPE_TEX_WRAP_CLAMP_TO_BORDER;
        border.border_color_is_integer = true;
        border.border_color.ui[1] = 191;
        samplers[1] = pipe->create_sampler_state(pipe, &border);
        assert(samplers[1]);
    }
    pipe->bind_sampler_states(pipe, PIPE_SHADER_COMPUTE, 0, 2, samplers);
    pipe->set_sampler_views(pipe, PIPE_SHADER_COMPUTE, 0, 3, 0, true, views);
}

static void checked_gather_write_oracle(FILE *f)
{
    struct compute_host_snapshot snap;
    assert(!compute_host_snapshot_get(session, &snap));
    fprintf(f, "{\"schema\":\"opengpu-compute-checked-gather-oracle-v1\","
        "\"sourceCase\":\"%s\",\"context\":%u,\"codePhysical\":%llu,\"codeBytes\":%llu,"
        "\"texturePhysical\":%llu,\"textureRoot\":%u,\"textureBytes\":%llu,"
        "\"storageRoot\":%u,\"kernargPhysical\":%llu,\"kernargBytes\":%llu,\"buffers\":[",
        checked_gather_border ? "checked-gather-border" : "checked-gather",
        snap.context, (unsigned long long)snap.code_physical, (unsigned long long)snap.code_bytes,
        (unsigned long long)snap.texture_physical, snap.texture_root, (unsigned long long)snap.texture_bytes,
        snap.storage_root, (unsigned long long)snap.kernarg_physical, (unsigned long long)snap.kernarg_bytes);
    source_window(f, output_handles[0], 0, 64, 0);
    fputc(',', f);
    source_window(f, output_handles[1], 0, 64, 1);
    fputs("],\"textures\":[", f);
    source_window(f, texture_handles[0], 0, 128, 3);
    fputc(',', f);
    source_window(f, texture_handles[1], 0, 128, 4);
    fputc(',', f);
    source_window(f, texture_handles[2], 4, 32, 5);
    fputs("]}", f);
}

#endif
