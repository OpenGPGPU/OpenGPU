/* SPDX-License-Identifier: MIT */
static struct {
    const char *directory;
    unsigned handles[OPENGPU_MAX_RESOURCE_BINDINGS + 1];
    unsigned buffer, gather, output;
    GLenum layered_target;
    GLuint local[3];
    bool shared_group;
    bool watchdog, debug_retry, reject_launch, read_fault, publication_blocked;
    unsigned rejected, released, publications;
    unsigned primary_id, primary_polls;
    bool recovery, log_recovery, history;
    uint64_t history_cycles;
    char diagnostic[96];
    char retry_directory[4096];
    GLuint image_mip, image_layer, counts_buffer, uniform_buffer;
    bool image_atomics, single_plane, bounds_y, contended, es32;
    bool buffer_signed;
    bool buffer_float;
    bool border;
    bool msaa;
    bool flow;
    bool offset;
    bool bounded, indirect, short_counter, short_storage;
    uint64_t counter_physical;
    unsigned missing_cap;
    bool published;
    void *storage[ARRAY_SIZE(bos)];
    bool owned[ARRAY_SIZE(bos)];
} public_compute;

static unsigned image_group_items(void)
{
    const GLuint *n = public_compute.local;
    return n[0] * n[1] * n[2];
}

static void *public_compute_allocate(unsigned handle, uint64_t bytes)
{
    void *storage = compute_host_original_allocate(rendered_compute.host, handle, bytes);
    if (storage) {
        public_compute.owned[handle] = true;
        public_compute.storage[handle] = storage;
    }
    return storage;
}

static int public_compute_close(unsigned handle)
{
    return public_compute.owned[handle] ? compute_host_original_close(rendered_compute.host, handle) :
        close_original(handle);
}

static int public_compute_refcount(unsigned handle)
{
    return public_compute.owned[handle] ? compute_host_original_refcount(rendered_compute.host, handle) :
        references(handle);
}

