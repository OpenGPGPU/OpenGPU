/* SPDX-License-Identifier: MIT */
#define _POSIX_C_SOURCE 200809L
#include "opengpu.h"
#include "opengpu_raster_capabilities.h"
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <linux/sync_file.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

int opengpu_open(const char *path)
{
    return open(path ? path : "/dev/dri/card0", O_RDWR | O_CLOEXEC);
}

int opengpu_capabilities(int fd, uint64_t *value)
{
    struct drm_opengpu_param param = { .param = OPENGPU_PARAM_CAPABILITIES };
    if (!value) { errno = EINVAL; return -1; }
    if (ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) < 0) return -1;
    *value = param.value;
    return 0;
}

int opengpu_shader_config(int fd, uint32_t *value)
{
    struct drm_opengpu_param param = { .param = OPENGPU_PARAM_SHADER_CONFIG };
    if (!value) { errno = EINVAL; return -1; }
    if (ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) < 0) return -1;
    if (param.value > UINT32_MAX) { errno = EPROTO; return -1; }
    *value = (uint32_t)param.value;
    return 0;
}

int opengpu_driver_features(int fd, uint64_t *value)
{
    struct drm_opengpu_param param = { .param = OPENGPU_PARAM_DRIVER_FEATURES };
    if (!value) { errno = EINVAL; return -1; }
    if (ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) < 0) {
        if (errno != EINVAL && errno != ENOTTY) return -1;
        *value = 0;
        return 0;
    }
    *value = param.value;
    return 0;
}

int opengpu_context_reset_supported(int fd)
{
    struct drm_opengpu_param param = {.param = OPENGPU_PARAM_CONTEXT_RESET_SUPPORT};
    int result;

    do {
        result = ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param);
    } while (result < 0 && errno == EINTR);
    return result == 0 && param.value == 1;
}

int opengpu_native_vertex_textures_supported(int fd)
{
    struct drm_opengpu_param param = {.param = OPENGPU_PARAM_NATIVE_VERTEX_TEXTURES};
    return ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) == 0 && param.value == 1;
}

int opengpu_context_reset_status(int fd, uint32_t context_id)
{
    struct drm_opengpu_context_reset request = {.context_id = context_id};
    int result;

    do {
        result = ioctl(fd, DRM_IOCTL_OPENGPU_CONTEXT_RESET, &request);
    } while (result < 0 && errno == EINTR);
    if (result < 0)
        return -1;
    if (request.status > OPENGPU_CONTEXT_RESET_UNKNOWN) {
        errno = EPROTO;
        return -1;
    }
    return (int)request.status;
}

int opengpu_native_layout(int fd, uint64_t *value)
{
    struct drm_opengpu_param param = { .param = OPENGPU_PARAM_NATIVE_LAYOUT };
    if (!value) { errno = EINVAL; return -1; }
    if (ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) < 0) return -1;
    *value = param.value;
    return 0;
}

static int get_param_words(int fd, uint32_t base, uint32_t *words, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        struct drm_opengpu_param param = { .param = base + i };
        if (ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) < 0) return -1;
        if (param.value > UINT32_MAX) { errno = EPROTO; return -1; }
        words[i] = (uint32_t)param.value;
    }
    return 0;
}

int opengpu_native_raster_line_width(int fd, struct opengpu_line_width_range *range)
{
    uint32_t word;

    if (!range) { errno = EINVAL; return -1; }
    if (get_param_words(fd, OPENGPU_PARAM_NATIVE_RASTER_LINE_WIDTH, &word, 1))
        return -1;
    if (!word) { errno = EOPNOTSUPP; return -1; }
    if (opengpu_decode_line_width_range(word, range)) { errno = EPROTO; return -1; }
    return 0;
}

int opengpu_native_caps(int fd, uint32_t words[OPENGPU_PARAM_NATIVE_CAPS_WORDS])
{
    uint32_t result[OPENGPU_PARAM_NATIVE_CAPS_WORDS];
    if (!words) { errno = EINVAL; return -1; }
    if (get_param_words(fd, OPENGPU_PARAM_NATIVE_CAPS_BASE, result, OPENGPU_PARAM_NATIVE_CAPS_WORDS))
        return -1;
    memcpy(words,result,sizeof(result));
    return 0;
}

