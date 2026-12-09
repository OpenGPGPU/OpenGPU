#ifndef OPENGPU_COMPUTE_HOST_CHECKED_GATHER_H
#define OPENGPU_COMPUTE_HOST_CHECKED_GATHER_H

enum { BUFFER_RANGE_TEXELS = 65536, BUFFER_RANGE_STRIDE = 3 * sizeof(uint32_t),
       BUFFER_RANGE_BYTES = BUFFER_RANGE_TEXELS * BUFFER_RANGE_STRIDE };
static const uint32_t buffer_range_indices[] = {0, 1, 32768, BUFFER_RANGE_TEXELS - 1};

static unsigned buffer_range_offset(unsigned unit)
{
    /* Each full RGB32 range starts one word before a page boundary. */
    return unit == 2 ? 64 : 4092 + (unit - (unit == 3)) * (BUFFER_RANGE_BYTES + 4096);
}

static unsigned buffer_range_size(unsigned unit)
{
    return unit == 2 ? BUFFER_RANGE_STRIDE : BUFFER_RANGE_BYTES;
}

static unsigned checked_gather_storage_bytes(void)
{
    if (checked_buffer_range)
        return 320;
    return checked_gather_msaa ? 128 : 64;
}

static unsigned checked_gather_view_count(void)
{
    if (checked_buffer_range)
        return 4;
    return 3u + (checked_gather_msaa || checked_gather_stencil ? 2u : checked_gather_cube);
}

static void checked_buffer_range_bind(struct pipe_screen *screen, struct pipe_context *pipe, void *frontend)
{
    const struct pipe_resource shape = {
        .target = PIPE_BUFFER, .format = PIPE_FORMAT_R8_UNORM,
        .width0 = buffer_range_offset(3) + BUFFER_RANGE_BYTES + 64,
        .height0 = 1, .depth0 = 1, .array_size = 1, .bind = PIPE_BIND_SAMPLER_VIEW,
    };
    struct pipe_resource *resource = screen->resource_create(screen, &shape);
    assert(resource);
    struct pipe_opengpu_resource *gpu = opengpu_resource(resource)->gpu;
    const unsigned handle = pipe_opengpu_resource_handle(gpu);
    uint8_t *backing = pipe_opengpu_resource_map(gpu);
    assert(backing);
    memset(backing, 0xa5, shape.width0);

    const enum pipe_format formats[] = {PIPE_FORMAT_R32G32B32_FLOAT, PIPE_FORMAT_R32G32B32_SINT,
                                       PIPE_FORMAT_R32G32B32_UINT, PIPE_FORMAT_R32G32B32_UINT};
    const unsigned bindings[] = {8, 9, 43, 44};
    struct pipe_sampler_view *views[ARRAY_SIZE(formats)];
    for (unsigned unit = 0; unit < ARRAY_SIZE(formats); ++unit) {
        assert(cs_frontend_sampler_binding(frontend, unit) == bindings[unit]);
        const unsigned offset = buffer_range_offset(unit);
        const struct pipe_sampler_view view = {
            .target = PIPE_BUFFER, .format = formats[unit], .swizzle_r = PIPE_SWIZZLE_X,
            .swizzle_g = PIPE_SWIZZLE_Y, .swizzle_b = PIPE_SWIZZLE_Z, .swizzle_a = PIPE_SWIZZLE_1,
            .u.buf = {.offset = offset, .size = buffer_range_size(unit)},
        };
        texture_handles[unit] = handle;
        if (unit != 2) {
            for (unsigned lane = 0; lane < ARRAY_SIZE(buffer_range_indices); ++lane) {
                uint32_t *texel = (void *)(backing + offset + BUFFER_RANGE_STRIDE * buffer_range_indices[lane]);
                for (unsigned component = 0; component < 3; ++component) {
                    const unsigned entry = lane * 3 + component;
                    if (unit == 0)
                        texel[component] = (0x3f800000u + (entry << 20)) | ((entry & 1u) << 31);
                    else if (unit == 1)
                        texel[component] = 0u - 100u - entry;
                    else
                        texel[component] = 0x89abcdefu + entry;
                }
            }
        }
        views[unit] = pipe->create_sampler_view(pipe, resource, &view);
        assert(views[unit]);
    }
    struct pipe_sampler_view invalid = *views[0];
    invalid.u.buf.offset = shape.width0 - 4;
    assert(!pipe->create_sampler_view(pipe, resource, &invalid) && errno == EINVAL);
    pipe_resource_reference(&resource, NULL);
    pipe->set_sampler_views(pipe, PIPE_SHADER_COMPUTE, 0, ARRAY_SIZE(views), 0, true, views);
}