static bool public_compute_textures_request(unsigned long request, void *argument, int *error)
{
    if ((public_compute.watchdog || public_compute.recovery) && request == DRM_IOCTL_OPENGPU_CONTEXT_RESET) {
        const struct drm_opengpu_context_reset *query = argument;
        if (query->context_id == public_compute.primary_id)
            ++public_compute.primary_polls;
        *error = compute_host_reset_ioctl(rendered_compute.host, argument);
        return true;
    }
    if ((public_compute.watchdog || public_compute.recovery) && request == DRM_IOCTL_OPENGPU_GET_PARAM) {
        struct drm_opengpu_param *param = argument;
        if (param->param == OPENGPU_PARAM_CONTEXT_RESET_SUPPORT) {
            uint64_t value = 0;
            *error = compute_host_query(rendered_compute.host, param->param, &value);
            param->value = value;
            return true;
        }
    }
    if (request == DRM_IOCTL_OPENGPU_COMPUTE_FAULT) {
        struct drm_opengpu_compute_fault *fault = argument;
        assert(public_compute.read_fault && rendered_compute.context &&
               fault->context_id == rendered_compute.context && !public_compute.diagnostic[0]);
        *error = compute_host_fault_ioctl(rendered_compute.host, fault);
        if (public_compute.history) {
            assert(!*error && fault->device_cycles == public_compute.history_cycles && fault->status == (public_compute.indirect ? 13u : 1u));
            snprintf(public_compute.diagnostic, sizeof(public_compute.diagnostic),
                     "command %u status %u at device cycle %llu", fault->command_id, fault->status,
                     (unsigned long long)public_compute.history_cycles);
        } else assert(*error == -ENOENT);
        return true;
    }
    if (public_compute.missing_cap && request == DRM_IOCTL_OPENGPU_GET_PARAM) {
        struct drm_opengpu_param *param = argument;
        if (param->param == public_compute.missing_cap) {
            param->value = 0;
            *error = 0;
            return true;
        }
    }
    if (request == DRM_IOCTL_OPENGPU_INVALIDATE && public_compute.read_fault) {
        const struct drm_opengpu_invalidate *publish = argument;
        if (publish->context_id != rendered_compute.context)
            return false;
        assert(rendered_compute.syncobj && (int)sync_status[rendered_compute.syncobj] == (public_compute.watchdog ? -ETIMEDOUT : -EIO));
        if (public_compute.recovery) {
            assert(!publish->offset && publish->bytes == 64 && publish->out_syncobj < ARRAY_SIZE(live_sync) &&
                   live_sync[publish->out_syncobj]);
            const unsigned bit = publish->handle == public_compute.buffer ? 1 :
                                 publish->handle == public_compute.gather ? 2 :
                                 publish->handle == public_compute.output ? 4 : 0;
            assert(bit && !(public_compute.publications & bit));
            *error = compute_host_phase_invalidate(rendered_compute.host, publish);
            int32_t status;
            assert(!*error && !compute_host_sync_status(rendered_compute.host, publish->out_syncobj, &status) && status == 1);
            sync_status[publish->out_syncobj] = status;
            public_compute.publications |= bit;
            return true;
        }
        *error = compute_host_publish_buffer(rendered_compute.host, publish);
        assert(*error == -EBUSY);
        public_compute.publication_blocked = true;
        return true;
    }
    if (request == DRM_IOCTL_OPENGPU_INVALIDATE && public_compute.flow) {
        const struct drm_opengpu_invalidate *publish = argument;
        if (publish->context_id != rendered_compute.context)
            return false;
        assert(rendered_compute.syncobj && sync_status[rendered_compute.syncobj] == 1 &&
               !public_compute.published && publish->handle == public_compute.output &&
               !publish->offset && publish->bytes == 64 && publish->out_syncobj &&
               publish->out_syncobj < ARRAY_SIZE(live_sync) && live_sync[publish->out_syncobj]);
        *error = compute_host_publish_buffer(rendered_compute.host, publish);
        if (!*error) {
            int32_t status;
            assert(!compute_host_sync_status(rendered_compute.host, publish->out_syncobj, &status) && status == 1);
            sync_status[publish->out_syncobj] = status;
            public_compute.published = true;
        }
        return true;
    }
    if (request == DRM_IOCTL_OPENGPU_CONTEXT_DESTROY &&
        (public_compute.reject_launch || (public_compute.recovery && public_compute.read_fault))) {
        const struct drm_opengpu_context *destroy = argument;
        assert(rendered_compute.context && destroy->id == rendered_compute.context && !destroy->flags);
        *error = compute_host_context_destroy(rendered_compute.host, destroy->id);
        assert(!*error);
        rendered_compute.context = 0;
        ++public_compute.released;
        return true;
    }
    if (request == DRM_IOCTL_OPENGPU_RESOURCE_BIND) {
        const struct drm_opengpu_resource *binding = argument;
        if (!rendered_compute.context || binding->context_id != rendered_compute.context)
            return false;
        assert(binding->slot && binding->slot < ARRAY_SIZE(public_compute.handles) &&
               public_compute.owned[binding->handle]);
        if (public_compute.short_storage && binding->type == OPENGPU_RESOURCE_COMPUTE_STORAGE)
            assert(!binding->offset && binding->size == 52);
        public_compute.handles[binding->slot] = binding->handle;
        *error = compute_host_bind(rendered_compute.host, binding);
        return true;
    }
    if (request == DRM_IOCTL_OPENGPU_COMPUTE_IMAGE_RESOURCES) {
        const struct drm_opengpu_compute_image_resources *submit = argument;
        const struct drm_opengpu_compute *launch = &submit->launch;
        const bool full = public_compute.local[0] != 0;
        const uint32_t grid[] = {full ? 1 : 2, 1, 1}, local[] = {4, 1, 1};
        assert(public_compute.image_atomics && rendered_compute.context &&
               launch->context_id == rendered_compute.context &&
               launch->flags == (public_compute.bounded ? OPENGPU_COMPUTE_BUFFER_BOUNDS : 0) &&
               !rendered_compute.syncobj && launch->out_syncobj &&
               !memcmp(launch->grid, grid, sizeof(grid)) && !memcmp(launch->local, full ? public_compute.local : local, sizeof(local)) &&
               !submit->texture_count && submit->bindings[0].slot == 35 &&
               (submit->bindings[0].access & OPENGPU_COMPUTE_STORAGE_WRITE));
        for (unsigned i = 0; i < 2; ++i) {
            const struct drm_opengpu_compute_image_view *v = &submit->images[i];
            const bool volume = public_compute.layered_target == GL_TEXTURE_3D;
            const bool cube = public_compute.layered_target == GL_TEXTURE_CUBE_MAP;
            const bool array = public_compute.layered_target == GL_TEXTURE_2D_ARRAY;
            const bool one_texel_face = cube && !public_compute.image_mip;
            const unsigned mip_offset = cube ? 1536 : volume ? 1024 : array ? 512 : 768;
            assert(v->slot == 39 + i && v->target == (volume ? 3u : cube ? 2u : array ? 1u : 0u) &&
                   !!(v->flags & OPENGPU_COMPUTE_IMAGE_LAYERED) == (!public_compute.single_plane && (volume || cube || array)) &&
                   v->offset == (public_compute.image_mip ? mip_offset : 0) &&
                   v->level == public_compute.image_mip && v->layer == public_compute.image_layer &&
                   v->row_pitch == (full ? 4 * image_group_items() : 64) &&
                   v->depth == (volume ? 2 : 1) && v->layers == (array ? 2 : 1) &&
                   v->slice_pitch == (volume ? 128 : 0) && v->layer_pitch == (one_texel_face ? 64 : (cube || array) ? 128 : 0) &&
                   v->width == (full ? image_group_items() : one_texel_face ? 1 :
                                public_compute.layered_target ? 2 : public_compute.bounds_y ? 4 : 8) &&
                   v->height == (!one_texel_face && (public_compute.layered_target || public_compute.bounds_y) ? 2 : 1) &&
                   v->image_format == v->storage_format &&
                   v->image_format == (i ? OPENGPU_TEXTURE_FORMAT_R32F : OPENGPU_TEXTURE_FORMAT_R32UI) &&
                   (v->flags & OPENGPU_COMPUTE_IMAGE_READ) && (v->flags & OPENGPU_COMPUTE_IMAGE_WRITE));
        }
        public_compute.buffer = public_compute.handles[39];
        public_compute.gather = public_compute.handles[40];
        public_compute.output = public_compute.handles[35];
        assert(public_compute.buffer && public_compute.gather && public_compute.output);
        if (public_compute.reject_launch) {
            /* Exercise the Linux submission validator without changing the Mesa binding. */
            struct drm_opengpu_compute_image_resources invalid = *submit;
            invalid.images[0].width = 0;
            *error = compute_host_submit_image_resources(rendered_compute.host, &invalid);
            assert(*error == -EINVAL);
            ++public_compute.rejected;
            return true;
        }
        *error = compute_host_submit_image_resources(rendered_compute.host, submit);
        if (!*error)
            rendered_compute.syncobj = launch->out_syncobj;
        return true;
    }
    if (request == DRM_IOCTL_OPENGPU_COMPUTE_RESOURCES ||
        request == DRM_IOCTL_OPENGPU_COMPUTE_UNIFORM_RESOURCES ||
        request == DRM_IOCTL_OPENGPU_COMPUTE_INDIRECT_RESOURCES) {
        const struct drm_opengpu_compute_indirect_resources *args =
            request == DRM_IOCTL_OPENGPU_COMPUTE_INDIRECT_RESOURCES ? argument : NULL;
        assert(!!args == public_compute.indirect);
        if (args) {
            const struct drm_opengpu_compute_counter_source *counter = &args->resources.source;
            assert(!!counter->handle == public_compute.short_counter);
            if (public_compute.short_counter) {
                uint64_t bytes;
                assert(counter->offset == 16 && counter->count == 1 &&
                       !compute_host_original_physical(rendered_compute.host, counter->handle,
                                                       &public_compute.counter_physical, &bytes) && bytes == 4096);
            }
            const GLuint counts[] = {1, 1, 1};
            assert(args->version == OPENGPU_COMPUTE_INDIRECT_VERSION2 &&
                   args->v2.flags == OPENGPU_COMPUTE_INDIRECT_KERNARG_COUNTS &&
                   args->source.offset == 4092 && args->source.handle < ARRAY_SIZE(public_compute.storage) &&
                   public_compute.owned[args->source.handle] &&
                   !memcmp((char *)public_compute.storage[args->source.handle] + 4092, counts, sizeof(counts)));
        }
        const bool bounded = args || request == DRM_IOCTL_OPENGPU_COMPUTE_UNIFORM_RESOURCES;
        assert(bounded == public_compute.bounded);
        const struct drm_opengpu_compute_uniform_resources *gum = args ? &args->resources.resources : bounded ? argument : NULL;
        const struct drm_opengpu_compute_resources *submit = bounded ? NULL : argument;
        if (gum) {
            const struct drm_opengpu_compute_uniform_view *block = &gum->blocks[0];
            const GLuint seed[] = {13, 29, 41, 53};
            assert(gum->version == OPENGPU_COMPUTE_UNIFORM_VERSION && gum->active_mask == 1 &&
                   !gum->defaults.handle && block->offset == 256 && block->bytes == 4 &&
                   block->handle < ARRAY_SIZE(public_compute.storage) && public_compute.owned[block->handle] &&
                   !memcmp((char *)public_compute.storage[block->handle] + block->offset, seed, sizeof(seed)));
            assert(gum->resources.resource_flags == (OPENGPU_COMPUTE_COUNTER_RESOURCE_STORAGE |
                   OPENGPU_COMPUTE_RESOURCE_CHECKED_TEXTURE_VIEWS) && gum->resources.texture_count == 2);
        } else {
            assert(submit->view_count == 2 && submit->version == (public_compute.border ?
                   OPENGPU_COMPUTE_TEXTURE_BORDER_VERSION : OPENGPU_COMPUTE_TEXTURE_CHECKED_VERSION));
        }
        const struct drm_opengpu_compute *launch = gum ? &gum->resources.launch : &submit->launch;
        const struct drm_opengpu_compute_storage_binding *bindings = gum ? gum->resources.bindings : submit->bindings;
        const uint32_t grid[] = {!args, !args, !args}, local[] = {4, 1, 1};
        assert(launch->flags == (bounded ?
            (OPENGPU_COMPUTE_TEXEL_FETCH_BOUNDS | OPENGPU_COMPUTE_BUFFER_BOUNDS) : 0));
        assert(rendered_compute.context && launch->context_id == rendered_compute.context &&
               !rendered_compute.syncobj && launch->out_syncobj &&
               !memcmp(launch->grid, grid, sizeof(grid)) && !memcmp(launch->local, local, sizeof(local)) &&
               bindings[0].slot && (bindings[0].access & OPENGPU_COMPUTE_STORAGE_WRITE) &&
               !bindings[1].slot && !bindings[2].slot && !bindings[3].slot);
        const unsigned entry_stride = public_compute.border ?
            sizeof(struct drm_opengpu_compute_checked_texture_border_view) :
            sizeof(struct drm_opengpu_compute_checked_texture_view);
        const char *entries = (const char *)(uintptr_t)(gum ? gum->resources.textures : submit->views);
        const struct drm_opengpu_compute_checked_texture_view *first = (const void *)entries;
        const struct drm_opengpu_compute_checked_texture_view *second = (const void *)(entries + entry_stride);
        const struct drm_opengpu_compute_texture_view *buffer = &first->view;
        const struct drm_opengpu_compute_texture_view *gather = &second->view;
        assert(first->unit == 0 && buffer->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_BUFFER &&
               (public_compute.buffer_float ? buffer->format == OPENGPU_TEXTURE_FORMAT_RGB32F :
                public_compute.buffer_signed ? buffer->format == OPENGPU_TEXTURE_FORMAT_RGB32I :
                buffer->format == OPENGPU_TEXTURE_FORMAT_RGB32UI) && buffer->buffer_texels == SAMPLE_BUFFER_TEXELS &&
               buffer->levels[0].offset == SAMPLE_BUFFER_OFFSET && buffer->levels[0].buffer_bytes == SAMPLE_BUFFER_BYTES &&
               second->unit == 1 &&
               (public_compute.msaa ?
                gather->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY &&
                gather->format == OPENGPU_TEXTURE_FORMAT_RGBA8 && gather->width == 2 && gather->height == 2 &&
                gather->layers == 2 && gather->levels[0].samples == 4 && gather->levels[0].level == 0 &&
                !gather->levels[0].sample_pitch && gather->levels[0].row_pitch == 64 &&
                gather->levels[0].layer_pitch == 128 && !gather->levels[0].offset &&
                gather->level_count == 1 :
                gather->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D &&
                gather->format == OPENGPU_TEXTURE_FORMAT_RGBA8UI && gather->width == 2 && gather->height == 2));
        if (public_compute.border) {
            const struct drm_opengpu_compute_checked_texture_border_view *border_views =
                (const void *)(uintptr_t)submit->views;
            const uint32_t border_color[4] = {77, 88, 99, 111};
            const uint32_t zero_color[4] = {0};
            assert(!border_views[0].border.flags &&
                   !memcmp(border_views[0].border.color_int, zero_color, sizeof(zero_color)) &&
                   !memcmp(border_views[0].border.color_float, zero_color, sizeof(zero_color)) &&
                   (border_views[1].border.flags & OPENGPU_COMPUTE_TEXTURE_HAS_BORDER_COLOR) &&
                   !memcmp(border_views[1].border.color_int, border_color, sizeof(border_color)) &&
                   !memcmp(border_views[1].border.color_float, zero_color, sizeof(zero_color)));
        }
        assert(buffer->slot < ARRAY_SIZE(public_compute.handles) &&
               gather->slot < ARRAY_SIZE(public_compute.handles) &&
               bindings[0].slot < ARRAY_SIZE(public_compute.handles));
        public_compute.buffer = public_compute.handles[buffer->slot];
        public_compute.gather = public_compute.handles[gather->slot];
        public_compute.output = public_compute.handles[bindings[0].slot];
        assert(public_compute.buffer && public_compute.gather && public_compute.output);
        if (public_compute.msaa) {
            /* OpenGL has no upload entry point for multisample storage. Seed
             * the (0,0) texel of every layer/sample in the original allocation
             * before the protected submit retains it. Samples are interleaved
             * within each texel; layers are 128-byte planes. */
            uint8_t *data = public_compute.storage[public_compute.gather];
            assert(data);
            for (unsigned layer = 0; layer < 2; ++layer)
                for (unsigned sample = 0; sample < 4; ++sample) {
                    uint8_t *pixel = data + layer * 128 + sample * 4;
                    pixel[0] = (uint8_t)(21 + 13 * layer + 11 * sample);
                    pixel[1] = pixel[2] = 0;
                    pixel[3] = 255;
                }
        }
        *error = args ? compute_host_submit_indirect(rendered_compute.host, args) :
                 gum ? compute_host_submit_uniforms(rendered_compute.host, gum) :
                       compute_host_submit_resources(rendered_compute.host, submit);
        if (!*error)
            rendered_compute.syncobj = launch->out_syncobj;
        return true;
    }
    return rendered_compute_request(request, argument, error);
}