int opengpu_native_sample_caps(int fd, uint32_t words[OPENGPU_PARAM_NATIVE_SAMPLE_WORDS])
{
    uint32_t result[OPENGPU_PARAM_NATIVE_SAMPLE_WORDS];
    if (!words) { errno = EINVAL; return -1; }
    if (get_param_words(fd, OPENGPU_PARAM_NATIVE_SAMPLE_BASE, result, 1)) {
        if (errno == EINVAL || errno == ENOTTY) errno = ENOTSUP;
        return -1;
    }
    if (!result[0]) { errno = ENOTSUP; return -1; }
    if (get_param_words(fd, OPENGPU_PARAM_NATIVE_SAMPLE_BASE + 1,
                        result + 1, OPENGPU_PARAM_NATIVE_SAMPLE_WORDS - 1))
        return -1;
    memcpy(words, result, sizeof(result));
    return 0;
}

static int tessellation_joint_caps(int fd, uint32_t profile_base, uint32_t frame_base,
    uint32_t *profile, uint32_t *frame)
{
    _Static_assert(OPENGPU_PARAM_TESS_JOINT_PROFILE_WORDS == OPENGPU_PARAM_TESS_JOINT_GEOMETRY_PROFILE_WORDS,
        "joint profile query width");
    _Static_assert(OPENGPU_PARAM_TESS_JOINT_FRAME_WORDS == OPENGPU_PARAM_TESS_JOINT_GEOMETRY_FRAME_WORDS,
        "joint frame query width");
    uint32_t caps[OPENGPU_PARAM_TESS_JOINT_PROFILE_WORDS];
    uint32_t native[OPENGPU_PARAM_TESS_JOINT_FRAME_WORDS];
    if (!profile || !frame) { errno = EINVAL; return -1; }
    if (get_param_words(fd, profile_base, caps, OPENGPU_PARAM_TESS_JOINT_PROFILE_WORDS) ||
        get_param_words(fd, frame_base, native, OPENGPU_PARAM_TESS_JOINT_FRAME_WORDS))
        return -1;
    memcpy(profile, caps, sizeof(caps));
    memcpy(frame, native, sizeof(native));
    return 0;
}

int opengpu_tessellation_joint_caps(int fd, uint32_t *profile, uint32_t *frame)
{
    return tessellation_joint_caps(fd, OPENGPU_PARAM_TESS_JOINT_PROFILE_BASE,
        OPENGPU_PARAM_TESS_JOINT_FRAME_BASE, profile, frame);
}

int opengpu_tessellation_joint_geometry_caps(int fd, uint32_t *profile, uint32_t *frame)
{
    return tessellation_joint_caps(fd, OPENGPU_PARAM_TESS_JOINT_GEOMETRY_PROFILE_BASE,
        OPENGPU_PARAM_TESS_JOINT_GEOMETRY_FRAME_BASE, profile, frame);
}

int opengpu_native_submit(int fd, const struct drm_opengpu_submit_native_binned *request,
    uint64_t *fence_sequence)
{
    if (!request || !fence_sequence) { errno=EINVAL;return -1; }
    struct drm_opengpu_submit_native_binned command=*request;
    if (ioctl(fd,DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED,&command)<0) return -1;
    *fence_sequence=command.fence_seqno;
    return 0;
}

int opengpu_tessellation_joint_submit(int fd, const struct drm_opengpu_submit_tessellation_joint *request,
    uint64_t *fence_sequence)
{
    if (!request || !fence_sequence) { errno = EINVAL; return -1; }
    struct drm_opengpu_submit_tessellation_joint command = *request;
    if (ioctl(fd, DRM_IOCTL_OPENGPU_SUBMIT_TESSELLATION_JOINT, &command) < 0) return -1;
    *fence_sequence = command.fence_seqno;
    return 0;
}

int opengpu_tessellation_joint_geometry_submit(int fd,
    const struct drm_opengpu_submit_tessellation_joint_geometry *request, uint64_t *fence_sequence)
{
    if (!request || !fence_sequence) { errno = EINVAL; return -1; }
    struct drm_opengpu_submit_tessellation_joint_geometry command = *request;
    if (ioctl(fd, DRM_IOCTL_OPENGPU_SUBMIT_TESSELLATION_JOINT_GEOMETRY, &command) < 0) return -1;
    *fence_sequence = command.joint.fence_seqno;
    return 0;
}

int opengpu_joint_feedback_control(int fd, struct drm_opengpu_joint_feedback *request)
{
    if (!request) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_JOINT_FEEDBACK, request);
}

