/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_GALLIUM_INTERNAL_H
#define OPENGPU_GALLIUM_INTERNAL_H

#include "pipe_opengpu.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "opengpu_image_layout.h"

#define OPENGPU_VB_SLOTS 8u
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
#define OPENGPU_BOUND_INPUTS 16u
#else
#define OPENGPU_BOUND_INPUTS OPENGPU_VB_SLOTS
#endif

static inline int opengpu_format(enum pipe_format format)
{
    switch (format) {
    case PIPE_FORMAT_R8G8B8A8_UNORM: return OPENGPU_FORMAT_RGBA8;
    case PIPE_FORMAT_B8G8R8A8_UNORM: return OPENGPU_FORMAT_BGRA8;
    case PIPE_FORMAT_R8G8B8X8_UNORM: return OPENGPU_FORMAT_RGBX8;
    case PIPE_FORMAT_B8G8R8X8_UNORM: return OPENGPU_FORMAT_BGRX8;
    default: return -1;
    }
}

/* Legacy packed textures use four storage bytes. Compose their channel
 * order with the user view before the native RGBA8 sampler sees it. */
static inline unsigned opengpu_packed_sampler_channel(enum pipe_format format, unsigned channel)
{
    if (channel == PIPE_SWIZZLE_W &&
        (format == PIPE_FORMAT_R8G8B8X8_UNORM || format == PIPE_FORMAT_B8G8R8X8_UNORM))
        return PIPE_SWIZZLE_1;
    if (format == PIPE_FORMAT_B8G8R8A8_UNORM || format == PIPE_FORMAT_B8G8R8X8_UNORM) {
        if (channel == PIPE_SWIZZLE_X) return PIPE_SWIZZLE_Z;
        if (channel == PIPE_SWIZZLE_Z) return PIPE_SWIZZLE_X;
    }
    return channel;
}

struct opengpu_resource {
    struct pipe_resource base;
    struct pipe_opengpu_resource *gpu;
    struct opengpu_image_layout image;
    bool joint_color;
    bool joint_depth;
};

static inline bool opengpu_fp32_depth_format(enum pipe_format format)
{
    return format == PIPE_FORMAT_Z32_FLOAT || format == PIPE_FORMAT_Z32_FLOAT_S8X24_UINT;
}

static inline unsigned opengpu_joint_depth_format(enum pipe_format format)
{
    /* TypedDepthFormat in the native image and raster descriptors. */
    switch (format) {
    case PIPE_FORMAT_Z16_UNORM: return 1;
    case PIPE_FORMAT_Z24X8_UNORM: return 2;
    case PIPE_FORMAT_Z32_FLOAT: return 3;
    case PIPE_FORMAT_Z24_UNORM_S8_UINT: return 4;
    case PIPE_FORMAT_Z32_FLOAT_S8X24_UINT: return 5;
    default: return 0;
    }
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
/* The pinned Mesa state tracker uses this nonzero PIPE_CAP_SAMPLE_SHADING
 * value for the ES sample-shading, variables, and interpolation bundle. */
#define OPENGPU_MESA_SAMPLE_SHADING_WITH_INTERPOLATION 2
struct opengpu_native_frame_limits;
struct opengpu_native_sample_runtime;
const struct opengpu_native_frame_limits *opengpu_screen_joint_frame_limits(struct pipe_screen *);
bool opengpu_screen_joint_feedback(struct pipe_screen *);
bool opengpu_screen_vertex_feedback(struct pipe_screen *);
bool opengpu_screen_joint_textures(struct pipe_screen *);
bool opengpu_screen_fragment_textures(struct pipe_screen *);
bool opengpu_screen_vertex_textures(struct pipe_screen *);
const struct opengpu_native_sample_runtime *opengpu_screen_sample_runtime(struct pipe_screen *);
int opengpu_native_color_format(enum pipe_format);
int opengpu_native_depth_format(enum pipe_format);
bool opengpu_screen_joint_advanced_blend(struct pipe_screen *);
struct pipe_fence_handle {
    struct pipe_reference reference;
    int fd;
    uint32_t syncobj;
};
#endif

static inline unsigned opengpu_vertex_buffer_slots(struct pipe_screen *screen)
{
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (opengpu_screen_joint_frame_limits(screen) || opengpu_screen_sample_runtime(screen))
        return OPENGPU_BOUND_INPUTS;
#else
    (void)screen;
#endif
    return OPENGPU_VB_SLOTS;
}

struct opengpu_resource *opengpu_resource(struct pipe_resource *resource);
struct pipe_opengpu_screen *opengpu_screen_gpu(struct pipe_screen *screen);
struct pipe_context *opengpu_pipe_context_create(struct pipe_screen *screen,
                                                 void *priv, unsigned flags);
/* Private overrides cannot weaken a robust context. */
int opengpu_pipe_set_compute_buffer_bounds(struct pipe_context *pipe, int enable);
int opengpu_pipe_set_compute_texel_fetch_bounds(struct pipe_context *pipe, int enable);
int opengpu_pipe_set_vertex_attribute_bounds(struct pipe_context *pipe, int enable);
bool opengpu_pipe_vertex_attribute_bounds(struct pipe_context *pipe);
int opengpu_pipe_set_graphics_texel_fetch_bounds(struct pipe_context *pipe, int enable);
int opengpu_pipe_set_graphics_uniform_bounds(struct pipe_context *pipe, int enable);
int opengpu_pipe_set_fragment_buffer_bounds(struct pipe_context *pipe, int enable);
int opengpu_native_graphics_flags(struct pipe_context *pipe, uint32_t *flags);
int opengpu_native_fragment_buffer_flags(struct pipe_context *pipe, bool bounded, uint32_t *flags);
/* Borrowed sources from actual stage constant callbacks; no job submission or
 * ownership transfer occurs until the protected native producer accepts them. */
int opengpu_native_uniform_stages(struct pipe_context *,
    const struct pipe_opengpu_uniform_view [2][13], const unsigned [2][13],
    bool query_layout, struct drm_opengpu_native_uniform_stage [2]);
int opengpu_native_graphics_uniform_sources(struct pipe_context *pipe,
    const unsigned required[2][13], struct drm_opengpu_native_uniform_stage stages[2]);
uint32_t opengpu_native_graphics_context_id(struct pipe_context *);
uint32_t opengpu_gallium_context_id(struct pipe_context *);
/* Borrow a bound GEM view until the next bind or context destruction. */
int opengpu_native_joint_geometry_uniform_binding(struct pipe_context *, enum pipe_shader_type,
    unsigned slot, struct pipe_constant_buffer *);

#endif