static int public_compute_texture_wait(unsigned handle, int *result)
{
    assert(handle == rendered_compute.syncobj);
    int32_t status;
    assert(!compute_host_sync_status(rendered_compute.host, handle, &status) && !status);
    if (public_compute.directory) {
        uint64_t physical, bytes;
        assert(!compute_host_original_physical(rendered_compute.host, public_compute.gather, &physical, &bytes));
        char path[4096];
        const int length = snprintf(path, sizeof(path), "%s/gather-input.json", public_compute.directory);
        assert(length > 0 && (size_t)length < sizeof(path));
        FILE *metadata = fopen(path, "wx");
        assert(metadata && fprintf(metadata, "{\"physical\":%llu,\"bytes\":%llu,\"signed\":%d,\"float\":%d,"
                                   "\"border\":%d,\"msaa\":%d,\"offset\":%d,\"bounded\":%d,\"counterPhysical\":%llu}\n",
                                   (unsigned long long)physical, (unsigned long long)bytes,
                                   public_compute.buffer_signed, public_compute.buffer_float,
                                   public_compute.border, public_compute.msaa, public_compute.offset, public_compute.bounded,
                                   (unsigned long long)public_compute.counter_physical) > 0 &&
               !fclose(metadata));
        native_rendered_compute_capture(rendered_compute.host, public_compute.directory,
                                        public_compute.buffer, public_compute.output, 1, public_compute.flow || public_compute.recovery, public_compute.indirect);
        if (public_compute.history)
            native_compute_history_start(rendered_compute.host);
        *result = public_compute.watchdog ? native_compute_watchdog(rendered_compute.host, public_compute.directory) :
            public_compute.read_fault ?
            native_compute_job_retire_failed(rendered_compute.host, public_compute.directory, public_compute.indirect) :
            native_compute_job_retire(rendered_compute.host, public_compute.directory, public_compute.indirect);
        if (public_compute.history)
            public_compute.history_cycles = native_compute_history_finish(rendered_compute.host);
        if (public_compute.flow || public_compute.recovery) {
            const int count = snprintf(path, sizeof(path), "%s/returned.bytes", public_compute.directory);
            assert(count > 0 && (size_t)count < sizeof(path));
            assert(!compute_host_import_originals(rendered_compute.host, path));
            if (public_compute.recovery && public_compute.read_fault)
                native_compute_recovery_begin(rendered_compute.host, public_compute.directory);
            else
                native_compute_job_begin_cleanup(rendered_compute.host, public_compute.directory);
        }
        return 0;
    }
    struct compute_host_snapshot snapshot;
    native_compute_snapshot(rendered_compute.host, &snapshot, public_compute.indirect);
    assert(snapshot.code_bytes &&
           snapshot.context == rendered_compute.context && snapshot.storage_root &&
           (public_compute.image_atomics ? snapshot.image_root : snapshot.texture_root) &&
           !compute_host_sync_status(rendered_compute.host, handle, &status) && !status);
    puts(public_compute.image_atomics ? "GLES image atomics submitted with a pending fence." :
         public_compute.indirect ? "GLES glDispatchComputeIndirect submitted with a pending fence." :
         "Default GLES 3.1 glDispatchCompute submitted the original buffer and gather views with a pending fence.");
    fflush(stdout);
    _Exit(0);
}

static GLuint image_atomic_seed(unsigned unit, unsigned index)
{
    /* Exchange opposite signs of zero at both ends of the row. */
    if (index == 0 || index == 7)
        return (unit ^ (index == 7)) ? 0x80000000u : 0;
    return (unit ? 0xbf800000u : 0x3f800000u) + index;
}

/* Follow each chain of returned words independently. The two images need
 * not serialize invocations in the same order. */
static void check_contended_images(const GLuint words[16])
{
    for (unsigned unit = 0; unit < 2; ++unit) {
        GLuint current = image_atomic_seed(unit, 3);
        unsigned seen = 0;
        for (unsigned step = 0; step < 8; ++step) {
            unsigned lane = 0;
            while (lane < 8 && words[2 * lane + unit] != current)
                ++lane;
            assert(lane < 8 && !(seen & (1u << lane)));
            seen |= 1u << lane;
            current = unit ? words[2 * lane] : current + (1u << lane);
        }
        assert(seen == 0xff);
    }
}

static const char launch_label[] = "image %s [atomic]";

static void check_launch_program(const char *message, GLuint program, bool labelled)
{
    char suffix[80];
    const int n = snprintf(suffix, sizeof(suffix), "[program %u%s%s]", program,
                           labelled ? ": " : "", labelled ? launch_label : "");
    assert(n > 0 && (size_t)n < sizeof(suffix) && strlen(message) >= (size_t)n &&
           !strcmp(message + strlen(message) - n, suffix));
}

struct compute_launch_diagnostics {
    GLuint program;
    bool labelled;
    unsigned count;
    GLuint id;
};

static void check_launch_failure_state(void)
{
    if (public_compute.read_fault) {
        assert((public_compute.recovery ? public_compute.publications == (public_compute.indirect ? 4u : 7u) && public_compute.released == 1 &&
                !rendered_compute.context : public_compute.publication_blocked && rendered_compute.context));
        assert(rendered_compute.syncobj &&
               (int)sync_status[rendered_compute.syncobj] == (public_compute.watchdog ? -ETIMEDOUT : -EIO));
    } else {
        assert(public_compute.released == public_compute.rejected && !rendered_compute.context);
    }
}

static void check_launch_message(GLenum source, GLenum severity, GLsizei length, const GLchar *message)
{
    assert(source == GL_DEBUG_SOURCE_API && severity == GL_DEBUG_SEVERITY_MEDIUM);
    assert(length > 0 && strstr(message, "opengpu: compute launch rejected") &&
           strstr(message, strerror(public_compute.read_fault ? EIO : EINVAL)));
    if (public_compute.history)
        assert(public_compute.diagnostic[0] && strstr(message, public_compute.diagnostic));
    else
        assert(!strstr(message, "device cycle"));
    check_launch_failure_state();
}

static void GLAPIENTRY compute_launch_message(GLenum source, GLenum type, GLuint id, GLenum severity,
    GLsizei length, const GLchar *message, const void *user)
{
    if (type != GL_DEBUG_TYPE_ERROR)
        return;
    struct compute_launch_diagnostics *seen = (void *)user;
    check_launch_message(source, severity, length, message);
    check_launch_program(message, seen->program, seen->labelled);
    assert(!seen->count || seen->id == id);
    seen->id = id;
    ++seen->count;
}

static void check_compute_no_reset(void)
{
    const PFNGLGETGRAPHICSRESETSTATUSARBPROC status =
        (PFNGLGETGRAPHICSRESETSTATUSARBPROC)_glapi_get_proc_address(
            public_compute.es32 ? "glGetGraphicsResetStatus" : "glGetGraphicsResetStatusKHR");
    const unsigned before = public_compute.primary_polls;
    assert(status && status() == GL_NO_ERROR && glGetError() == GL_NO_ERROR);
    assert(public_compute.primary_polls == before + 1);
}

static void check_recovery_bindings(GLuint program, const GLuint images[2], GLuint output)
{
    const PFNGLGETINTEGERI_VPROC indexed = (PFNGLGETINTEGERI_VPROC)_glapi_get_proc_address("glGetIntegeri_v");
    assert(indexed);
    gl_require_integer(GL_CURRENT_PROGRAM, program);
    GLint name = 0;
    if (public_compute.indirect) {
        gl_require_integer(GL_DISPATCH_INDIRECT_BUFFER_BINDING, public_compute.counts_buffer);
        indexed(GL_UNIFORM_BUFFER_BINDING, 5, &name);
        assert(glGetError() == GL_NO_ERROR && (GLuint)name == public_compute.uniform_buffer);
    } else for (unsigned unit = 0; unit < 2; ++unit) {
        indexed(GL_IMAGE_BINDING_NAME, unit, &name);
        assert(glGetError() == GL_NO_ERROR && (GLuint)name == images[unit]);
    }
    indexed(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &name);
    assert(glGetError() == GL_NO_ERROR && (GLuint)name == output);
}

