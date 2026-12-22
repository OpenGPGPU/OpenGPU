/* SPDX-License-Identifier: MIT */
#include "cs_glsl_frontend.h"
#include "opengpu_compute_host_fixture.h"

static struct {
    struct compute_host_session *host;
    const char *directory;
    unsigned context, attachment, output, syncobj;
    bool capture_only, dispatching;
    uint64_t disabled_feature;
} rendered_compute;

static bool rendered_compute_request(unsigned long request, void *arg, int *error)
{
    switch (request) {
    case DRM_IOCTL_OPENGPU_GET_PARAM: {
        struct drm_opengpu_param *p = arg;
        if (p->param == OPENGPU_PARAM_DRIVER_FEATURES) {
            uint64_t graphics, compute;
            *error = sample_preflight_parameter(p->param, &graphics);
            if (!*error)
                *error = compute_host_query(rendered_compute.host, p->param, &compute);
            if (!*error) {
                p->value = graphics | compute;
                assert(!rendered_compute.disabled_feature || (p->value & rendered_compute.disabled_feature));
                p->value &= ~rendered_compute.disabled_feature;
            }
            return true;
        }
        if (p->param == OPENGPU_PARAM_COMPUTE_LOCAL_ITEMS || p->param == OPENGPU_PARAM_COMPUTE_LOCAL_AXIS ||
            p->param == OPENGPU_PARAM_COMPUTE_SHARED_BASE || p->param == OPENGPU_PARAM_COMPUTE_SHARED_BYTES ||
            p->param == OPENGPU_PARAM_COMPUTE_SHARED_LANES ||
            p->param == OPENGPU_PARAM_COMPUTE_BUFFER_BOUNDS ||
            p->param == OPENGPU_PARAM_COMPUTE_TEXEL_FETCH_BOUNDS) {
            uint64_t value;
            *error = compute_host_query(rendered_compute.host, p->param, &value);
            if (!*error)
                p->value = value;
            return true;
        }
        return false;
    }
    case DRM_IOCTL_OPENGPU_CONTEXT_CREATE: {
        if (!rendered_compute.dispatching)
            return false;
        struct drm_opengpu_context *p = arg;
        assert(!p->id && !p->flags && !rendered_compute.context);
        *error = compute_host_context_create(rendered_compute.host, &rendered_compute.context);
        p->id = rendered_compute.context;
        return true;
    }
    case DRM_IOCTL_OPENGPU_RESOURCE_BIND: {
        const struct drm_opengpu_resource *p = arg;
        if (!rendered_compute.context || p->context_id != rendered_compute.context)
            return false;
        if (p->type == OPENGPU_RESOURCE_COMPUTE_TEXTURE)
            assert(p->handle == rendered_compute.attachment);
        *error = compute_host_bind(rendered_compute.host, p);
        return true;
    }
    case DRM_IOCTL_OPENGPU_COMPUTE_RESOURCES: {
        const struct drm_opengpu_compute_resources *p = arg;
        assert(rendered_compute.context && p->launch.context_id == rendered_compute.context &&
            !rendered_compute.syncobj && p->version == OPENGPU_COMPUTE_TEXTURE_CHECKED_VERSION && p->view_count == 1);
        const struct drm_opengpu_compute_checked_texture_view *binding = (const void *)(uintptr_t)p->views;
        const struct drm_opengpu_compute_texture_view *view = &binding->view;
        const struct drm_opengpu_compute_texture_level *level = view->levels;
        assert(view->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY && view->level_count == 1 &&
            level->offset == HEIGHT * 64 && level->row_pitch == 64 && level->layer_pitch == HEIGHT * 64 &&
            level->layers == 2 && level->samples == sample_msaa_attachment.samples && !level->sample_pitch);
        *error = compute_host_submit_resources(rendered_compute.host, p);
        if (!*error)
            rendered_compute.syncobj = p->launch.out_syncobj;
        return true;
    }
    default:
        return false;
    }
}

static void *rendered_compute_allocate(unsigned handle, uint64_t bytes)
{
    return compute_host_original_allocate(rendered_compute.host, handle, bytes);
}