static void checked_gather_depth_stencil_views(struct pipe_screen *screen,
    struct pipe_context *pipe, struct pipe_sampler_view **views)
{
    const struct pipe_resource shape = {
        .target = PIPE_TEXTURE_2D_ARRAY, .format = PIPE_FORMAT_Z24_UNORM_S8_UINT,
        .width0 = 2, .height0 = 2, .depth0 = 1, .array_size = 3,
        .bind = PIPE_BIND_DEPTH_STENCIL | PIPE_BIND_SAMPLER_VIEW,
    };
    struct pipe_resource *resource = screen->resource_create(screen, &shape);
    assert(resource);
    const struct opengpu_resource *original = opengpu_resource(resource);
    const struct opengpu_image_level *level = &original->image.level[0];
    assert(original->joint_depth && !level->offset && level->row_pitch == 64 && level->plane_pitch == 128);
    texture_handles[3] = texture_handles[4] = pipe_opengpu_resource_handle(original->gpu);
    uint8_t *bytes = pipe_opengpu_resource_map(original->gpu);
    assert(bytes);
    const uint32_t layer_one = 0x29000000u, layer_two = 0xb7ffffffu;
    memcpy(bytes + level->plane_pitch + 4, &layer_one, sizeof(layer_one));
    memcpy(bytes + 2 * level->plane_pitch + 4, &layer_two, sizeof(layer_two));
    struct pipe_sampler_view view = {
        .target = shape.target, .format = shape.format,
        .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y,
        .swizzle_b = PIPE_SWIZZLE_Z, .swizzle_a = PIPE_SWIZZLE_W,
        .u.tex = {.first_layer = 1, .last_layer = 2},
    };
    views[0] = pipe->create_sampler_view(pipe, resource, &view);
    view.format = PIPE_FORMAT_X24S8_UINT;
    views[1] = pipe->create_sampler_view(pipe, resource, &view);
    assert(views[0] && views[1]);
    pipe_resource_reference(&resource, NULL);
}

static struct pipe_sampler_view *checked_gather_cube_array(struct pipe_screen *screen,
    struct pipe_context *pipe, const struct pipe_sampler_state *nearest)
{
    const struct pipe_resource shape = {
        .target = PIPE_TEXTURE_CUBE_ARRAY, .format = PIPE_FORMAT_R8G8B8A8_UNORM,
        .width0 = 2, .height0 = 2, .depth0 = 1, .array_size = 18, .last_level = 1,
        .bind = PIPE_BIND_SAMPLER_VIEW,
    };
    struct pipe_resource *resource = screen->resource_create(screen, &shape);
    assert(resource);
    const struct opengpu_resource *original = opengpu_resource(resource);
    texture_handles[3] = pipe_opengpu_resource_handle(original->gpu);
    uint8_t *bytes = pipe_opengpu_resource_map(original->gpu);
    assert(bytes);
    const struct opengpu_image_level *base = &original->image.level[0], *mip = &original->image.level[1];
    assert(!base->offset && base->row_pitch == 64 && base->plane_pitch == 128 &&
           mip->offset == 2304 && mip->row_pitch == 64 && mip->plane_pitch == 64);
    const uint8_t red[] = {255, 0, 0, 255}, green[] = {0, 255, 0, 255};
    for (unsigned y = 0; y < 2; ++y)
        for (unsigned x = 0; x < 2; ++x)
            memcpy(bytes + 6 * base->plane_pitch + y * base->row_pitch + x * sizeof(red), red, sizeof(red));
    memcpy(bytes + mip->offset + 13 * mip->plane_pitch, green, sizeof(green));
    const struct pipe_sampler_view view = {
        .target = shape.target, .format = shape.format,
        .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y,
        .swizzle_b = PIPE_SWIZZLE_Z, .swizzle_a = PIPE_SWIZZLE_W,
        .u.tex = {.first_layer = 6, .last_layer = 17, .last_level = 1},
    };
    struct pipe_sampler_view *bound = pipe->create_sampler_view(pipe, resource, &view);
    assert(bound);
    pipe_resource_reference(&resource, NULL);
    struct pipe_sampler_state sampler_state = *nearest;
    sampler_state.min_mip_filter = PIPE_TEX_MIPFILTER_NEAREST;
    sampler_state.max_lod = 1;
    void *sampler = pipe->create_sampler_state(pipe, &sampler_state);
    assert(sampler);
    pipe->bind_sampler_states(pipe, PIPE_SHADER_COMPUTE, 3, 1, &sampler);
    return bound;
}