static void check_compute_marker(PFNGLGETDEBUGMESSAGELOGPROC log, GLuint expected)
{
    GLenum source, type, severity;
    GLuint id;
    GLsizei bytes;
    GLchar text[sizeof("marker")];
    assert(log(1, sizeof(text), &source, &type, &id, &severity, &bytes, text) == 1);
    assert(source == GL_DEBUG_SOURCE_APPLICATION && type == GL_DEBUG_TYPE_MARKER &&
           severity == GL_DEBUG_SEVERITY_NOTIFICATION && id == expected &&
           bytes == sizeof(text) && !memcmp(text, "marker", sizeof(text)));
}

static void check_queued_launch_error(PFNGLGETDEBUGMESSAGELOGPROC log, GLint required, GLuint program)
{
    GLenum source, type, severity;
    GLsizei bytes;
    GLchar message[256];
    gl_require_integer(GL_DEBUG_NEXT_LOGGED_MESSAGE_LENGTH, required);
    assert(log(1, required, &source, &type, NULL, &severity, &bytes, message) == 1);
    assert(bytes == required && !message[bytes - 1] && source == GL_DEBUG_SOURCE_API &&
           type == GL_DEBUG_TYPE_ERROR && severity == GL_DEBUG_SEVERITY_MEDIUM &&
           strstr(message, "opengpu: compute launch rejected") && strstr(message, strerror(EIO)));
    if (public_compute.history)
        assert(public_compute.diagnostic[0] && strstr(message, public_compute.diagnostic));
    else
        assert(!strstr(message, "device cycle"));
    check_launch_program(message, program, true);
}

static void check_compute_launch_debug(PFNGLDISPATCHCOMPUTEPROC dispatch, GLuint program,
                                       const GLuint images[2], GLuint output)
{
    const PFNGLDEBUGMESSAGECALLBACKPROC callback =
        (PFNGLDEBUGMESSAGECALLBACKPROC)_glapi_get_proc_address("glDebugMessageCallbackKHR");
    const PFNGLDEBUGMESSAGECONTROLPROC control =
        (PFNGLDEBUGMESSAGECONTROLPROC)_glapi_get_proc_address("glDebugMessageControlKHR");
    const PFNGLPUSHDEBUGGROUPPROC push =
        (PFNGLPUSHDEBUGGROUPPROC)_glapi_get_proc_address("glPushDebugGroupKHR");
    const PFNGLPOPDEBUGGROUPPROC pop =
        (PFNGLPOPDEBUGGROUPPROC)_glapi_get_proc_address("glPopDebugGroupKHR");
    const PFNGLGETDEBUGMESSAGELOGPROC log =
        (PFNGLGETDEBUGMESSAGELOGPROC)_glapi_get_proc_address("glGetDebugMessageLogKHR");
    assert(callback && control && push && pop && log);
    const PFNGLOBJECTLABELPROC label =
        (PFNGLOBJECTLABELPROC)_glapi_get_proc_address("glObjectLabelKHR");
    assert(label);
    label(GL_PROGRAM, program, -1, launch_label);
    assert(glGetError() == GL_NO_ERROR);
    struct compute_launch_diagnostics seen = {.program = program, .labelled = true};
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    callback(compute_launch_message, &seen);
    control(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, GL_TRUE);
    if (public_compute.read_fault) {
        const PFNGLDEBUGMESSAGEINSERTPROC insert =
            (PFNGLDEBUGMESSAGEINSERTPROC)_glapi_get_proc_address("glDebugMessageInsertKHR");
        GLint capacity = 0, required = 0;
        const unsigned callbacks = public_compute.log_recovery ? 0 : 1;
        if (public_compute.log_recovery) {
            assert(insert);
            callback(NULL, NULL);
            gl_require_integer(GL_DEBUG_LOGGED_MESSAGES, 0);
            glGetIntegerv(GL_MAX_DEBUG_LOGGED_MESSAGES, &capacity);
            assert(capacity >= 2);
            for (GLint i = 1; i < capacity; ++i)
                insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, i,
                       GL_DEBUG_SEVERITY_NOTIFICATION, -1, "marker");
            gl_require_integer(GL_DEBUG_LOGGED_MESSAGES, capacity - 1);
        }
        const PFNGLDISPATCHCOMPUTEINDIRECTPROC indirect = public_compute.indirect ?
            (PFNGLDISPATCHCOMPUTEINDIRECTPROC)_glapi_get_proc_address("glDispatchComputeIndirect") : NULL;
        assert(indirect || dispatch);
        if (indirect) indirect(4092);
        else dispatch(2, 1, 1);
        assert(glGetError() == GL_NO_ERROR && seen.count == callbacks);
        if (public_compute.log_recovery) {
            check_launch_failure_state();
            gl_require_integer(GL_DEBUG_LOGGED_MESSAGES, capacity);
            insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, capacity,
                   GL_DEBUG_SEVERITY_NOTIFICATION, -1, "overflow");
            for (GLint i = 1; i < capacity; ++i)
                check_compute_marker(log, i);
            gl_require_integer(GL_DEBUG_LOGGED_MESSAGES, 1);
            glGetIntegerv(GL_DEBUG_NEXT_LOGGED_MESSAGE_LENGTH, &required);
            GLchar text[256];
            assert(required > 1 && (size_t)required <= sizeof(text));
            assert(!log(1, required - 1, NULL, NULL, NULL, NULL, NULL, text));
            gl_require_integer(GL_DEBUG_LOGGED_MESSAGES, 1);
        }
        if (public_compute.recovery) {
            const unsigned failed = rendered_compute.syncobj;
            check_compute_no_reset();
            check_recovery_bindings(program, images, output);
            label(GL_PROGRAM, program, -1, "retry");
            native_compute_recovery_resume(rendered_compute.host);
            int n = snprintf(public_compute.retry_directory, sizeof(public_compute.retry_directory),
                             "%s/retry", public_compute.directory);
            assert(n > 0 && (size_t)n < sizeof(public_compute.retry_directory));
            public_compute.directory = public_compute.retry_directory;
            rendered_compute.syncobj = 0;
            public_compute.read_fault = false;
            if (indirect) indirect(4092);
            else dispatch(2, 1, 1);
            check_compute_no_reset();
            check_recovery_bindings(program, images, output);
            assert(glGetError() == GL_NO_ERROR && seen.count == callbacks && rendered_compute.syncobj &&
                   rendered_compute.syncobj != failed && (int)sync_status[failed] == -EIO);
            if (public_compute.log_recovery) {
                insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, capacity + 1,
                       GL_DEBUG_SEVERITY_NOTIFICATION, -1, "marker");
                gl_require_integer(GL_DEBUG_LOGGED_MESSAGES, 2);
                check_queued_launch_error(log, required, program);
                check_compute_marker(log, capacity + 1);
                gl_require_integer(GL_DEBUG_LOGGED_MESSAGES, 0);
                gl_require_integer(GL_DEBUG_NEXT_LOGGED_MESSAGE_LENGTH, 0);
            }
        }
        callback(NULL, NULL);
        glDisable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDisable(GL_DEBUG_OUTPUT);
        return;
    }
    public_compute.reject_launch = true;
    for (unsigned i = 0; i < 3; ++i) {
        if (i == 2) {
            label(GL_PROGRAM, program, 0, NULL);
            seen.labelled = false;
        }
        if (i == 1) {
            push(GL_DEBUG_SOURCE_APPLICATION, 81, -1, "mute compute");
            control(GL_DEBUG_SOURCE_API, GL_DEBUG_TYPE_ERROR, GL_DONT_CARE, 1, &seen.id, GL_FALSE);
        }
        dispatch(2, 1, 1);
        assert(glGetError() == GL_NO_ERROR && !rendered_compute.syncobj);
        assert(public_compute.rejected == i + 1 && public_compute.released == i + 1);
        assert(seen.count == (i == 2 ? 2 : 1));
        if (i == 1)
            pop();
    }
    callback(NULL, NULL);
    gl_require_integer(GL_DEBUG_LOGGED_MESSAGES, 0);
    label(GL_PROGRAM, program, -1, launch_label);
    dispatch(2, 1, 1);
    label(GL_PROGRAM, program, -1, "replacement");
    assert(glGetError() == GL_NO_ERROR && !rendered_compute.syncobj && seen.count == 2);
    assert(public_compute.rejected == 4 && public_compute.released == 4);
    public_compute.reject_launch = false;
    gl_require_integer(GL_DEBUG_LOGGED_MESSAGES, 1);
    GLint required = 0;
    glGetIntegerv(GL_DEBUG_NEXT_LOGGED_MESSAGE_LENGTH, &required);
    GLchar message[256];
    assert(required > 1 && (size_t)required <= sizeof(message));
    assert(!log(1, required - 1, NULL, NULL, NULL, NULL, NULL, message));
    gl_require_integer(GL_DEBUG_LOGGED_MESSAGES, 1);
    GLenum source, type, severity;
    GLuint id;
    GLsizei bytes;
    assert(log(1, required, &source, &type, &id, &severity, &bytes, message) == 1);
    assert(bytes == required && !message[bytes - 1] && type == GL_DEBUG_TYPE_ERROR);
    assert(id == seen.id);
    check_launch_message(source, severity, bytes - 1, message);
    check_launch_program(message, program, true);
    gl_require_integer(GL_DEBUG_LOGGED_MESSAGES, 0);
    glDisable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    glDisable(GL_DEBUG_OUTPUT);
}