int opengpu_compute_local_limits(int fd, uint32_t *items, uint32_t *axis)
{
    struct drm_opengpu_param count = { .param = OPENGPU_PARAM_COMPUTE_LOCAL_ITEMS };
    struct drm_opengpu_param dimension = { .param = OPENGPU_PARAM_COMPUTE_LOCAL_AXIS };

    if (!items || !axis || items == axis) { errno = EINVAL; return -1; }
    if (ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &count) < 0 ||
        ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &dimension) < 0)
        return -1;
    if (count.value > UINT32_MAX || dimension.value > count.value ||
        (!!count.value != !!dimension.value)) { errno = EPROTO; return -1; }
    *items = (uint32_t)count.value;
    *axis = (uint32_t)dimension.value;
    return 0;
}

int opengpu_has_image_dimensions(int fd)
{
    struct drm_opengpu_param param = {.param = OPENGPU_PARAM_IMAGE_DIMENSIONS};
    return ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) == 0 && param.value == 1;
}

int opengpu_has_native_fragment_images(int fd)
{
    struct drm_opengpu_param param = {.param = OPENGPU_PARAM_NATIVE_FRAGMENT_IMAGES};
    return ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) == 0 && param.value == 1;
}

int opengpu_has_native_fragment_buffers(int fd)
{
    struct drm_opengpu_param param = {.param = OPENGPU_PARAM_NATIVE_FRAGMENT_BUFFERS};
    return ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) == 0 && param.value == 1;
}

int opengpu_has_graphics_texel_fetch_bounds(int fd)
{
    struct drm_opengpu_param param = {.param = OPENGPU_PARAM_GRAPHICS_TEXEL_FETCH_BOUNDS};
    return ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) == 0 && param.value == 1;
}

int opengpu_has_vertex_attribute_bounds(int fd)
{
    struct drm_opengpu_param param = {.param = OPENGPU_PARAM_VERTEX_ATTRIBUTE_BOUNDS};
    return ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) == 0 && param.value == 1;
}

int opengpu_has_graphics_uniform_bounds(int fd)
{
    struct drm_opengpu_param param = {.param = OPENGPU_PARAM_GRAPHICS_UNIFORM_BOUNDS};
    return ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) == 0 && param.value == 1;
}

int opengpu_compute_texel_fetch_bounds_supported(int fd)
{
    struct drm_opengpu_param param = {.param = OPENGPU_PARAM_COMPUTE_TEXEL_FETCH_BOUNDS};
    return ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) == 0 && param.value == 1;
}

int opengpu_compute_buffer_bounds_supported(int fd)
{
    struct drm_opengpu_param param = {.param = OPENGPU_PARAM_COMPUTE_BUFFER_BOUNDS};
    return ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &param) == 0 && param.value == 1;
}

int opengpu_compute_shared_limits(int fd, uint32_t *base, uint32_t *bytes,
                                  uint32_t *lanes)
{
    struct drm_opengpu_param address = { .param = OPENGPU_PARAM_COMPUTE_SHARED_BASE };
    struct drm_opengpu_param capacity = { .param = OPENGPU_PARAM_COMPUTE_SHARED_BYTES };
    struct drm_opengpu_param width = { .param = OPENGPU_PARAM_COMPUTE_SHARED_LANES };

    if (!base || !bytes || !lanes || base == bytes || base == lanes || bytes == lanes) {
        errno = EINVAL; return -1;
    }
    if (ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &address) < 0 ||
        ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &capacity) < 0 ||
        ioctl(fd, DRM_IOCTL_OPENGPU_GET_PARAM, &width) < 0)
        return -1;
    if (address.value > UINT32_MAX || capacity.value > UINT32_MAX ||
        width.value > UINT32_MAX || ((address.value | capacity.value) & 3u) ||
        address.value + capacity.value > UINT64_C(0x100000000) ||
        (!!capacity.value != !!width.value) || (!capacity.value && address.value)) {
        errno = EPROTO; return -1;
    }
    *base = (uint32_t)address.value;
    *bytes = (uint32_t)capacity.value;
    *lanes = (uint32_t)width.value;
    return 0;
}