static struct pipe_sampler_view *checked_gather_multisample(struct pipe_screen *screen,
    struct pipe_context *pipe, unsigned unit, bool array)
{
    const bool interleaved = array && checked_gather_interleaved;
    const bool integer = !array && checked_gather_interleaved;
    const struct pipe_resource shape = {
        .target = array ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D,
        .format = integer ? PIPE_FORMAT_R8G8B8A8_UINT : PIPE_FORMAT_R8G8B8A8_UNORM,
        .width0 = 2, .height0 = 2, .depth0 = 1,
        .array_size = array ? 3 : 1,
        .bind = PIPE_BIND_SAMPLER_VIEW | (interleaved ? PIPE_BIND_RENDER_TARGET : 0),
        .nr_samples = array ? 2 : 4, .nr_storage_samples = array ? 2 : 4,
    };
    struct pipe_resource *resource = screen->resource_create(screen, &shape);
    assert(resource);
    const struct opengpu_resource *original = opengpu_resource(resource);
    const struct opengpu_image_level *level = &original->image.level[0];
    const unsigned layer_pitch = interleaved ? 128u : 128u * shape.nr_samples;
    assert(original->joint_color == interleaved && !level->offset && level->row_pitch == 64 &&
           level->plane_pitch == layer_pitch);
    texture_handles[unit] = pipe_opengpu_resource_handle(original->gpu);
    uint8_t *bytes = pipe_opengpu_resource_map(original->gpu);
    assert(bytes);
    for (unsigned layer = 0; layer < shape.array_size; ++layer)
        for (unsigned sample = 0; sample < shape.nr_samples; ++sample) {
            unsigned offset = layer * layer_pitch;
            offset += interleaved ? (shape.nr_samples + sample) * 4 : sample * 128 + (array ? 4 : 64);
            bytes[offset] = array && !layer ? 64 : (sample & 1u) * 255;
            bytes[offset + 1] = array ? (layer ? (layer - 1) * 255 : 64) : (sample >> 1) * 255;
        }
    const struct pipe_sampler_view view = {
        .target = shape.target, .format = shape.format, .swizzle_r = PIPE_SWIZZLE_X,
        .swizzle_g = PIPE_SWIZZLE_Y, .swizzle_b = PIPE_SWIZZLE_Z, .swizzle_a = PIPE_SWIZZLE_W,
        .u.tex.first_layer = array ? 1 : 0, .u.tex.last_layer = array ? 2 : 0,
    };
    struct pipe_sampler_view *bound = pipe->create_sampler_view(pipe, resource, &view);
    assert(bound);
    pipe_resource_reference(&resource, NULL);
    return bound;
}

static unsigned checked_gather_buffer_offset(void)
{
    return checked_gather_border ? 4 : (4u << 20) + 4092;
}