/* Emit straight-line stripes so the shared address proof can cover every
 * word, including the final peer read at byte offset 16380. */
static void full_shared_body(char *body, size_t capacity)
{
    size_t used = 0;
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned stripe = 0; stripe < 32; ++stripe) {
            const unsigned offset = stripe * image_group_items();
            const int n = pass ?
                snprintf(body + used, capacity - used, "sum+=data[(i^16u)+%uu];\n", offset) :
                snprintf(body + used, capacity - used, "data[i+%uu]=0xa1000000u+i+%uu;\n", offset, offset);
            assert(n > 0 && (size_t)n < capacity - used);
            used += n;
        }
        const int n = snprintf(body + used, capacity - used, "%s",
                               pass ? "barrier();" : "memoryBarrierShared();barrier();uint sum=0u;");
        assert(n > 0 && (size_t)n < capacity - used);
        used += n;
    }
}

static GLuint dispatch_image_atomics(void)
{
    const char *version = public_compute.es32 ? "#version 320 es\n" :
        "#version 310 es\n#extension GL_OES_shader_image_atomic : require\n";
    const GLenum target = public_compute.layered_target ? public_compute.layered_target : GL_TEXTURE_2D;
    const bool cube = target == GL_TEXTURE_CUBE_MAP;
    const bool layered = public_compute.layered_target && !public_compute.single_plane;
    const char *type = public_compute.single_plane ? "image2D" : cube ? "imageCube" : target == GL_TEXTURE_3D ? "image3D" :
                       target == GL_TEXTURE_2D_ARRAY ? "image2DArray" : "image2D";
    const char *coordinate = public_compute.single_plane ? "ivec2(int(i&1u),int(i>>1u)-1)" :
                             cube && public_compute.image_mip ? "ivec3(1,1,int(i)-1)" :
                             cube ? "ivec3(0,0,int(i)-1)" :
                             public_compute.layered_target ? "ivec3(1,int(i&1u),int(i>>1u)-1)" :
                             public_compute.bounds_y ? "ivec2(1+int(i&1u),int(i>>1u)-1)" :
                             public_compute.bounded ? "ivec2(int(i)-1+2*int(i>>2u),0)" :
                             public_compute.contended ? "ivec2(3,0)" : "ivec2(int(i),0)";
    const bool full = public_compute.local[0] != 0;
    const GLuint small[] = {4, 1, 1};
    const GLuint *local = full ? public_compute.local : small;
    const char *index = public_compute.shared_group && local[2] > 1 ? "gl_LocalInvocationIndex" : full ?
        "gl_LocalInvocationID.x+gl_WorkGroupSize.x*(gl_LocalInvocationID.y+gl_WorkGroupSize.y*gl_LocalInvocationID.z)" :
        "gl_GlobalInvocationID.x";
    char body[4096] = {0};
    if (public_compute.shared_group) {
        gl_require_integer(GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, 16384);
        full_shared_body(body, sizeof(body));
        if (local[2] > 1) {
            /* Keep each coordinate observable in addition to the linear ID. */
            const char tag[] = "sum+=gl_LocalInvocationID.x+(gl_LocalInvocationID.y<<8u)"
                               "+(gl_LocalInvocationID.z<<16u);";
            assert(strlen(body) + sizeof(tag) <= sizeof(body));
            strcat(body, tag);
        }
    }
    char source[sizeof(body) + 1024];
    int length = snprintf(source, sizeof(source),
        "%sconst bool contended=%s;\n"
        "precision highp int; precision highp float;"
        "layout(local_size_x=%u,local_size_y=%u,local_size_z=%u) in;"
        "layout(binding=0,r32ui) coherent uniform highp u%s counter;"
        "layout(binding=1,r32f) coherent uniform highp %s valueImage;"
        "layout(std430,binding=0) buffer Result { uvec2 oldValues[]; };"
        "%svoid main(){uint i=%s; %s %s p=%s;"
        "uint old=imageAtomicAdd(counter,p,%s);"
        "float prior=imageAtomicExchange(valueImage,p,uintBitsToFloat(old));"
        "oldValues[i]=uvec2(old,floatBitsToUint(prior));}",
        version, public_compute.contended ? "true" : "false", local[0], local[1], local[2], type, type,
        public_compute.shared_group ?
            (image_group_items() == 96 ? "shared uint data[3072];" : "shared uint data[4096];") : "",
        index, body,
        layered ? "ivec3" : "ivec2", coordinate,
        public_compute.shared_group ? "sum" : "contended ? (1u << i) : 1u");
    assert(length > 0 && (size_t)length < sizeof(source));
    GLuint program = glCreateProgram(), shader = compile_gl_shader(GL_COMPUTE_SHADER, source);
    glAttachShader(program, shader);
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    assert(linked);
    GLint linked_size[3];
    glGetProgramiv(program, GL_COMPUTE_WORK_GROUP_SIZE, linked_size);
    assert(glGetError() == GL_NO_ERROR);
    for (unsigned axis = 0; axis < 3; ++axis)
        assert(linked_size[axis] == (GLint)local[axis]);
    if (full) {
        gl_require_integer(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, 128);
        for (unsigned axis = 0; axis < 3; ++axis) {
            GLint limit = 0;
            glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, axis, &limit);
            assert(glGetError() == GL_NO_ERROR && limit == 128);
        }
    }
    glUseProgram(program);
    const PFNGLBINDIMAGETEXTUREPROC bind_image =
        (PFNGLBINDIMAGETEXTUREPROC)_glapi_get_proc_address("glBindImageTexture");
    const PFNGLTEXSTORAGE2DPROC storage = (PFNGLTEXSTORAGE2DPROC)_glapi_get_proc_address("glTexStorage2D");
    const PFNGLDISPATCHCOMPUTEPROC dispatch = (PFNGLDISPATCHCOMPUTEPROC)_glapi_get_proc_address("glDispatchCompute");
    const PFNGLTEXSTORAGE3DPROC storage3d = (PFNGLTEXSTORAGE3DPROC)_glapi_get_proc_address("glTexStorage3D");
    assert(bind_image && storage && dispatch && (!public_compute.layered_target || cube || storage3d));
    GLuint images[2], output, initial[256] = {0};
    if (public_compute.bounded)
        for (unsigned i = 0; i < ARRAY_SIZE(initial); ++i)
            initial[i] = 0xdeadbeef;
    glGenTextures(2, images);
    for (unsigned unit = 0; unit < 2; ++unit) {
        GLenum format = unit ? GL_R32F : GL_R32UI;
        GLuint bits[128];
        for (unsigned i = 0; i < (full ? image_group_items() : 8); ++i)
            bits[i] = image_atomic_seed(unit, i);
        glBindTexture(target, images[unit]);
        const GLenum red = unit ? GL_RED : GL_RED_INTEGER;
        const GLenum data_type = unit ? GL_FLOAT : GL_UNSIGNED_INT;
        if (cube && public_compute.image_mip) {
            storage(target, 3, format, 4, 4);
            for (unsigned face = 0; face < 6; ++face) {
                const GLenum side = GL_TEXTURE_CUBE_MAP_POSITIVE_X + face;
                GLuint lower[16], middle[4], upper = (unit ? 0xc0000000u : 0x40000000u) + face;
                for (unsigned i = 0; i < ARRAY_SIZE(lower); ++i)
                    lower[i] = (unit ? 0xbf000000u : 0x3f000000u) + 16 * face + i;
                for (unsigned i = 0; i < ARRAY_SIZE(middle); ++i)
                    middle[i] = image_atomic_seed(unit, 4 * face + i);
                glTexSubImage2D(side, 0, 0, 0, 4, 4, red, data_type, lower);
                glTexSubImage2D(side, 1, 0, 0, 2, 2, red, data_type, middle);
                glTexSubImage2D(side, 2, 0, 0, 1, 1, red, data_type, &upper);
            }
        } else if (cube) {
            storage(target, 1, format, 1, 1);
            for (unsigned face = 0; face < 6; ++face)
                glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, 0, 0, 1, 1, red, data_type, bits + face + 1);
        } else if (public_compute.layered_target) {
            if (public_compute.image_mip) {
                const GLsizei planes = target == GL_TEXTURE_3D ? 4 : 2;
                GLuint lower[64], upper[2];
                for (unsigned i = 0; i < ARRAY_SIZE(lower); ++i)
                    lower[i] = (unit ? 0xbf000000u : 0x3f000000u) + i;
                for (unsigned i = 0; i < ARRAY_SIZE(upper); ++i)
                    upper[i] = (unit ? 0xc0000000u : 0x40000000u) + i;
                storage3d(target, 3, format, 4, 4, planes);
                glTexSubImage3D(target, 0, 0, 0, 0, 4, 4, planes, red, data_type, lower);
                glTexSubImage3D(target, 2, 0, 0, 0, 1, 1, target == GL_TEXTURE_3D ? 1 : 2,
                                red, data_type, upper);
            } else {
                storage3d(target, 1, format, 2, 2, 2);
            }
            glTexSubImage3D(target, public_compute.image_mip, 0, 0, 0, 2, 2, 2, red, data_type, bits);
        } else {
            const GLsizei width = full ? image_group_items() : public_compute.bounds_y ? 4 : 8;
            const GLsizei height = public_compute.bounds_y ? 2 : 1;
            if (public_compute.image_mip) {
                assert(public_compute.image_mip == 2 && width == 4 && height == 2);
                storage(target, 4, format, 16, 8);
                for (unsigned level = 0; level < 4; ++level) {
                    if (level == public_compute.image_mip) continue;
                    const unsigned w = 16u >> level, h = 8u >> level;
                    GLuint guard[128];
                    for (unsigned i = 0; i < w * h; ++i)
                        guard[i] = (unit ? 0xbf000000u : 0x3f000000u) + 256 * level + i;
                    glTexSubImage2D(target, level, 0, 0, w, h, red, data_type, guard);
                }
            } else {
                storage(target, 1, format, width, height);
            }
            glTexSubImage2D(target, public_compute.image_mip, 0, 0, width, height, red, data_type, bits);
        }
        bind_image(unit, images[unit], public_compute.image_mip, layered, public_compute.image_layer, GL_READ_WRITE, format);
    }
    glGenBuffers(1, &output);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, output);
    glBufferData(GL_SHADER_STORAGE_BUFFER, full ? 8 * image_group_items() : 64, initial, GL_DYNAMIC_READ);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, output);
    assert(glGetError() == GL_NO_ERROR);
    if (public_compute.debug_retry || public_compute.read_fault)
        check_compute_launch_debug(dispatch, program, images, output);
    if (public_compute.read_fault || public_compute.recovery)
        return output;
    dispatch(full ? 1 : 2, 1, 1);
    assert(glGetError() == GL_NO_ERROR);
    return output;
}