static int rendered_compute_wait(unsigned handle, int *status)
{
    assert(handle && handle == rendered_compute.syncobj);
    native_rendered_compute_capture(rendered_compute.host, rendered_compute.directory,
        rendered_compute.attachment, rendered_compute.output, sample_msaa_attachment.samples, false, false);
    if (rendered_compute.capture_only) {
        puts("Original rendered attachment bound by Gallium and Linux compute preflight (CPU transport).");
        fflush(stdout);
        _Exit(0);
    }
    *status = native_compute_job_retire(rendered_compute.host, rendered_compute.directory, false);
    return 0;
}

static void run_rendered_attachment_compute(struct pipe_context *pipe, const char *sources)
{
    uint64_t physical, bytes;
    struct pipe_resource *texture = sample_msaa_attachment.texture;
    const unsigned handle = handle_of(texture);
    assert(!native_kernel_original_physical(session, handle, &physical, &bytes));
    assert(!compute_host_original_alias(rendered_compute.host, handle, bos[handle].data, physical, bytes));
    rendered_compute.attachment = handle;
    /* Keep the first ASID reserved in this capture namespace. The actual
     * graphics owner still has its original active page tables in the DUT. */
    unsigned reserved;
    assert(!compute_host_context_create(rendered_compute.host, &reserved) &&
        reserved == opengpu_gallium_context_id(pipe));

    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/attachment-rendered.comp", sources);
    assert(length > 0 && (size_t)length < sizeof(path));
    void *compiled = cs_frontend_compile_checked_textures(path, NULL);
    assert(compiled && cs_frontend_sampler_binding(compiled, 0) == 44 && !cs_frontend_shared_bytes(compiled));
    const struct pipe_compute_state shader = {.ir_type = PIPE_SHADER_IR_NIR,
        .prog = cs_frontend_take_linked_nir(compiled)};
    void *state = pipe->create_compute_state(pipe, &shader);
    if (!state)
        perror("rendered attachment compute shader state");
    assert(state);
    pipe->bind_compute_state(pipe, state);
    const struct pipe_sampler_view view_template = {.format = texture->format, .target = texture->target,
        .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y, .swizzle_b = PIPE_SWIZZLE_Z,
        .swizzle_a = PIPE_SWIZZLE_W, .u.tex = {.first_layer = 1, .last_layer = ARRAY_RENDER_LAYER}};
    struct pipe_sampler_view *view = pipe->create_sampler_view(pipe, texture, &view_template);
    assert(view);
    pipe->set_sampler_views(pipe, PIPE_SHADER_COMPUTE, 0, 1, 0, true, &view);

    rendered_compute.dispatching = true;
    native_original_allocate = rendered_compute_allocate;
    native_sync_wait = rendered_compute_wait;
    const struct pipe_resource buffer = {.target = PIPE_BUFFER, .format = PIPE_FORMAT_R8_UNORM,
        .width0 = 192, .height0 = 1, .depth0 = 1, .array_size = 1, .bind = PIPE_BIND_SHADER_BUFFER};
    struct pipe_resource *outputs[4] = {pipe->screen->resource_create(pipe->screen, &buffer)};
    assert(outputs[0]);
    rendered_compute.output = handle_of(outputs[0]);
    struct bo *storage = &bos[rendered_compute.output];
    memset(storage->data, 0xa5, storage->size);
    uint32_t *words = (void *)storage->data;
    words[0] = sample_msaa_attachment.samples;
    cs_frontend_storage(compiled, pipe, outputs);
    const struct pipe_grid_info grid = {.grid = {1, 1, 1}, .block = {4, 1, 1}};
    pipe->launch_grid(pipe, &grid);
    assert(rendered_compute.syncobj && sync_status[rendered_compute.syncobj] == 1);
    /* Finish both Linux owner lifetimes while the Gallium resources still
     * retain the original handle. This dedicated process exits after the
     * acknowledgements, so a Gallium destructor cannot submit a later write
     * publication against the retired compute VM. */
    native_compute_job_finish(rendered_compute.host, rendered_compute.directory, false);
    assert(!compute_host_destroy(rendered_compute.host));
    native_rendered_draw_finish(session, sample_live_directory);
    assert(!native_kernel_session_destroy(session));
    cs_frontend_destroy(compiled);
    native_kernel_profile_destroy(profile);
}