static void checked_gather_bind(struct pipe_screen *screen, struct pipe_context *pipe, void *frontend)
{
    if (checked_buffer_range) {
        checked_buffer_range_bind(screen, pipe, frontend);
        return;
    }
    struct pipe_sampler_view *views[5];
    const unsigned bindings[] = {8, 9, 43};
    for (unsigned unit = 0; unit < 3; ++unit) {
        assert(cs_frontend_sampler_binding(frontend, unit) == bindings[unit]);
        const bool buffer_view = unit == 2;
        struct pipe_resource shape = {
            .target = buffer_view ? PIPE_BUFFER : PIPE_TEXTURE_2D,
            .format = buffer_view ? PIPE_FORMAT_R32_UINT : PIPE_FORMAT_R8G8B8A8_UINT,
            .width0 = buffer_view ? checked_gather_buffer_offset() + 60 : 2,
            .height0 = buffer_view ? 1 : 2,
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
            const unsigned offset = checked_gather_buffer_offset();
            ((uint32_t *)(bytes + offset))[0] = 0x13579bdf;
            view.swizzle_g = view.swizzle_b = PIPE_SWIZZLE_0;
            view.swizzle_a = PIPE_SWIZZLE_1;
            view.u.buf.offset = offset;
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
    if (checked_gather_msaa) {
        assert(cs_frontend_sampler_binding(frontend, 3) == 44 && cs_frontend_sampler_binding(frontend, 4) == 45);
        views[3] = checked_gather_multisample(screen, pipe, 3, true);
        views[4] = checked_gather_multisample(screen, pipe, 4, false);
    } else if (checked_gather_stencil) {
        assert(cs_frontend_sampler_binding(frontend, 3) == 44 && cs_frontend_sampler_binding(frontend, 4) == 45);
        checked_gather_depth_stencil_views(screen, pipe, views + 3);
        void *alias_samplers[] = {sampler, sampler};
        pipe->bind_sampler_states(pipe, PIPE_SHADER_COMPUTE, 3, ARRAY_SIZE(alias_samplers), alias_samplers);
    } else if (checked_gather_cube) {
        assert(cs_frontend_sampler_binding(frontend, 3) == 44);
        views[3] = checked_gather_cube_array(screen, pipe, &nearest);
    }
    pipe->set_sampler_views(pipe, PIPE_SHADER_COMPUTE, 0, checked_gather_view_count(), 0, true, views);
}

static void checked_gather_write_oracle(FILE *f)
{
    struct compute_host_snapshot snap;
    assert(!compute_host_snapshot_get(session, &snap));
    const char *source_case = checked_buffer_range ? "buffer-texture-range" :
        checked_gather_interleaved ? "checked-gather-msaa-interleaved" :
        checked_gather_msaa ? "checked-gather-msaa" : checked_gather_cube ? "checked-gather-cube-array" :
        checked_gather_stencil ? "checked-gather-stencil-array" :
        checked_gather_border ? "checked-gather-border" : "checked-gather";
    fprintf(f, "{\"schema\":\"opengpu-compute-checked-gather-oracle-v1\","
        "\"sourceCase\":\"%s\",\"context\":%u,\"codePhysical\":%llu,\"codeBytes\":%llu,"
        "\"texturePhysical\":%llu,\"textureRoot\":%u,\"textureBytes\":%llu,"
        "\"storageRoot\":%u,\"kernargPhysical\":%llu,\"kernargBytes\":%llu,\"buffers\":[",
        source_case,
        snap.context, (unsigned long long)snap.code_physical, (unsigned long long)snap.code_bytes,
        (unsigned long long)snap.texture_physical, snap.texture_root, (unsigned long long)snap.texture_bytes,
        snap.storage_root, (unsigned long long)snap.kernarg_physical, (unsigned long long)snap.kernarg_bytes);
    source_window(f, output_handles[0], 0, checked_gather_storage_bytes(), 0);
    fputc(',', f);
    source_window(f, output_handles[1], 0, checked_gather_storage_bytes(), 1);
    fputs("],\"textures\":[", f);
    if (checked_buffer_range) {
        for (unsigned unit = 0; unit < checked_gather_view_count(); ++unit) {
            if (unit)
                fputc(',', f);
            source_window(f, texture_handles[unit], buffer_range_offset(unit), buffer_range_size(unit), unit + 3);
        }
        fputs("]}", f);
        return;
    }
    source_window(f, texture_handles[0], 0, 128, 3);
    fputc(',', f);
    source_window(f, texture_handles[1], 0, 128, 4);
    fputc(',', f);
    source_window(f, texture_handles[2], checked_gather_buffer_offset(), 32, 5);
    if (checked_gather_msaa) {
        fputc(',', f);
        const unsigned layer_pitch = checked_gather_interleaved ? 128 : 256;
        source_window(f, texture_handles[3], layer_pitch, 2 * layer_pitch, 6);
        fputc(',', f);
        source_window(f, texture_handles[4], 0, 512, 7);
    } else if (checked_gather_cube) {
        fputc(',', f);
        source_window(f, texture_handles[3], 768, 2628, 6);
    } else if (checked_gather_stencil) {
        fputc(',', f);
        source_window(f, texture_handles[3], 128, 200, 6);
        fputc(',', f);
        source_window(f, texture_handles[4], 128, 200, 7);
    }
    fputs("]}", f);
}

#endif