static GLuint dispatch_compute_textures(GLuint *counter, GLuint initial[16])
{
    const PFNGLTEXBUFFERRANGEOESPROC tex_buffer_range =
        (PFNGLTEXBUFFERRANGEOESPROC)_glapi_get_proc_address("glTexBufferRangeOES");
    const PFNGLDISPATCHCOMPUTEPROC dispatch = (PFNGLDISPATCHCOMPUTEPROC)_glapi_get_proc_address("glDispatchCompute");
    assert(tex_buffer_range && dispatch);
    char source_buffer[1024];
    char gather_fetch[256];
    /* The OES storage extension enables sampler2DMSArray in ES 3.10; the
     * float sampler returns normalized values whose bits are stored. */
    const int fetch_length = snprintf(gather_fetch, sizeof(gather_fetch), "%s",
        public_compute.msaa ?
            "{ float sampled = texelFetch(gatherView,ivec3(0,0,int(lane&1u)),int(lane>>1)).r; "
            "uint bits = floatBitsToUint(sampled); gathered = uvec4(bits,bits,0u,0u); }" :
        public_compute.offset ?
            "gathered = uvec4(textureLodOffset(gatherView,vec2(0.25),0.0,ivec2(-1,1)).r,"
            "textureLodOffset(gatherView,vec2(0.25),0.0,ivec2(1,-2)).r,0u,0u);" :
        public_compute.border ? "gathered = textureGatherOffset(gatherView,vec2(0.5),ivec2(2));" :
        "gathered = textureGatherOffset(gatherView,vec2(0.5),ivec2(0));");
    assert(fetch_length > 0 && (size_t)fetch_length < sizeof(gather_fetch));
    /* Gather red is 27. The runtime trip count is 0, 1, 2 or 3. Y
     * records the last iteration and Z records only odd iterations.
     * X and W are written by every lane after reconvergence. */
    const char *loop =
        "uint trips=(lane+gathered.x+1u)&3u;"
        "uint acc=value+uint(count);"
        "for(uint i=0u;i<trips;i++){"
        "acc=acc*3u+gathered.y+i; pixels[lane].y=acc;"
        "if((i&1u)!=0u) pixels[lane].z=acc;}"
        "memoryBarrierBuffer();"
        "pixels[lane].x=acc; pixels[lane].w=trips+gathered.x;";
    const int source_length = snprintf(source_buffer, sizeof(source_buffer),
        "%s%s"
        "precision highp int; precision highp float; layout(local_size_x=4) in;"
        "layout(binding=0) uniform highp %sBuffer bufferView;"
        "layout(binding=1) uniform highp %s gatherView;"
        "%s%slayout(std430,binding=0) %sbuffer Output { uvec4 pixels[]; };"
        "void main(){uint lane=gl_LocalInvocationID.x; int count=textureSize(bufferView);"
        "%s value=texelFetch(bufferView,%s).r;"
        "uvec4 gathered; %s %s}",
        public_compute.es32 ? "#version 320 es\n" : "#version 310 es\n #extension GL_OES_texture_buffer : require\n",
        public_compute.msaa ? "#extension GL_OES_texture_storage_multisample_2d_array : require\n" : "",
        public_compute.buffer_float ? "sampler" : public_compute.buffer_signed ? "isampler" : "usampler",
        public_compute.msaa ? "sampler2DMSArray" : "usampler2D",
        public_compute.short_counter ? "layout(binding=0,offset=0) uniform highp atomic_uint c[2];" : "",
        public_compute.bounded ? "layout(std140,binding=5) uniform ShortBlock { uvec4 data; } ub;" : "",
        public_compute.short_storage ? "" : "writeonly ",
        public_compute.buffer_float ? "float" : public_compute.buffer_signed ? "int" : "uint",
        /* Lanes 0..3 read first, last, -1 and count, respectively. */
        public_compute.bounded ? "int(lane&1u)*(count-1+2*int(lane>>1u))-int(lane>>1u)" :
                                 "int(lane&1u)*(count-1)",
        gather_fetch,
        public_compute.short_storage ?
            "uint y=pixels[lane].y; uint old=atomicAdd(pixels[lane].z,7u);"
            "pixels[lane].x=value+y+old; pixels[lane].y=uint(count);"
            "pixels[lane].w=gathered.x+gathered.y+ub.data.x+ub.data.w;" :
        public_compute.short_counter ?
            "uint old=atomicCounterIncrement(c[lane&1u]);"
            "pixels[lane]=uvec4(value,uint(count),gathered.x+ub.data.x,gathered.y+ub.data.w+old);" :
        public_compute.bounded ? "pixels[lane]=uvec4(value,uint(count),gathered.x+ub.data.x,gathered.y+ub.data.w);" :
        public_compute.flow ? loop : public_compute.buffer_float ?
            "pixels[lane]=uvec4(floatBitsToUint(value),uint(count),gathered.xy);" :
            "pixels[lane]=uvec4(uint(value),uint(count),gathered.xy);");
    assert(source_length > 0 && (size_t)source_length < sizeof(source_buffer));
    const char *source = source_buffer;
    const GLuint program = glCreateProgram(), shader = compile_gl_shader(GL_COMPUTE_SHADER, source);
    glAttachShader(program, shader);
    glLinkProgram(program);
    GLint linked;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char message[4096];
        glGetProgramInfoLog(program, sizeof(message), NULL, message);
        fprintf(stderr, "%s\n", message);
    }
    assert(linked && glGetError() == GL_NO_ERROR);
    glUseProgram(program);

    if (public_compute.bounded) {
        GLuint block;
        const GLuint seed[] = {13, 29, 41, 53};
        glGenBuffers(1, &block);
        glBindBuffer(GL_UNIFORM_BUFFER, block);
        glBufferData(GL_UNIFORM_BUFFER, 256 + sizeof(seed), NULL, GL_STATIC_DRAW);
        glBufferSubData(GL_UNIFORM_BUFFER, 256, sizeof(seed), seed);
        glBindBufferRange(GL_UNIFORM_BUFFER, 5, block, 256, 4);
        public_compute.uniform_buffer = block;
        assert(glGetError() == GL_NO_ERROR);
    }

    if (public_compute.short_counter) {
        const GLuint seed[] = {0, 0, 0, 0, 3, 19};
        glGenBuffers(1, counter);
        glBindBuffer(GL_ATOMIC_COUNTER_BUFFER, *counter);
        glBufferData(GL_ATOMIC_COUNTER_BUFFER, sizeof(seed), seed, GL_DYNAMIC_COPY);
        glBindBufferRange(GL_ATOMIC_COUNTER_BUFFER, 0, *counter, 16, 4);
        assert(glGetError() == GL_NO_ERROR);
    }
    GLuint data[2], textures[2];
    glGenBuffers(ARRAY_SIZE(data), data);
    glGenTextures(ARRAY_SIZE(textures), textures);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, data[0]);

    if (public_compute.flow || public_compute.bounded)
        for (unsigned i = 0; i < 16; ++i)
            initial[i] = 0xdeadbeef;
    glBufferData(GL_SHADER_STORAGE_BUFFER, 16 * sizeof(*initial), initial, GL_DYNAMIC_READ);
    if (public_compute.short_storage)
        glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 0, data[0], 0, 52);
    else
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, data[0]);
    glBindBuffer(GL_TEXTURE_BUFFER_OES, data[1]);
    const GLuint guard[3] = {91, 92, 93};
    glBufferData(GL_TEXTURE_BUFFER_OES, SAMPLE_BUFFER_OFFSET + SAMPLE_BUFFER_BYTES +
                 (public_compute.bounded ? sizeof(guard) : 0), NULL, GL_STATIC_DRAW);
    if (public_compute.bounded) {
        glBufferSubData(GL_TEXTURE_BUFFER_OES, SAMPLE_BUFFER_OFFSET - sizeof(guard), sizeof(guard), guard);
        glBufferSubData(GL_TEXTURE_BUFFER_OES, SAMPLE_BUFFER_OFFSET + SAMPLE_BUFFER_BYTES, sizeof(guard), guard);
    }
    const GLuint first[] = {public_compute.buffer_float ? 0x41300000u : 11, 0, 0};
    /* 0x41300000 is the bit pattern of 11.0f; 0x42140000 is 37.0f. */
    const GLuint last[] = {public_compute.buffer_float ? 0x42140000u : 37, 0, 0};
    glBufferSubData(GL_TEXTURE_BUFFER_OES, SAMPLE_BUFFER_OFFSET, sizeof(first), first);
    glBufferSubData(GL_TEXTURE_BUFFER_OES, SAMPLE_BUFFER_OFFSET + SAMPLE_BUFFER_BYTES - sizeof(last), sizeof(last), last);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_BUFFER_OES, textures[0]);
    tex_buffer_range(GL_TEXTURE_BUFFER_OES, public_compute.buffer_float ? GL_RGB32F :
                     public_compute.buffer_signed ? GL_RGB32I : GL_RGB32UI,
                     data[1], SAMPLE_BUFFER_OFFSET, SAMPLE_BUFFER_BYTES);
    glActiveTexture(GL_TEXTURE1);
    if (public_compute.msaa) {
        assert(strstr((const char *)glGetString(GL_EXTENSIONS),
                      "GL_OES_texture_storage_multisample_2d_array "));
        const PFNGLTEXSTORAGE3DMULTISAMPLEOESPROC storage_msaa =
            (PFNGLTEXSTORAGE3DMULTISAMPLEOESPROC)_glapi_get_proc_address("glTexStorage3DMultisampleOES");
        assert(storage_msaa);
        glBindTexture(GL_TEXTURE_2D_MULTISAMPLE_ARRAY_OES, textures[1]);
        storage_msaa(GL_TEXTURE_2D_MULTISAMPLE_ARRAY_OES, 4, GL_RGBA8, 2, 2, 2, GL_TRUE);
    } else {
        glBindTexture(GL_TEXTURE_2D, textures[1]);
        const GLubyte pixels[4][4] = {{13, 0, 0, 255}, {19, 0, 0, 255}, {27, 0, 0, 255}, {43, 0, 0, 255}};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8UI, 2, 2, 0, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, pixels);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    if (public_compute.border) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
        const PFNGLTEXPARAMETERIUIVEXTPROC set_uint =
            (PFNGLTEXPARAMETERIUIVEXTPROC)_glapi_get_proc_address("glTexParameterIuivEXT");
        const GLuint border_color[4] = {77, 88, 99, 111};
        assert(set_uint);
        set_uint(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border_color);
    }
    assert(glGetError() == GL_NO_ERROR);
    if (public_compute.indirect) {
        GLuint buffer, counts[2048];
        memset(counts, 0x6b, sizeof(counts));
        counts[1023] = counts[1024] = counts[1025] = 1;
        glGenBuffers(1, &buffer);
        glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, buffer);
        public_compute.counts_buffer = buffer;
        glBufferData(GL_DISPATCH_INDIRECT_BUFFER, sizeof(counts), counts, GL_STATIC_DRAW);
        const PFNGLDISPATCHCOMPUTEINDIRECTPROC dispatch_indirect =
            (PFNGLDISPATCHCOMPUTEINDIRECTPROC)_glapi_get_proc_address("glDispatchComputeIndirect");
        assert(dispatch_indirect && glGetError() == GL_NO_ERROR);
        if (public_compute.read_fault)
            check_compute_launch_debug(NULL, program, NULL, data[0]);
        else
            dispatch_indirect(4092);
        assert(glGetError() == GL_NO_ERROR);
    } else {
        dispatch(1, 1, 1);
    }
    if (public_compute.flow) {
        const PFNGLMEMORYBARRIERPROC barrier =
            (PFNGLMEMORYBARRIERPROC)_glapi_get_proc_address("glMemoryBarrier");
        assert(barrier);
        barrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        assert(public_compute.published);
    }
    return data[0];
}

