/* SPDX-License-Identifier: MIT */
#include "cs_glsl_frontend.h"
#include "opengpu_compute_host_fixture.h"
#include "main/context.h"

static struct {
    struct compute_host_session *host;
    const char *shader;
    const char *directory;
    unsigned context, syncobj, arguments;
    bool dispatching, capture_only, published, retired;
    bool owned[ARRAY_SIZE(bos)];
} gpu_indirect;

static uint32_t gpu_indirect_read_word(FILE *file)
{
    uint32_t word = 0;
    for (unsigned byte = 0; byte < 4; byte++) {
        const int value = fgetc(file);
        assert(value != EOF);
        word |= (uint32_t)value << (8 * byte);
    }
    return word;
}

static void open_gpu_indirect(const char *profile_path, const char *shader, const char *directory, bool capture_only)
{
    FILE *file = fopen(profile_path, "rb");
    char magic[8];
    assert(file && fread(magic, 1, sizeof(magic), file) == sizeof(magic));
    assert(!memcmp(magic, "OGCP0003", sizeof(magic)) && gpu_indirect_read_word(file) == 112);
    struct compute_host_profile_word words[122];
    for (unsigned i = 0; i < ARRAY_SIZE(words); i++) {
        if (i == 112)
            assert(gpu_indirect_read_word(file) == 10);
        words[i].address = gpu_indirect_read_word(file);
        words[i].value = gpu_indirect_read_word(file);
    }
    assert(fgetc(file) == EOF && !ferror(file) && !fclose(file));
    assert(!compute_host_allocation_base(0x30000000));
    gpu_indirect.host = compute_host_open_buffer_publication(words, ARRAY_SIZE(words));
    assert(gpu_indirect.host);
    gpu_indirect.shader = shader;
    gpu_indirect.directory = directory;
    gpu_indirect.capture_only = capture_only;
}

static bool gpu_indirect_ioctl(unsigned long request, void *argument, int *error)
{
    switch (request) {
    case DRM_IOCTL_OPENGPU_GET_PARAM: {
        struct drm_opengpu_param *param = argument;
        uint64_t value;
        if (param->param == OPENGPU_PARAM_DRIVER_FEATURES) {
            uint64_t graphics;
            *error = sample_preflight_parameter(param->param, &graphics);
            if (!*error)
                *error = compute_host_query(gpu_indirect.host, param->param, &value);
            if (!*error)
                param->value = graphics | value;
            return true;
        }
        if (param->param != OPENGPU_PARAM_COMPUTE_LOCAL_ITEMS &&
            param->param != OPENGPU_PARAM_COMPUTE_LOCAL_AXIS)
            return false;
        *error = compute_host_query(gpu_indirect.host, param->param, &value);
        if (!*error)
            param->value = value;
        return true;
    }
    case DRM_IOCTL_OPENGPU_CONTEXT_CREATE: {
        if (!gpu_indirect.dispatching)
            return false;
        struct drm_opengpu_context *create = argument;
        assert(!create->id && !create->flags && !gpu_indirect.context);
        *error = compute_host_context_create(gpu_indirect.host, &gpu_indirect.context);
        create->id = gpu_indirect.context;
        return true;
    }
    case DRM_IOCTL_OPENGPU_RESOURCE_BIND: {
        const struct drm_opengpu_resource *binding = argument;
        if (!gpu_indirect.context || binding->context_id != gpu_indirect.context)
            return false;
        if (binding->type == OPENGPU_RESOURCE_COMPUTE_STORAGE)
            assert(binding->handle == gpu_indirect.arguments && !binding->offset && binding->size == 8192);
        *error = compute_host_bind(gpu_indirect.host, binding);
        return true;
    }
    case DRM_IOCTL_OPENGPU_COMPUTE_STORAGE: {
        const struct drm_opengpu_compute_storage *launch = argument;
        assert(gpu_indirect.context && launch->launch.context_id == gpu_indirect.context &&
               !gpu_indirect.syncobj && launch->bindings[0].slot && !launch->bindings[1].slot);
        *error = compute_host_submit_storage(gpu_indirect.host, launch);
        if (!*error)
            gpu_indirect.syncobj = launch->launch.out_syncobj;
        return true;
    }
    case DRM_IOCTL_OPENGPU_INVALIDATE: {
        const struct drm_opengpu_invalidate *publish = argument;
        if (publish->context_id != gpu_indirect.context)
            return false;
        assert(!gpu_indirect.published && publish->handle == gpu_indirect.arguments &&
               !publish->offset && publish->bytes == 8192);
        *error = compute_host_publish_buffer(gpu_indirect.host, publish);
        if (!*error) {
            int32_t status;
            assert(!compute_host_sync_status(gpu_indirect.host, publish->out_syncobj, &status) && status == 1);
            sync_status[publish->out_syncobj] = status;
            gpu_indirect.published = true;
        }
        return true;
    }
    case DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED:
        if (!gpu_indirect.syncobj)
            return false;
        assert(gpu_indirect.published && !gpu_indirect.retired);
        native_indirect_compute_finish(gpu_indirect.host, gpu_indirect.directory);
        gpu_indirect.retired = true;
        return false;
    case DRM_IOCTL_OPENGPU_CONTEXT_DESTROY: {
        const struct drm_opengpu_context *destroy = argument;
        if (destroy->id != gpu_indirect.context)
            return false;
        assert(gpu_indirect.retired);
        *error = 0;
        return true;
    }
    default:
        return false;
    }
}