int opengpu_display_size(int fd, uint32_t *width, uint32_t *height)
{
    struct drm_mode_card_res resources = { 0 };
    struct drm_mode_get_connector connector = { 0 };
    struct drm_mode_crtc current = { 0 };
    struct drm_mode_modeinfo modes[8] = { 0 };
    uint32_t connector_id = 0, crtc_id = 0;
    uint32_t encoders[8] = { 0 }, framebuffers[8] = { 0 };
    uint32_t connector_encoders[8] = { 0 }, properties[32] = { 0 };
    uint64_t property_values[32] = { 0 };

    if (!width || !height) { errno = EINVAL; return -1; }
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &resources) < 0) return -1;
    if (resources.count_connectors != 1 || resources.count_crtcs != 1 ||
        resources.count_encoders > 8 || resources.count_fbs > 8) {
        errno = ENODEV; return -1;
    }
    resources.connector_id_ptr = (uintptr_t)&connector_id;
    resources.crtc_id_ptr = (uintptr_t)&crtc_id;
    resources.encoder_id_ptr = (uintptr_t)encoders;
    resources.fb_id_ptr = (uintptr_t)framebuffers;
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &resources) < 0) return -1;
    connector.connector_id = connector_id;
    if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &connector) < 0 ||
        !connector.count_modes || connector.count_modes > 8 ||
        connector.count_encoders > 8 ||
        connector.count_props > 32) {
        errno = ENODEV; return -1;
    }
    connector.modes_ptr = (uintptr_t)modes;
    connector.encoders_ptr = (uintptr_t)connector_encoders;
    connector.props_ptr = (uintptr_t)properties;
    connector.prop_values_ptr = (uintptr_t)property_values;
    if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &connector) < 0) return -1;
    /* Dynamic KMS exposes the native mode plus smaller alternatives. The
     * first connector mode is the preferred maximum, so ask the CRTC for the
     * mode currently selected by Weston instead of assuming one connector
     * mode. */
    current.crtc_id = crtc_id;
    if (!ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &current) && current.mode_valid &&
        current.mode.hdisplay && current.mode.vdisplay) {
        *width = current.mode.hdisplay;
        *height = current.mode.vdisplay;
        return 0;
    }
    *width = modes[0].hdisplay;
    *height = modes[0].vdisplay;
    return 0;
}

int opengpu_context_create(int fd, uint32_t *id)
{
    struct drm_opengpu_context context = { 0 };
    if (!id) { errno = EINVAL; return -1; }
    if (ioctl(fd, DRM_IOCTL_OPENGPU_CONTEXT_CREATE, &context) < 0) return -1;
    *id = context.id;
    return 0;
}

int opengpu_context_destroy(int fd, uint32_t id)
{
    struct drm_opengpu_context context = { .id = id };
    return ioctl(fd, DRM_IOCTL_OPENGPU_CONTEXT_DESTROY, &context);
}

int opengpu_buffer_create(int fd, uint32_t bytes, struct opengpu_buffer *buffer)
{
    struct drm_opengpu_create_buffer create = {
        .width = (bytes + 3u) / 4u, .height = 1, .bpp = 32 };
    void *mapping;
    int saved;
    if (!buffer || !bytes || bytes > UINT32_MAX - 3u) {
        errno = EINVAL; return -1;
    }
    memset(buffer, 0, sizeof(*buffer));
    if (ioctl(fd, DRM_IOCTL_OPENGPU_CREATE_BUFFER, &create) < 0) return -1;
    mapping = mmap(NULL, create.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                   fd, create.offset);
    if (mapping == MAP_FAILED) goto fail;
    buffer->handle = create.handle;
    buffer->size = create.size;
    buffer->map = mapping;
    return 0;
fail:
    saved = errno;
    { struct drm_gem_close close = { .handle = create.handle };
      ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close); }
    errno = saved;
    return -1;
}

int opengpu_buffer_destroy(int fd, struct opengpu_buffer *buffer)
{
    int result;
    if (!buffer || !buffer->handle) { errno = EINVAL; return -1; }
    if (buffer->map) munmap(buffer->map, buffer->size);
    { struct drm_gem_close close = { .handle = buffer->handle };
      result = ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close); }
    if (!result) memset(buffer, 0, sizeof(*buffer));
    return result;
}

int opengpu_bind(int fd, const struct drm_opengpu_resource *resource)
{
    if (!resource) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_RESOURCE_BIND, resource);
}

int opengpu_unbind(int fd, uint32_t context_id, uint32_t slot)
{
    struct drm_opengpu_resource resource = { .context_id = context_id,
                                             .slot = slot };
    return ioctl(fd, DRM_IOCTL_OPENGPU_RESOURCE_UNBIND, &resource);
}

int opengpu_compute(int fd, struct drm_opengpu_compute *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_COMPUTE, command);
}

int opengpu_compute_textures(int fd, struct drm_opengpu_compute_textures *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_COMPUTE_TEXTURES, command);
}

int opengpu_compute_storage(int fd, struct drm_opengpu_compute_storage *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_COMPUTE_STORAGE, command);
}

int opengpu_compute_uniform_resources(int fd,
    struct drm_opengpu_compute_uniform_resources *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_COMPUTE_UNIFORM_RESOURCES, command);
}