static int public_compute_textures_impl(const char *graphics_profile, const char *compute_profile, const char *directory)
{
    rendered_compute.host = public_compute.flow && !public_compute.indirect ? native_published_compute_open(compute_profile) :
                                                 native_rendered_compute_open(compute_profile);
    native_compute_ioctl = public_compute_textures_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context_ex(&manager, graphics_profile, NULL, NULL,
                                                                 false, false, public_compute.watchdog || public_compute.recovery,
                                                                 public_compute.bounded);
    if (public_compute.bounded) {
        assert(!strstr((const char *)glGetString(GL_EXTENSIONS), "GL_KHR_robust_buffer_access_behavior"));
        /* ES 3.1 exposes this query only with KHR_robustness. */
        if (strstr((const char *)glGetString(GL_EXTENSIONS), "GL_KHR_robustness")) {
            GLboolean robust = GL_FALSE;
            glGetBooleanv(GL_CONTEXT_ROBUST_ACCESS_KHR, &robust);
            assert(glGetError() == GL_NO_ERROR && robust);
        }
        assert(opengpu_pipe_vertex_attribute_bounds(context->pipe));
        const unsigned caps[] = {
            OPENGPU_PARAM_COMPUTE_BUFFER_BOUNDS, OPENGPU_PARAM_COMPUTE_TEXEL_FETCH_BOUNDS,
            OPENGPU_PARAM_GRAPHICS_UNIFORM_BOUNDS, OPENGPU_PARAM_VERTEX_ATTRIBUTE_BOUNDS,
            OPENGPU_PARAM_GRAPHICS_TEXEL_FETCH_BOUNDS, OPENGPU_PARAM_NATIVE_FRAGMENT_BUFFERS,
        };
        struct pipe_screen *screen = manager.screen;
        for (unsigned i = 0; i < ARRAY_SIZE(caps); ++i) {
            public_compute.missing_cap = caps[i];
            assert(!screen->get_param(screen, PIPE_CAP_ROBUST_BUFFER_ACCESS_BEHAVIOR));
            errno = 0;
            assert(!screen->context_create(screen, NULL, PIPE_CONTEXT_ROBUST_BUFFER_ACCESS) && errno == EOPNOTSUPP);
        }
        public_compute.missing_cap = 0;
        assert(!screen->get_param(screen, PIPE_CAP_ROBUST_BUFFER_ACCESS_BEHAVIOR));
        int (*const policies[])(struct pipe_context *, int) = {
            opengpu_pipe_set_compute_buffer_bounds, opengpu_pipe_set_compute_texel_fetch_bounds,
            opengpu_pipe_set_graphics_uniform_bounds, opengpu_pipe_set_vertex_attribute_bounds,
            opengpu_pipe_set_graphics_texel_fetch_bounds, opengpu_pipe_set_fragment_buffer_bounds,
        };
        for (unsigned i = 0; i < ARRAY_SIZE(policies); ++i) {
            errno = 0;
            assert(policies[i](context->pipe, 0) < 0 && errno == EPERM);
        }
    }
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, public_compute.es32 ? 2 : 1);
    unsigned reserved;
    assert(!compute_host_context_create(rendered_compute.host, &reserved) &&
           reserved == opengpu_gallium_context_id(context->pipe));
    public_compute.primary_id = reserved;
    if (public_compute.recovery) {
        gl_require_integer(GL_RESET_NOTIFICATION_STRATEGY, GL_LOSE_CONTEXT_ON_RESET);
        check_compute_no_reset();
    }
    public_compute.directory = directory;
    rendered_compute.dispatching = true;
    native_original_allocate = public_compute_allocate;
    native_original_close = public_compute_close;
    native_original_refcount = public_compute_refcount;
    native_sync_wait = public_compute_texture_wait;

    GLuint counter = 0, initial[16] = {0};
    GLuint output = public_compute.image_atomics ? dispatch_image_atomics() :
                    dispatch_compute_textures(&counter, initial);
    if (public_compute.read_fault) {
        assert(directory && public_compute.publication_blocked && glGetError() == GL_NO_ERROR);
        if (public_compute.watchdog) {
            const PFNGLGETGRAPHICSRESETSTATUSARBPROC status =
                (PFNGLGETGRAPHICSRESETSTATUSARBPROC)_glapi_get_proc_address(
                    public_compute.es32 ? "glGetGraphicsResetStatus" : "glGetGraphicsResetStatusKHR");
            assert(status && status() == GL_GUILTY_CONTEXT_RESET_ARB && status() == GL_NO_ERROR);
            GLint untouched = -1;
            glGetIntegerv(GL_MAJOR_VERSION, &untouched);
            assert(glGetError() == GL_CONTEXT_LOST && untouched == -1);
            native_compute_finish_watchdog(rendered_compute.host, directory);
        } else {
            native_compute_job_finish_failed(rendered_compute.host, directory, public_compute.indirect);
        }
        assert(!compute_host_destroy(rendered_compute.host) && !native_kernel_session_destroy(session));
        native_kernel_profile_destroy(profile);
        puts(public_compute.watchdog ? "GLES compute watchdog delivered a guilty reset once." :
             "GLES physical compute read fault delivered EIO and a synchronous debug error.");
        return 0;
    }
    glFinish();
    assert(directory && glGetError() == GL_NO_ERROR && rendered_compute.syncobj &&
           sync_status[rendered_compute.syncobj] == 1);
    {
        char result_path[4096];
        const int path_length = snprintf(result_path, sizeof(result_path), "%s/results/record-0.memory", directory);
        assert(path_length > 0 && (size_t)path_length < sizeof(result_path));
        if (!public_compute.flow && !public_compute.recovery)
            assert(!compute_host_import_returned(rendered_compute.host, result_path));
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, output);
        const PFNGLMAPBUFFERRANGEPROC map_buffer_range =
            (PFNGLMAPBUFFERRANGEPROC)_glapi_get_proc_address("glMapBufferRange");
        const PFNGLUNMAPBUFFERPROC unmap_buffer =
            (PFNGLUNMAPBUFFERPROC)_glapi_get_proc_address("glUnmapBuffer");
        assert(map_buffer_range && unmap_buffer);
        GLuint words[16];
        const bool full = public_compute.local[0] != 0;
        const GLuint *mapped = map_buffer_range(GL_SHADER_STORAGE_BUFFER, 0, full ? 8 * image_group_items() : sizeof(words), GL_MAP_READ_BIT);
        assert(mapped && glGetError() == GL_NO_ERROR);
        if (full)
            for (unsigned lane = 0; lane < image_group_items(); ++lane)
                for (unsigned unit = 0; unit < 2; ++unit)
                    assert(mapped[2 * lane + unit] == image_atomic_seed(unit, lane));
        memcpy(words, mapped, sizeof(words));
        const GLboolean unmapped = unmap_buffer(GL_SHADER_STORAGE_BUFFER);
        assert(unmapped);
        const GLuint gathered_first = public_compute.offset ? 43 : public_compute.border ? 77 : 27;
        const GLuint gathered_second = public_compute.offset ? 19 : public_compute.border ? 77 : 43;
        /* Seeded msaa reds by (layer=lane&1, sample=lane>>1): 21,34,32,45,
         * stored as floatBitsToUint(red / 255). */
        static const GLuint expected_msaa[16] = {11, 65536, 0x3da8a8a9u, 0x3da8a8a9u,
                                                 37, 65536, 0x3e088889u, 0x3e088889u,
                                                 11, 65536, 0x3e008081u, 0x3e008081u,
                                                 37, 65536, 0x3e34b4b5u, 0x3e34b4b5u};
        GLuint plain_expected[16] = {
            public_compute.buffer_float ? 0x41300000u : 11, 65536, gathered_first, gathered_second,
            public_compute.buffer_float ? 0x42140000u : 37, 65536, gathered_first, gathered_second,
            public_compute.buffer_float ? 0x41300000u : 11, 65536, gathered_first, gathered_second,
            public_compute.buffer_float ? 0x42140000u : 37, 65536, gathered_first, gathered_second};
        if (public_compute.image_atomics && !public_compute.contended) {
            for (unsigned i = 0; i < 8; ++i) {
                static const int y_indices[] = {-1, -1, 1, 2, 5, 6, -1, -1};
                static const int z_indices[] = {-1, -1, 1, 3, 5, 7, -1, -1};
                static const int plane_indices[] = {-1, -1, 4, 5, 6, 7, -1, -1};
                const bool cube_mip = public_compute.layered_target == GL_TEXTURE_CUBE_MAP && public_compute.image_mip;
                const int x = cube_mip && public_compute.single_plane ? (i >= 2 && i < 6 ? (int)i + 18 : -1) :
                              cube_mip ? (i && i < 7 ? (int)i * 4 - 1 : -1) :
                              public_compute.single_plane ? plane_indices[i] :
                              public_compute.layered_target == GL_TEXTURE_CUBE_MAP ? (i && i < 7 ? (int)i : -1) :
                              public_compute.layered_target ? z_indices[i] :
                              public_compute.bounds_y ? y_indices[i] :
                              public_compute.bounded ? (int)i + (i < 4 ? -1 : 1) : (int)i;
                for (unsigned unit = 0; unit < 2; ++unit)
                    plain_expected[2 * i + unit] = x < 0 || x >= (cube_mip ? 24 : 8) ? 0 : image_atomic_seed(unit, x);
            }
        } else if (public_compute.bounded) {
            plain_expected[8] = plain_expected[12] = 0;
            for (unsigned lane = 0; lane < 4; ++lane)
                plain_expected[4 * lane + 2] += 13;
        }
        if (public_compute.short_storage) {
            for (unsigned lane = 0; lane < 3; ++lane) {
                plain_expected[4 * lane] += 2u * initial[0];
                plain_expected[4 * lane + 2] = initial[0] + 7u;
                plain_expected[4 * lane + 3] = 27 + 43 + 13;
            }
            memcpy(plain_expected + 13, initial + 13, 3 * sizeof(GLuint));
        }
        if (public_compute.short_counter) {
            /* Even lanes receive 3 and 4 in either order. Odd lanes must return zero. */
            assert((words[3] == 46 && words[11] == 47) || (words[3] == 47 && words[11] == 46));
            plain_expected[3] = words[3];
            plain_expected[11] = words[11];
            glBindBuffer(GL_ATOMIC_COUNTER_BUFFER, counter);
            const GLuint *values = map_buffer_range(GL_ATOMIC_COUNTER_BUFFER, 16, 8, GL_MAP_READ_BIT);
            assert(values && values[0] == 5 && values[1] == 19 && unmap_buffer(GL_ATOMIC_COUNTER_BUFFER));
        }
        static const GLuint expected_flow[16] = {
            65547, 0xdeadbeef, 0xdeadbeef, 27,
            196762, 196762, 0xdeadbeef, 28,
            590096, 590096, 590096, 29,
            1771035, 1771035, 590330, 30
        };
        const GLuint *expected = public_compute.flow ? expected_flow :
                                 public_compute.msaa ? expected_msaa : plain_expected;
        assert(glGetError() == GL_NO_ERROR);
        if (public_compute.contended)
            check_contended_images(words);
        else
            assert(!memcmp(words, expected, sizeof(words)));
        puts("GLES compute SSBO read back through the public API.");
        fflush(stdout);
    }
    if (public_compute.flow || public_compute.recovery)
        native_compute_job_end_cleanup(rendered_compute.host, public_compute.indirect);
    else
        native_compute_job_finish(rendered_compute.host, directory, public_compute.indirect);
    assert(!compute_host_destroy(rendered_compute.host) && !native_kernel_session_destroy(session));
    native_kernel_profile_destroy(profile);
    puts(public_compute.indirect ? "GLES glDispatchComputeIndirect completed with observed context cleanup." :
         public_compute.es32 ? "GLES 3.2 image atomics completed with observed context cleanup." :
         "Default GLES 3.1 glDispatchCompute completed with observed context cleanup.");
    return 0;
}