static void *allocate_gpu_indirect_original(unsigned handle, uint64_t bytes)
{
    void *allocation = compute_host_original_allocate(gpu_indirect.host, handle, bytes);
    if (allocation)
        gpu_indirect.owned[handle] = true;
    return allocation;
}

static int close_gpu_indirect_original(unsigned handle)
{
    return gpu_indirect.owned[handle] ? compute_host_original_close(gpu_indirect.host, handle) : close_original(handle);
}

static int reference_gpu_indirect_original(unsigned handle)
{
    return gpu_indirect.owned[handle] ? compute_host_original_refcount(gpu_indirect.host, handle) : references(handle);
}

static void use_gpu_indirect_allocator(void)
{
    native_original_allocate = allocate_gpu_indirect_original;
    native_original_close = close_gpu_indirect_original;
    native_original_refcount = reference_gpu_indirect_original;
}

static int capture_gpu_indirect_job(unsigned handle, int *status)
{
    assert(handle && handle == gpu_indirect.syncobj);
    assert(!compute_host_begin_execution(gpu_indirect.host));
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/union.memory", gpu_indirect.directory);
    assert(length > 0 && (size_t)length < sizeof(path));
    assert(!compute_host_export_memory(gpu_indirect.host, path));
    length = snprintf(path, sizeof(path), "%s/record-0.capture", gpu_indirect.directory);
    assert(length > 0 && (size_t)length < sizeof(path));
    assert(!compute_host_capture(gpu_indirect.host, path, 2000000, 37));
    if (gpu_indirect.capture_only) {
        puts("Original GL indirect producer submitted the command-buffer shader through the Linux compute fixture (capture only).");
        fflush(stdout);
        _Exit(0);
    }
    native_indirect_arguments_ready(gpu_indirect.host, gpu_indirect.directory, gpu_indirect.arguments);
    *status = native_compute_job_retire(gpu_indirect.host, gpu_indirect.directory, false);
    native_indirect_arguments_import(gpu_indirect.host, gpu_indirect.directory);
    return 0;
}

static struct pipe_resource *dispatch_gpu_indirect(struct pipe_context *pipe, struct pipe_resource *arguments)
{
    unsigned reserved;
    assert(!compute_host_context_create(gpu_indirect.host, &reserved) &&
           reserved == opengpu_gallium_context_id(pipe));
    void *compiled = cs_frontend_compile_buffers(gpu_indirect.shader, NULL);
    assert(compiled && !cs_frontend_shared_bytes(compiled) && cs_frontend_storage_binding(compiled, 0) == 0);
    const struct pipe_compute_state description = {.ir_type = PIPE_SHADER_IR_TGSI,
        .prog = cs_frontend_tokens(compiled)};
    void *compute = pipe->create_compute_state(pipe, &description);
    assert(compute);
    pipe->bind_compute_state(pipe, compute);

    gpu_indirect.dispatching = true;
    use_gpu_indirect_allocator();
    int (*graphics_wait)(unsigned, int *) = native_sync_wait;
    native_sync_wait = capture_gpu_indirect_job;
    const struct pipe_resource buffer_info = {.target = PIPE_BUFFER, .format = PIPE_FORMAT_R8_UNORM,
        .width0 = 8192, .height0 = 1, .depth0 = 1, .array_size = 1, .bind = PIPE_BIND_SHADER_BUFFER};
    if (!arguments) {
        arguments = pipe->screen->resource_create(pipe->screen, &buffer_info);
        assert(arguments);
        uint32_t *words = (void *)bos[handle_of(arguments)].data;
        for (unsigned i = 0; i < 8192 / sizeof(*words); ++i)
            words[i] = 0xdeadbeefu;
    }
    assert(arguments);
    gpu_indirect.arguments = handle_of(arguments);
    assert(gpu_indirect.owned[gpu_indirect.arguments] && arguments->width0 == buffer_info.width0);
    const struct pipe_shader_buffer storage = {.buffer = arguments, .buffer_size = 8192};
    pipe->set_shader_buffers(pipe, PIPE_SHADER_COMPUTE, 0, 1, &storage, 1);
    const struct pipe_grid_info grid = {.grid = {1, 1, 1}, .block = {1, 1, 1}};
    pipe->launch_grid(pipe, &grid);
    assert(gpu_indirect.syncobj && sync_status[gpu_indirect.syncobj] == 1);
    gpu_indirect.dispatching = false;
    native_original_allocate = allocate;
    native_sync_wait = graphics_wait;
    cs_frontend_destroy(compiled);
    return arguments;
}