int opengpu_compute_resources(int fd, struct drm_opengpu_compute_resources *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_COMPUTE_RESOURCES, command);
}

int opengpu_compute_images(int fd, struct drm_opengpu_compute_images *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_COMPUTE_IMAGES, command);
}

int opengpu_compute_textured_images(int fd, struct drm_opengpu_compute_textured_images *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_COMPUTE_TEXTURED_IMAGES, command);
}

int opengpu_compute_image_resources(int fd, struct drm_opengpu_compute_image_resources *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_COMPUTE_IMAGE_RESOURCES, command);
}

int opengpu_compute_counter_resources(int fd, struct drm_opengpu_compute_counter_resources *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_COMPUTE_COUNTER_RESOURCES, command);
}

int opengpu_compute_counter_source_resources(int fd, struct drm_opengpu_compute_counter_source_resources *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_COMPUTE_COUNTER_SOURCE_RESOURCES, command);
}

int opengpu_compute_indirect_resources(int fd, struct drm_opengpu_compute_indirect_resources *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_COMPUTE_INDIRECT_RESOURCES, command);
}

int opengpu_render(int fd, struct drm_opengpu_submit *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_SUBMIT, command);
}

int opengpu_fill(int fd, struct drm_opengpu_fill *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_FILL, command);
}

int opengpu_blit(int fd, struct drm_opengpu_blit *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_BLIT, command);
}

int opengpu_strided_blit(int fd, struct drm_opengpu_strided_blit *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_STRIDED_BLIT, command);
}

int opengpu_resolve(int fd, struct drm_opengpu_resolve *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_RESOLVE, command);
}

int opengpu_invalidate(int fd, struct drm_opengpu_invalidate *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_INVALIDATE, command);
}

int opengpu_sync_create(int fd, uint32_t *handle)
{
    struct drm_syncobj_create create = { 0 };
    if (!handle) { errno = EINVAL; return -1; }
    if (ioctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &create) < 0) return -1;
    *handle = create.handle;
    return 0;
}

int opengpu_sync_destroy(int fd, uint32_t handle)
{
    struct drm_syncobj_destroy destroy = { .handle = handle };
    return ioctl(fd, DRM_IOCTL_SYNCOBJ_DESTROY, &destroy);
}

int opengpu_sync_wait(int fd, uint32_t handle, int64_t timeout_ms)
{
    struct drm_syncobj_wait wait = { .handles = (uintptr_t)&handle,
                                    .count_handles = 1,
                                    .flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL |
                                             DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT };
    struct timespec now;
    int64_t seconds, nanoseconds;
    if (timeout_ms < 0 || clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
        if (timeout_ms < 0) errno = EINVAL;
        return -1;
    }
    seconds = timeout_ms / 1000;
    nanoseconds = (timeout_ms % 1000) * INT64_C(1000000);
    if (seconds > (INT64_MAX / INT64_C(1000000000)) - now.tv_sec - 1) {
        errno = EOVERFLOW; return -1;
    }
    wait.timeout_nsec = (now.tv_sec + seconds) * INT64_C(1000000000) +
                        now.tv_nsec + nanoseconds;
    return ioctl(fd, DRM_IOCTL_SYNCOBJ_WAIT, &wait);
}

int opengpu_sync_wait_success(int fd, uint32_t handle, int64_t timeout_ms)
{
    struct drm_syncobj_handle export = {
        .handle = handle,
        .flags = DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE,
    };
    struct sync_file_info info = { 0 };
    int result, saved;
    if (opengpu_sync_wait(fd, handle, timeout_ms) < 0) return -1;
    if (ioctl(fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &export) < 0) return -1;
    result = ioctl(export.fd, SYNC_IOC_FILE_INFO, &info);
    saved = errno;
    close(export.fd);
    if (result < 0) { errno = saved; return -1; }
    if (info.status != 1) { errno = EIO; return -1; }
    return 0;
}

int opengpu_query(int fd, struct drm_opengpu_query *command)
{
    if (!command) { errno = EINVAL; return -1; }
    return ioctl(fd, DRM_IOCTL_OPENGPU_QUERY, command);
}

int opengpu_visibility_query_control(int fd, struct drm_opengpu_visibility_query *request)
{
    int ret;

    if (!request) {
        errno = EINVAL;
        return -1;
    }
    do {
        ret = ioctl(fd, DRM_IOCTL_OPENGPU_VISIBILITY_QUERY, request);
    } while (ret < 0 && errno == EINTR);
    return ret;
}