static int public_compute_textures(const char *graphics_profile, const char *compute_profile, const char *directory,
                                   bool flow)
{
    public_compute.flow = flow;
    public_compute.buffer_signed = false;
    public_compute.buffer_float = false;
    public_compute.border = false;
    public_compute.msaa = false;
    return public_compute_textures_impl(graphics_profile, compute_profile, directory);
}

static int public_compute_textures_i(const char *graphics_profile, const char *compute_profile, const char *directory)
{
    public_compute.buffer_signed = true;
    public_compute.buffer_float = false;
    public_compute.border = false;
    public_compute.msaa = false;
    return public_compute_textures_impl(graphics_profile, compute_profile, directory);
}

static int public_compute_textures_f(const char *graphics_profile, const char *compute_profile, const char *directory)
{
    public_compute.buffer_signed = false;
    public_compute.buffer_float = true;
    public_compute.border = false;
    public_compute.msaa = false;
    return public_compute_textures_impl(graphics_profile, compute_profile, directory);
}

static int public_compute_textures_border(const char *graphics_profile, const char *compute_profile, const char *directory)
{
    public_compute.buffer_signed = false;
    public_compute.buffer_float = false;
    public_compute.border = true;
    public_compute.msaa = false;
    return public_compute_textures_impl(graphics_profile, compute_profile, directory);
}

static int public_compute_textures_msaa(const char *graphics_profile, const char *compute_profile, const char *directory)
{
    public_compute.buffer_signed = false;
    public_compute.buffer_float = false;
    public_compute.border = false;
    public_compute.msaa = true;
    return public_compute_textures_impl(graphics_profile, compute_profile, directory);
}
