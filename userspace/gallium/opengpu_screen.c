/* SPDX-License-Identifier: MIT */
/* Gallium screen. Resources are OpenGPU GEMs. Clear, draw, and present are
 * submitted by opengpu_context.c. This file does not rasterize. */
#include "opengpu_public.h"
#include "opengpu_internal.h"
#include "opengpu_buffer_views.h"
#include "opengpu_six_stage_texture_abi.h"
#include "opengpu_vertex_formats.h"
#include "opengpu.h"
#include "opengpu_raster_capabilities.h"
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
#include "opengpu_native_frame_internal.h"
#include "opengpu_native_geometry_abi.h"
#include "opengpu_native_runtime.h"
#include "opengpu_native_sample_program.h"
#include "opengpu_tess_frontend.h"
#include "opengpu_uniform_abi.h"
#include "opengpu_transform_feedback_abi.h"
#include "util/u_inlines.h"
#include "util/format/u_format.h"
#endif

#include "pipe/p_defines.h"
#include "frontend/winsys_handle.h"
#include "util/u_memory.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

enum { OPENGPU_MAX_TEXTURE_2D_SIZE = 2048 };

struct opengpu_screen {
    struct pipe_screen base;
    struct pipe_opengpu_screen *gpu;
    struct opengpu_line_width_range line_width;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    struct opengpu_native_frame_limits joint_frame;
    struct opengpu_native_sample_runtime sample_runtime;
    struct opengpu_native_frame_limits sample_frame;
    bool joint_feedback, joint_textures, joint_advanced_blend;
#endif
};

static struct opengpu_screen *oscreen(struct pipe_screen *screen)
{
    return (struct opengpu_screen *)screen;
}

struct opengpu_resource *opengpu_resource(struct pipe_resource *resource)
{
    return (struct opengpu_resource *)resource;
}

struct pipe_opengpu_screen *opengpu_screen_gpu(struct pipe_screen *screen)
{
    return oscreen(screen)->gpu;
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
const struct opengpu_native_frame_limits *opengpu_screen_joint_frame_limits(struct pipe_screen *screen)
{
    const struct opengpu_native_frame_limits *limits = &oscreen(screen)->joint_frame;
    return limits->width ? limits : NULL;
}

bool opengpu_screen_joint_feedback(struct pipe_screen *screen)
{
    const struct opengpu_screen *gpu = oscreen(screen);
    return gpu->joint_frame.width && gpu->joint_feedback;
}

bool opengpu_screen_vertex_feedback(struct pipe_screen *screen)
{
    return opengpu_screen_joint_feedback(screen) && opengpu_screen_sample_runtime(screen) &&
        pipe_opengpu_screen_native_vertex_feedback(oscreen(screen)->gpu);
}

bool opengpu_screen_joint_textures(struct pipe_screen *screen)
{
    const struct opengpu_screen *gpu = oscreen(screen);
    return gpu->joint_frame.width && gpu->joint_textures;
}

bool opengpu_screen_joint_advanced_blend(struct pipe_screen *screen)
{
    const struct opengpu_screen *gpu = oscreen(screen);
    return gpu->joint_frame.width && gpu->joint_advanced_blend;
}

const struct opengpu_native_sample_runtime *opengpu_screen_sample_runtime(struct pipe_screen *screen)
{
    const struct opengpu_screen *gpu = oscreen(screen);
    return gpu->sample_frame.width ? &gpu->sample_runtime : NULL;
}

bool opengpu_screen_fragment_textures(struct pipe_screen *screen)
{
    return opengpu_screen_sample_runtime(screen) &&
        pipe_opengpu_screen_native_fragment_textures(oscreen(screen)->gpu);
}

bool opengpu_screen_vertex_textures(struct pipe_screen *screen)
{
    return opengpu_screen_sample_runtime(screen) &&
        pipe_opengpu_screen_native_vertex_textures(oscreen(screen)->gpu);
}

int opengpu_native_color_format(enum pipe_format format)
{
    /* The first 36 storage IDs are the complete typed color attachment
     * catalog. Sampled mip chains have additional layout requirements. */
    const int id = opengpu_buffer_sampler_format(format);
    return (unsigned)id <= OPENGPU_TEXTURE_FORMAT_RGBA32F ? id : -1;
}

int opengpu_native_depth_format(enum pipe_format format)
{
    if (format == PIPE_FORMAT_S8_UINT)
        return 6; /* Separate stencil slot in the sample frame. */
    const unsigned joint = opengpu_joint_depth_format(format);
    return joint ? (int)joint : -1;
}

static int joint_render_target_format(enum pipe_format format)
{
    switch (format) {
    case PIPE_FORMAT_R32G32B32A32_UINT:
    case PIPE_FORMAT_R32G32B32A32_FLOAT:
    case PIPE_FORMAT_R8G8B8A8_SRGB:
        return opengpu_buffer_sampler_format(format);
    default:
        return -1;
    }
}

static const struct opengpu_native_frame_limits *native_attachment_limits(struct pipe_screen *screen,
    enum pipe_format format, unsigned samples, unsigned bindings)
{
    const struct opengpu_screen *gpu = oscreen(screen);
    if (format == PIPE_FORMAT_Z16_UNORM)
        return (bindings & PIPE_BIND_DEPTH_STENCIL) && samples > 1 && gpu->sample_frame.width &&
            opengpu_screen_fragment_textures(screen) ? &gpu->sample_frame : NULL;
    if ((bindings & PIPE_BIND_DEPTH_STENCIL) && samples > 1) {
        if (gpu->sample_frame.width && opengpu_native_depth_format(format) >= 0)
            return &gpu->sample_frame;
        if (opengpu_joint_depth_format(format))
            return opengpu_screen_joint_frame_limits(screen);
    }
    if (!(bindings & PIPE_BIND_RENDER_TARGET))
        return NULL;
    if (gpu->sample_frame.width && opengpu_native_color_format(format) >= 0 &&
        (format != PIPE_FORMAT_R8G8B8A8_UNORM || samples > 1))
        return &gpu->sample_frame;
    return joint_render_target_format(format) >= 0 ? opengpu_screen_joint_frame_limits(screen) : NULL;
}

static bool screen_attachmentless_samples(struct pipe_screen *screen, unsigned samples)
{
    if (!opengpu_screen_fragment_textures(screen))
        return false;
    /* Mesa derives the advertised framebuffer extent from the 2D texture limit. */
    const struct opengpu_native_tile_request request = {
        .width = OPENGPU_MAX_TEXTURE_2D_SIZE,
        .height = OPENGPU_MAX_TEXTURE_2D_SIZE,
        .samples = samples,
    };
    struct opengpu_native_tile_layout layout;
    return !opengpu_native_tile_plan_joint(&request, &oscreen(screen)->sample_frame, &layout);
}
#endif

static void screen_destroy(struct pipe_screen *screen)
{
    struct opengpu_screen *og = oscreen(screen);

    pipe_opengpu_screen_destroy(og->gpu);
    FREE(og);
}

static const char *screen_get_name(struct pipe_screen *screen)
{
    (void)screen;
    return "opengpu";
}

static const char *screen_get_vendor(struct pipe_screen *screen)
{
    (void)screen;
    return "opengpu";
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static bool screen_has_compute_runtime(struct pipe_opengpu_screen *gpu)
{
    uint32_t items, axis, base, bytes, lanes;
    return pipe_opengpu_screen_compute_checked_texture_resources(gpu) &&
        pipe_opengpu_screen_compute_image_backings(gpu) &&
        pipe_opengpu_screen_compute_counter_source(gpu) &&
        pipe_opengpu_screen_compute_uniforms(gpu) &&
        !pipe_opengpu_screen_compute_limits(gpu, &items, &axis) && items >= 128 &&
        !pipe_opengpu_screen_compute_shared_limits(gpu, &base, &bytes, &lanes) && bytes >= 16384;
}

static bool screen_has_es31_texture_units(struct pipe_screen *screen)
{
    /* Each base stage must bind 16 independent sampler/view pairs.
     * Surplus compute slots cannot compensate for a short raster stage. */
    const enum pipe_shader_type stages[] = {PIPE_SHADER_VERTEX, PIPE_SHADER_FRAGMENT, PIPE_SHADER_COMPUTE};
    if (!screen->get_shader_param)
        return false;
    for (unsigned i = 0; i < sizeof(stages) / sizeof(stages[0]); ++i) {
        if (screen->get_shader_param(screen, stages[i], PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS) < 16 ||
            screen->get_shader_param(screen, stages[i], PIPE_SHADER_CAP_MAX_SAMPLER_VIEWS) < 16)
            return false;
    }
    return true;
}

static bool screen_has_es31_storage(struct pipe_screen *screen)
{
    const int alignment = screen->get_param(screen, PIPE_CAP_SHADER_BUFFER_OFFSET_ALIGNMENT);
    const int buffers = screen->get_param(screen, PIPE_CAP_MAX_COMBINED_SHADER_BUFFERS);
    const int counters = screen->get_param(screen, PIPE_CAP_MAX_COMBINED_HW_ATOMIC_COUNTERS);
    const int outputs = screen->get_param(screen, PIPE_CAP_MAX_COMBINED_SHADER_OUTPUT_RESOURCES);

    /* Zero combined caps use Gallium defaults. The compute stage alone
     * must satisfy the ES 3.1 minima even without fragment storage.
     * Constant buffer zero holds the 1024 default uniform components. */
    return alignment > 0 && alignment <= 256 &&
        (uint32_t)screen->get_param(screen, PIPE_CAP_MAX_SHADER_BUFFER_SIZE_UINT) >= (1u << 27) &&
        (!buffers || buffers >= 4) && (!counters || counters >= 8) && (!outputs || outputs >= 4) &&
        screen->get_shader_param(screen, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_MAX_CONST_BUFFER0_SIZE) >= 4096 &&
        screen->get_shader_param(screen, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_MAX_CONST_BUFFERS) >= 13 &&
        screen->get_shader_param(screen, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_MAX_SHADER_BUFFERS) >= 4 &&
        screen->get_shader_param(screen, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_MAX_SHADER_IMAGES) >= 4 &&
        screen->get_shader_param(screen, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_MAX_HW_ATOMIC_COUNTERS) >= 8 &&
        screen->get_shader_param(screen, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_MAX_HW_ATOMIC_COUNTER_BUFFERS) >= 1;
}

static bool screen_has_es31_work_groups(struct pipe_screen *screen)
{
    /* Mesa queries the advertised IR paths through Gallium. Native capacity
     * alone cannot establish the limits visible to the GL context. */
    const enum pipe_shader_ir paths[] = {PIPE_SHADER_IR_TGSI, PIPE_SHADER_IR_NIR};
    if (!screen->get_compute_param)
        return false;
    for (unsigned i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
        uint64_t dimensions = 0, grid[3] = {0}, block[3] = {0}, threads = 0, shared = 0;
        if (screen->get_compute_param(screen, paths[i], PIPE_COMPUTE_CAP_GRID_DIMENSION,
                                      &dimensions) != sizeof(dimensions) || dimensions != 3 ||
            screen->get_compute_param(screen, paths[i], PIPE_COMPUTE_CAP_MAX_GRID_SIZE, grid) != sizeof(grid) ||
            screen->get_compute_param(screen, paths[i], PIPE_COMPUTE_CAP_MAX_BLOCK_SIZE, block) != sizeof(block) ||
            screen->get_compute_param(screen, paths[i], PIPE_COMPUTE_CAP_MAX_THREADS_PER_BLOCK, &threads) != sizeof(threads) ||
            screen->get_compute_param(screen, paths[i], PIPE_COMPUTE_CAP_MAX_LOCAL_SIZE, &shared) != sizeof(shared) ||
            grid[0] < 65535 || grid[1] < 65535 || grid[2] < 65535 ||
            block[0] < 128 || block[1] < 128 || block[2] < 64 || threads < 128 || shared < 16384)
            return false;
    }
    return true;
}

static bool screen_has_es31_runtime(struct pipe_screen *screen)
{
    const struct opengpu_screen *native = oscreen(screen);
    uint32_t items, axis;

    return opengpu_screen_vertex_feedback(screen) && opengpu_screen_vertex_textures(screen) &&
        opengpu_screen_fragment_textures(screen) && opengpu_screen_joint_textures(screen) &&
        native->sample_frame.samples >= 4 && screen_attachmentless_samples(screen, native->sample_frame.samples) &&
        pipe_opengpu_screen_native_interleaved_multisample(native->gpu) &&
        pipe_opengpu_screen_native_texture_gather(native->gpu) &&
        screen_has_compute_runtime(native->gpu) && screen_has_es31_texture_units(screen) &&
        pipe_opengpu_screen_compute_shared_atomics(native->gpu) &&
        pipe_opengpu_screen_compute_storage_atomics(native->gpu) &&
        /* Mesa 22.3.6 always exposes OES_shader_image_atomic on ES 3.1.
         * The float exchange query also requires integer image atomics. */
        pipe_opengpu_screen_compute_image_float_exchange(native->gpu) &&
        pipe_opengpu_screen_compute_indirect(native->gpu) &&
        pipe_opengpu_screen_compute_gather(native->gpu) &&
        pipe_opengpu_screen_compute_multisample_textures(native->gpu) &&
        screen_has_es31_storage(screen) && screen_has_es31_work_groups(screen) &&
        !pipe_opengpu_screen_compute_limits(native->gpu, &items, &axis) && axis >= 128;
}

static bool screen_has_public_buffer_textures(struct pipe_screen *screen)
{
    return screen_has_es31_runtime(screen) &&
        pipe_opengpu_screen_compute_buffer_images(oscreen(screen)->gpu);
}
#endif

static int screen_get_param(struct pipe_screen *screen, enum pipe_cap param)
{
    (void)screen;
    switch (param) {
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    /* Keep indexed TCS level stores scalar. GLSL vector insertion would
     * overwrite levels owned by other invocations of the same patch. */
    case PIPE_CAP_NIR_COMPACT_ARRAYS:
    case PIPE_CAP_GLSL_TESS_LEVELS_AS_INPUTS:
        return opengpu_screen_joint_frame_limits(screen) != NULL;
    case PIPE_CAP_MAX_VERTEX_ELEMENT_SRC_OFFSET:
        /* Mesa validates glVertexAttribFormat against this separate limit.
         * Native input v2 keeps the relative byte offset in its own word. */
        return opengpu_screen_sample_runtime(screen) || opengpu_screen_joint_frame_limits(screen) ? 2047 : 0;
    case PIPE_CAP_MAX_CONSTANT_BUFFER_SIZE_UINT:
        return opengpu_screen_sample_runtime(screen) ? OPENGPU_UNIFORM_BLOCK_BYTES : 0;
    case PIPE_CAP_MAX_GEOMETRY_OUTPUT_VERTICES:
        return opengpu_screen_joint_frame_limits(screen) ? 256 : 0;
    case PIPE_CAP_MAX_GEOMETRY_TOTAL_OUTPUT_COMPONENTS:
        return opengpu_screen_joint_frame_limits(screen) ? 1024 : 0;
    case PIPE_CAP_MAX_GS_INVOCATIONS:
        return opengpu_screen_joint_frame_limits(screen) ? 32 : 0;
    case PIPE_CAP_MAX_SHADER_PATCH_VARYINGS:
        return opengpu_screen_joint_frame_limits(screen) ? OPENGPU_TESS_PATCH_COMPONENTS / 4 : 0;
    case PIPE_CAP_MAX_STREAM_OUTPUT_BUFFERS:
        return opengpu_screen_vertex_feedback(screen) ? OPENGPU_JOINT_FEEDBACK_BINDINGS : 0;
    case PIPE_CAP_MAX_STREAM_OUTPUT_SEPARATE_COMPONENTS:
        return opengpu_screen_vertex_feedback(screen) ? OPENGPU_TF_SEPARATE_COMPONENTS : 0;
    case PIPE_CAP_MAX_STREAM_OUTPUT_INTERLEAVED_COMPONENTS:
        return opengpu_screen_vertex_feedback(screen) ? OPENGPU_TF_INTERLEAVED_COMPONENTS : 0;
    case PIPE_CAP_DITHERING: {
        const struct opengpu_native_sample_runtime *sample = opengpu_screen_sample_runtime(screen);
        return sample && opengpu_native_sample_ordered_dither(&sample->limits);
    }
    case PIPE_CAP_SAMPLE_SHADING:
    case PIPE_CAP_FORCE_PERSAMPLE_INTERP: {
        const struct opengpu_native_sample_runtime *sample = opengpu_screen_sample_runtime(screen);
        if (!sample || !opengpu_native_sample_center_coverage(&sample->limits))
            return 0;
        return param == PIPE_CAP_SAMPLE_SHADING ? OPENGPU_MESA_SAMPLE_SHADING_WITH_INTERPOLATION : 1;
    }
    case PIPE_CAP_CUBE_MAP_ARRAY:
        return opengpu_screen_fragment_textures(screen) && opengpu_screen_joint_textures(screen);
    case PIPE_CAP_TEXTURE_MULTISAMPLE: {
        const struct opengpu_native_frame_limits *joint = opengpu_screen_joint_frame_limits(screen);
        return opengpu_screen_fragment_textures(screen) &&
            opengpu_screen_joint_textures(screen) && joint && joint->samples >= 2 &&
            oscreen(screen)->sample_frame.samples >= 2 &&
            pipe_opengpu_screen_native_interleaved_multisample(oscreen(screen)->gpu);
    }
    case PIPE_CAP_TEXTURE_SHADOW_MAP:
        return opengpu_screen_fragment_textures(screen) && opengpu_screen_joint_textures(screen) &&
            pipe_opengpu_screen_native_fixed_depth_filtering(oscreen(screen)->gpu);
    case PIPE_CAP_DEVICE_RESET_STATUS_QUERY:
        return pipe_opengpu_screen_reset_status(oscreen(screen)->gpu);
    case PIPE_CAP_MAX_TEXTURE_GATHER_COMPONENTS:
    case PIPE_CAP_MIN_TEXTURE_GATHER_OFFSET:
    case PIPE_CAP_MAX_TEXTURE_GATHER_OFFSET:
        if (!opengpu_screen_fragment_textures(screen) || !opengpu_screen_joint_textures(screen) ||
            !pipe_opengpu_screen_native_texture_gather(oscreen(screen)->gpu))
            return 0;
        if (param == PIPE_CAP_MAX_TEXTURE_GATHER_COMPONENTS)
            return 4;
        return param == PIPE_CAP_MIN_TEXTURE_GATHER_OFFSET ? -8 : 7;
    case PIPE_CAP_FRAMEBUFFER_NO_ATTACHMENT:
        return screen_attachmentless_samples(screen, 1);
    case PIPE_CAP_COPY_BETWEEN_COMPRESSED_AND_PLAIN_FORMATS:
        return opengpu_screen_sample_runtime(screen) &&
            pipe_opengpu_screen_native_compressed_textures(oscreen(screen)->gpu);
    case PIPE_CAP_TEXTURE_BUFFER_OBJECTS:
        return screen_has_public_buffer_textures(screen);
    case PIPE_CAP_MAX_TEXEL_BUFFER_ELEMENTS_UINT:
        return screen_has_public_buffer_textures(screen) ? OPENGPU_TEXTURE_BUFFER_MAX_TEXELS : 0;
    case PIPE_CAP_TEXTURE_BUFFER_OFFSET_ALIGNMENT:
        return screen_has_public_buffer_textures(screen) ? 4 : 0;
    case PIPE_CAP_OCCLUSION_QUERY:
    case PIPE_CAP_CONDITIONAL_RENDER:
        return opengpu_screen_sample_runtime(screen) &&
            pipe_opengpu_screen_native_visibility_query(oscreen(screen)->gpu);
    case PIPE_CAP_TEXTURE_FLOAT_LINEAR:
        return opengpu_screen_fragment_textures(screen) &&
            pipe_opengpu_screen_native_fp32_filtering(oscreen(screen)->gpu);
    case PIPE_CAP_TEXTURE_HALF_FLOAT_LINEAR:
    case PIPE_CAP_FRAGMENT_SHADER_TEXTURE_LOD:
        return opengpu_screen_fragment_textures(screen);
    case PIPE_CAP_INDEP_BLEND_ENABLE:
    case PIPE_CAP_INDEP_BLEND_FUNC:
        return opengpu_screen_sample_runtime(screen) &&
            pipe_opengpu_screen_native_indexed_blend(oscreen(screen)->gpu);
    case PIPE_CAP_BLEND_EQUATION_ADVANCED:
        return opengpu_screen_sample_runtime(screen) && opengpu_screen_joint_advanced_blend(screen);
    case PIPE_CAP_VS_INSTANCEID:
    case PIPE_CAP_VERTEX_ELEMENT_INSTANCE_DIVISOR:
    case PIPE_CAP_MIXED_FRAMEBUFFER_SIZES:
    case PIPE_CAP_MIXED_COLORBUFFER_FORMATS:
    case PIPE_CAP_DRAW_INDIRECT:
        return opengpu_screen_sample_runtime(screen) != NULL;
#endif
    case PIPE_CAP_NPOT_TEXTURES:
    case PIPE_CAP_VERTEX_COLOR_UNCLAMPED:
    case PIPE_CAP_VERTEX_COLOR_CLAMPED:
    case PIPE_CAP_TGSI_TEXCOORD:
    case PIPE_CAP_ACCELERATED:
    case PIPE_CAP_UMA:
    case PIPE_CAP_DMABUF:
    case PIPE_CAP_CLEAR_SCISSORED:
    case PIPE_CAP_BLEND_EQUATION_SEPARATE:
    case PIPE_CAP_POINT_SIZE_FIXED:
        /* Triangles only. A fixed point size keeps gl_PointSize out of the
         * vertex shader, which the vertex core does not consume. */
        return 1;
    case PIPE_CAP_PRIMITIVE_RESTART:
    case PIPE_CAP_PRIMITIVE_RESTART_FIXED_INDEX:
        /* Indexed runs are split before triangle-list expansion. */
        return 1;
    case PIPE_CAP_ESSL_FEATURE_LEVEL:
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        if (screen_has_es31_runtime(screen))
            return 310;
        if (opengpu_screen_vertex_feedback(screen))
            return 300;
#endif
        return 100;
    case PIPE_CAP_SHADER_BUFFER_OFFSET_ALIGNMENT:
        return pipe_opengpu_screen_storage_alignment(oscreen(screen)->gpu);
    case PIPE_CAP_MAX_SHADER_BUFFER_SIZE_UINT:
        return pipe_opengpu_screen_storage_alignment(oscreen(screen)->gpu) ? 0x8000000 : 0;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    case PIPE_CAP_COMPUTE:
        return screen_has_compute_runtime(oscreen(screen)->gpu);
    case PIPE_CAP_MAX_COMBINED_SHADER_OUTPUT_RESOURCES:
        /* Compute and graphics are separate commands. A draw can have
         * four color attachments, four SSBOs and four image uniforms. */
        return 12;
    case PIPE_CAP_MAX_COMBINED_HW_ATOMIC_COUNTERS:
        return pipe_opengpu_screen_compute_counter_source(oscreen(screen)->gpu) ? 8 : 0;
    case PIPE_CAP_MAX_COMBINED_HW_ATOMIC_COUNTER_BUFFERS:
        return pipe_opengpu_screen_compute_counter_source(oscreen(screen)->gpu) ? 1 : 0;
#endif
    case PIPE_CAP_MAX_RENDER_TARGETS:
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        if (opengpu_screen_sample_runtime(screen))
            return oscreen(screen)->sample_frame.colors;
#endif
        /* The legacy render descriptor publishes one colour address. */
        return 1;
    case PIPE_CAP_MAX_VIEWPORTS:
        /* glEnable(GL_SCISSOR_TEST) expands to (1 << MaxViewports) - 1.
         * Zero viewports leaves the enable flag clear, so the rectangle
         * never reaches the rasterizer. */
        return 1;
    case PIPE_CAP_MAX_TEXTURE_2D_SIZE:
        return OPENGPU_MAX_TEXTURE_2D_SIZE;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    case PIPE_CAP_MAX_TEXTURE_ARRAY_LAYERS:
        return opengpu_screen_fragment_textures(screen) ? OPENGPU_GALLIUM_TEXTURE_ARRAY_LAYERS : 0;
#endif
    case PIPE_CAP_MAX_TEXTURE_3D_LEVELS:
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        if (opengpu_screen_fragment_textures(screen))
            return 9;
#endif
        return 1;
    case PIPE_CAP_MAX_TEXTURE_CUBE_LEVELS:
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        if (opengpu_screen_fragment_textures(screen))
            return 12;
#endif
        return 1;
    case PIPE_CAP_GLSL_FEATURE_LEVEL:
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        if (screen_has_es31_runtime(screen))
            return 130;
#endif
        return 120;
    case PIPE_CAP_GLSL_FEATURE_LEVEL_COMPATIBILITY:
        return 120;
    case PIPE_CAP_CONSTANT_BUFFER_OFFSET_ALIGNMENT:
    case PIPE_CAP_MIN_MAP_BUFFER_ALIGNMENT:
        return 64;
    case PIPE_CAP_ENDIANNESS:
        return PIPE_ENDIAN_LITTLE;
    case PIPE_CAP_MAX_VERTEX_BUFFERS:
        return opengpu_vertex_buffer_slots(screen);
    case PIPE_CAP_MAX_VERTEX_ATTRIB_STRIDE:
        /* Native inputs and the staged vertex path retain byte strides. */
        return 2048;
    case PIPE_CAP_SUPPORTED_PRIM_MODES:
    case PIPE_CAP_SUPPORTED_PRIM_MODES_WITH_RESTART: {
        /* Strips and fans are expanded into bounded triangle-list uploads. */
        unsigned modes = (1u << PIPE_PRIM_TRIANGLES) |
                         (1u << PIPE_PRIM_TRIANGLE_STRIP) |
                         (1u << PIPE_PRIM_TRIANGLE_FAN);
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        /* Keep original patch vertices out of Mesa's primitive converter.
         * Joint draws have their own patch assembly and restart policy. */
        if (param == PIPE_CAP_SUPPORTED_PRIM_MODES && opengpu_screen_joint_frame_limits(screen))
            modes |= 1u << PIPE_PRIM_PATCHES;
#endif
        return modes;
    }
    case PIPE_CAP_MAX_VARYINGS: {
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        const struct opengpu_native_sample_runtime *sample = opengpu_screen_sample_runtime(screen);
        if (sample) {
            /* Shared varyings must fit both ends of a linked raster path. */
            const int slots = opengpu_native_sample_varying_slots(sample);
            const int outputs = screen->get_shader_param(screen, PIPE_SHADER_VERTEX, PIPE_SHADER_CAP_MAX_OUTPUTS);
            const int inputs = screen->get_shader_param(screen, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_INPUTS);
            return MAX2(0, MIN2(slots, MIN2(outputs, inputs)));
        }
#endif
        /* GLES 2.0 minimum. The passthrough triangle uses one color varying. */
        return 8;
    }
    case PIPE_CAP_VENDOR_ID:
    case PIPE_CAP_DEVICE_ID:
        return 0;
    case PIPE_CAP_VIDEO_MEMORY:
        return 64;
    case PIPE_CAP_FS_COORD_ORIGIN_UPPER_LEFT:
    case PIPE_CAP_FS_COORD_PIXEL_CENTER_HALF_INTEGER:
        /* Scanout row 0 is NDC y=-1. gl_FragCoord in GLES is lower-left,
         * so NIR flips Y in the fragment program instead of aborting. */
        return 1;
    default:
        return 0;
    }
}

static float screen_get_paramf(struct pipe_screen *screen, enum pipe_capf param)
{
    const struct opengpu_line_width_range *line_width = &oscreen(screen)->line_width;
    switch (param) {
    case PIPE_CAPF_MIN_LINE_WIDTH:
        return opengpu_line_width_as_float(line_width->minimum);
    case PIPE_CAPF_MAX_LINE_WIDTH:
        return opengpu_line_width_as_float(line_width->maximum);
    case PIPE_CAPF_MIN_LINE_WIDTH_AA:
        return line_width->multisample_same ? opengpu_line_width_as_float(line_width->minimum) : 1.0f;
    case PIPE_CAPF_MAX_LINE_WIDTH_AA:
        return line_width->multisample_same ? opengpu_line_width_as_float(line_width->maximum) : 64.0f;
    case PIPE_CAPF_LINE_WIDTH_GRANULARITY:
        return opengpu_line_width_as_float(line_width->granularity);
    case PIPE_CAPF_MIN_POINT_SIZE:
    case PIPE_CAPF_MIN_POINT_SIZE_AA:
    case PIPE_CAPF_MAX_TEXTURE_ANISOTROPY:
        return 1.0f;
    case PIPE_CAPF_MAX_POINT_SIZE:
    case PIPE_CAPF_MAX_POINT_SIZE_AA:
        return 64.0f;
    case PIPE_CAPF_MAX_TEXTURE_LOD_BIAS:
        return 0.0f;
    default:
        return 0.0f;
    }
}

static int screen_get_shader_param(struct pipe_screen *screen,
                                   enum pipe_shader_type shader,
                                   enum pipe_shader_cap param)
{
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    const bool joint = opengpu_screen_joint_frame_limits(screen) != NULL;
    const struct opengpu_native_sample_runtime *sample = opengpu_screen_sample_runtime(screen);
    const bool joint_stage = shader >= PIPE_SHADER_TESS_CTRL && shader <= PIPE_SHADER_GEOMETRY;
    const bool raster_stage = shader == PIPE_SHADER_VERTEX || shader == PIPE_SHADER_FRAGMENT;
    if ((joint && joint_stage) || (raster_stage && (joint || sample))) {
        switch (param) {
        case PIPE_SHADER_CAP_PREFERRED_IR: return PIPE_SHADER_IR_NIR;
        case PIPE_SHADER_CAP_SUPPORTED_IRS: return (1u << PIPE_SHADER_IR_NIR) | (1u << PIPE_SHADER_IR_TGSI);
        case PIPE_SHADER_CAP_MAX_INSTRUCTIONS:
        case PIPE_SHADER_CAP_MAX_ALU_INSTRUCTIONS:
            if (joint_stage)
                return OPENGPU_NATIVE_GEOMETRY_MAX_CODE_WORDS;
            break;
        case PIPE_SHADER_CAP_INTEGERS: return 1;
        case PIPE_SHADER_CAP_MAX_TEMPS: return 5;
        case PIPE_SHADER_CAP_MAX_SHADER_IMAGES: {
            struct pipe_opengpu_screen *gpu = oscreen(screen)->gpu;
            return shader == PIPE_SHADER_FRAGMENT && sample && sample->limits.fragment_buffers &&
                opengpu_has_native_fragment_buffers(pipe_opengpu_screen_fd(gpu)) &&
                opengpu_has_native_fragment_images(pipe_opengpu_screen_fd(gpu)) ? 4 : 0;
        }
        case PIPE_SHADER_CAP_MAX_SHADER_BUFFERS:
        case PIPE_SHADER_CAP_MAX_HW_ATOMIC_COUNTERS:
        case PIPE_SHADER_CAP_MAX_HW_ATOMIC_COUNTER_BUFFERS: {
            /* Mesa reserves SSBO slots for emulated counters if advertised
             * separately. The fragment ABI uses a dedicated counter view. */
            struct pipe_opengpu_screen *gpu = oscreen(screen)->gpu;
            if (shader != PIPE_SHADER_FRAGMENT || !sample || !sample->limits.fragment_buffers ||
                !pipe_opengpu_screen_storage_alignment(gpu) || !pipe_opengpu_screen_compute_counter_source(gpu) ||
                !opengpu_has_native_fragment_buffers(pipe_opengpu_screen_fd(gpu)))
                return 0;
            if (param == PIPE_SHADER_CAP_MAX_SHADER_BUFFERS) return 4;
            return param == PIPE_SHADER_CAP_MAX_HW_ATOMIC_COUNTERS ? 8 : 1;
        }
        case PIPE_SHADER_CAP_MAX_CONST_BUFFERS: return 13;
        case PIPE_SHADER_CAP_MAX_CONST_BUFFER0_SIZE: return 4096;
        case PIPE_SHADER_CAP_INDIRECT_INPUT_ADDR:
            /* Keep per-vertex indexing intact for the checked patch reader. */
            return shader == PIPE_SHADER_TESS_CTRL || shader == PIPE_SHADER_TESS_EVAL;
        case PIPE_SHADER_CAP_INDIRECT_CONST_ADDR: return raster_stage && sample;
        case PIPE_SHADER_CAP_MAX_INPUTS:
        case PIPE_SHADER_CAP_MAX_OUTPUTS:
            if (joint_stage)
                return OPENGPU_NATIVE_GEOMETRY_MAX_COMPONENTS / 4u;
            if (sample && shader == PIPE_SHADER_VERTEX && param == PIPE_SHADER_CAP_MAX_INPUTS)
                return opengpu_vertex_buffer_slots(screen);
            if (sample && ((shader == PIPE_SHADER_VERTEX && param == PIPE_SHADER_CAP_MAX_OUTPUTS) ||
                           (shader == PIPE_SHADER_FRAGMENT && param == PIPE_SHADER_CAP_MAX_INPUTS)))
                return opengpu_native_sample_varying_slots(sample);
            if (sample && shader == PIPE_SHADER_FRAGMENT && param == PIPE_SHADER_CAP_MAX_OUTPUTS)
                return oscreen(screen)->sample_frame.colors;
            break;
        case PIPE_SHADER_CAP_MAX_SAMPLER_VIEWS:
        case PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS:
            if (joint_stage)
                return opengpu_screen_joint_textures(screen) ? OPENGPU_LINKED_TEXTURE_IMAGE_UNITS_PER_STAGE : 0;
            if (shader == PIPE_SHADER_VERTEX ? opengpu_screen_vertex_textures(screen) :
                    opengpu_screen_fragment_textures(screen))
                return OPENGPU_LINKED_TEXTURE_IMAGE_UNITS_PER_STAGE;
            break;
        default: break;
        }
    }
#endif
    if (shader == PIPE_SHADER_COMPUTE) {
        uint32_t items, axis;
        struct pipe_opengpu_screen *gpu = oscreen(screen)->gpu;
        if (pipe_opengpu_screen_compute_limits(gpu, &items, &axis)) return 0;
        bool checked_textures = false;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        checked_textures = pipe_opengpu_screen_compute_checked_textures(gpu);
#endif
        switch (param) {
        case PIPE_SHADER_CAP_PREFERRED_IR:
            return checked_textures ? PIPE_SHADER_IR_NIR : PIPE_SHADER_IR_TGSI;
        case PIPE_SHADER_CAP_SUPPORTED_IRS:
            return (1u << PIPE_SHADER_IR_TGSI) | (checked_textures ? 1u << PIPE_SHADER_IR_NIR : 0u);
        case PIPE_SHADER_CAP_MAX_SAMPLER_VIEWS:
        case PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS:
            return checked_textures ? OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE : 0;
        case PIPE_SHADER_CAP_MAX_INSTRUCTIONS:
        case PIPE_SHADER_CAP_MAX_ALU_INSTRUCTIONS: return 512;
        case PIPE_SHADER_CAP_MAX_SHADER_BUFFERS: return 4;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        case PIPE_SHADER_CAP_MAX_SHADER_IMAGES:
            return pipe_opengpu_screen_compute_image_backings(gpu) ? 4 : 0;
        case PIPE_SHADER_CAP_MAX_HW_ATOMIC_COUNTERS:
            return pipe_opengpu_screen_compute_counter_source(gpu) ? 8 : 0;
        case PIPE_SHADER_CAP_MAX_HW_ATOMIC_COUNTER_BUFFERS:
            return pipe_opengpu_screen_compute_counter_source(gpu) ? 1 : 0;
#endif
        case PIPE_SHADER_CAP_MAX_CONST_BUFFERS:
            return pipe_opengpu_screen_compute_uniforms(gpu) ? 13 : 0;
        case PIPE_SHADER_CAP_MAX_CONST_BUFFER0_SIZE:
            return pipe_opengpu_screen_compute_uniforms(gpu) ? 4096 : 0;
        case PIPE_SHADER_CAP_INDIRECT_CONST_ADDR:
            return pipe_opengpu_screen_compute_uniforms(gpu);
        case PIPE_SHADER_CAP_MAX_TEMPS: return 5; /* twenty native component registers */
        case PIPE_SHADER_CAP_INTEGERS: return 1;
        default: return 0;
        }
    }
    if (shader != PIPE_SHADER_VERTEX && shader != PIPE_SHADER_FRAGMENT)
        return 0;
    switch (param) {
    case PIPE_SHADER_CAP_MAX_INSTRUCTIONS:
    case PIPE_SHADER_CAP_MAX_ALU_INSTRUCTIONS:
        return 256;
    case PIPE_SHADER_CAP_MAX_TEX_INSTRUCTIONS:
    case PIPE_SHADER_CAP_MAX_TEX_INDIRECTIONS:
        return 0;
    case PIPE_SHADER_CAP_MAX_CONTROL_FLOW_DEPTH:
        /* One uniform forward if/else. The validator allows four
         * unreconverged forward branches and rejects a backward edge. */
        return shader == PIPE_SHADER_FRAGMENT ? 1 : 0;
    case PIPE_SHADER_CAP_MAX_INPUTS:
        return shader == PIPE_SHADER_VERTEX ? 8 : 4;
    case PIPE_SHADER_CAP_MAX_OUTPUTS:
        return shader == PIPE_SHADER_VERTEX ? 4 : 1;
    case PIPE_SHADER_CAP_MAX_CONST_BUFFER0_SIZE:
        return 256;
    case PIPE_SHADER_CAP_MAX_CONST_BUFFERS:
        return 1;
    case PIPE_SHADER_CAP_MAX_TEMPS:
        return 8;
    case PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS:
    case PIPE_SHADER_CAP_MAX_SAMPLER_VIEWS:
        /* GLES 2.0 requires a non-zero count to create a context. A TEX
         * opcode still fails the draw; this slice only copies color. */
        return 8;
    case PIPE_SHADER_CAP_PREFERRED_IR:
        return PIPE_SHADER_IR_TGSI;
    case PIPE_SHADER_CAP_SUPPORTED_IRS:
        return 1u << PIPE_SHADER_IR_TGSI;
    case PIPE_SHADER_CAP_CONT_SUPPORTED:
    case PIPE_SHADER_CAP_INDIRECT_INPUT_ADDR:
    case PIPE_SHADER_CAP_INDIRECT_OUTPUT_ADDR:
    case PIPE_SHADER_CAP_INDIRECT_TEMP_ADDR:
    case PIPE_SHADER_CAP_INDIRECT_CONST_ADDR:
    case PIPE_SHADER_CAP_SUBROUTINES:
    case PIPE_SHADER_CAP_INTEGERS:
    case PIPE_SHADER_CAP_FP16:
        return 0;
    default:
        return 0;
    }
}

static int screen_get_compute_param(struct pipe_screen *screen,
    enum pipe_shader_ir ir, enum pipe_compute_cap param, void *result)
{
    struct pipe_opengpu_screen *gpu = oscreen(screen)->gpu;
    uint32_t items, axis;
    uint64_t values[3];
    unsigned n = 1;
    bool supported_ir = ir == PIPE_SHADER_IR_TGSI;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    supported_ir |= ir == PIPE_SHADER_IR_NIR && pipe_opengpu_screen_compute_checked_textures(gpu);
#endif
    if (!supported_ir || pipe_opengpu_screen_compute_limits(gpu, &items, &axis)) return 0;
    switch (param) {
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    case PIPE_COMPUTE_CAP_IMAGES_SUPPORTED: {
        const uint32_t images = pipe_opengpu_screen_compute_image_backings(gpu) &&
            opengpu_has_image_dimensions(pipe_opengpu_screen_fd(gpu));
        if (result) memcpy(result, &images, sizeof(images));
        return sizeof(images);
    }
#endif
    case PIPE_COMPUTE_CAP_GRID_DIMENSION: values[0] = 3; break;
    case PIPE_COMPUTE_CAP_MAX_GRID_SIZE:
        values[0] = values[1] = values[2] = UINT32_MAX; n = 3; break;
    case PIPE_COMPUTE_CAP_MAX_BLOCK_SIZE:
        values[0] = values[1] = values[2] = axis; n = 3; break;
    case PIPE_COMPUTE_CAP_MAX_THREADS_PER_BLOCK: values[0] = items; break;
    case PIPE_COMPUTE_CAP_MAX_LOCAL_SIZE: {
        uint32_t base, bytes, lanes;
        if (pipe_opengpu_screen_compute_shared_limits(gpu, &base, &bytes, &lanes))
            return 0;
        values[0] = bytes;
        break;
    }
    /* No physical CU count is inferred from the graphics configuration. */
    default: return 0;
    }
    if (result) memcpy(result, values, n * sizeof(values[0]));
    return (int)(n * sizeof(values[0]));
}

static bool format_ok(enum pipe_format format, unsigned bindings)
{
    bool color = opengpu_format(format) >= 0;
    bool depth = format == PIPE_FORMAT_Z24_UNORM_S8_UINT ||
                 format == PIPE_FORMAT_Z24X8_UNORM;
    bool vertex = opengpu_vertex_format_supported(format);

    if ((bindings & PIPE_BIND_DEPTH_STENCIL) && !depth)
        return false;
    if (bindings & (PIPE_BIND_RENDER_TARGET | PIPE_BIND_SCANOUT |
                    PIPE_BIND_DISPLAY_TARGET | PIPE_BIND_SAMPLER_VIEW)) {
        if (!color)
            return false;
    }
    if ((bindings & PIPE_BIND_VERTEX_BUFFER) && !vertex)
        return false;
    return color || depth || vertex;
}

static bool screen_is_format_supported(struct pipe_screen *screen,
                                       enum pipe_format format,
                                       enum pipe_texture_target target,
                                       unsigned sample_count,
                                       unsigned storage_sample_count,
                                       unsigned bindings)
{
    (void)screen;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (format == PIPE_FORMAT_NONE)
        return target == PIPE_TEXTURE_2D && bindings == PIPE_BIND_RENDER_TARGET &&
            sample_count == storage_sample_count && screen_attachmentless_samples(screen, sample_count);
    if (format == PIPE_FORMAT_R32G32B32A32_FLOAT && (bindings & PIPE_BIND_BLENDABLE)) {
        /* Mesa uses this extra query bit to decide whether to expose EXT_float_blend. */
        if (!opengpu_screen_sample_runtime(screen) ||
            !pipe_opengpu_screen_native_indexed_blend(oscreen(screen)->gpu))
            return false;
        bindings &= ~PIPE_BIND_BLENDABLE;
    }
    if (format == PIPE_FORMAT_X24S8_UINT)
        return opengpu_gallium_sampled_mip_format(format, target, sample_count,
                storage_sample_count, bindings) &&
            opengpu_screen_joint_textures(screen) &&
            pipe_opengpu_screen_native_packed_stencil(oscreen(screen)->gpu);
    if (format == PIPE_FORMAT_S8_UINT && (bindings & PIPE_BIND_DEPTH_STENCIL) &&
        !(bindings & PIPE_BIND_SAMPLER_VIEW)) {
        const unsigned samples = sample_count ? sample_count : 1;
        const unsigned storage = storage_sample_count ? storage_sample_count : 1;
        return target == PIPE_TEXTURE_2D && !(bindings & ~(PIPE_BIND_DEPTH_STENCIL | PIPE_BIND_LINEAR)) &&
            opengpu_screen_sample_runtime(screen) && samples == storage && (samples == 1 || samples == 2 || samples == 4) &&
            samples <= oscreen(screen)->sample_frame.samples;
    }
    const bool joint_textures = opengpu_screen_joint_textures(screen);
    const bool compute_sampler = (bindings & PIPE_BIND_SAMPLER_VIEW) &&
        !(bindings & ~(PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR)) &&
        (target == PIPE_TEXTURE_2D || target == PIPE_TEXTURE_2D_ARRAY ||
         target == PIPE_TEXTURE_CUBE || target == PIPE_TEXTURE_CUBE_ARRAY) &&
        pipe_opengpu_screen_compute_gather(oscreen(screen)->gpu);
    if (target == PIPE_TEXTURE_CUBE_ARRAY && !joint_textures && !compute_sampler)
        return false;
    const bool fp32_depth = opengpu_fp32_depth_format(format);
    if (fp32_depth && (!opengpu_screen_fragment_textures(screen) ||
        !pipe_opengpu_screen_native_fp32_filtering(oscreen(screen)->gpu)))
        return false;
    if (sample_count <= 1 && storage_sample_count <= 1 && (bindings & PIPE_BIND_DEPTH_STENCIL) &&
        (format == PIPE_FORMAT_Z16_UNORM ||
         fp32_depth ||
         (opengpu_gallium_depth_texture_format(format) >= 0 &&
          (target == PIPE_TEXTURE_1D || opengpu_gallium_layer_attachment_target(target) ||
           (target == PIPE_TEXTURE_2D && (bindings & PIPE_BIND_SAMPLER_VIEW))))))
        return opengpu_screen_fragment_textures(screen) &&
            opengpu_gallium_depth_texture_attachment_format(format, target, sample_count,
                storage_sample_count, bindings);
    if (opengpu_gallium_color_texture_attachment_format(format, target, sample_count,
            storage_sample_count, bindings) && opengpu_screen_fragment_textures(screen))
        return true;
    if (sample_count > 1 &&
        opengpu_gallium_sampled_multisample_format(format, target, sample_count, storage_sample_count, bindings))
        return pipe_opengpu_screen_compute_multisample_textures(oscreen(screen)->gpu) ||
            (joint_textures && sample_count <= opengpu_screen_joint_frame_limits(screen)->samples);
    if ((compute_sampler || joint_textures || (opengpu_gallium_fragment_mip_format(format, target) &&
            opengpu_screen_fragment_textures(screen))) &&
        opengpu_gallium_sampled_mip_format(format, target, sample_count, storage_sample_count, bindings))
        return opengpu_gallium_compressed_sampler_format(format) < 0 ||
            pipe_opengpu_screen_native_compressed_textures(oscreen(screen)->gpu);
    const struct opengpu_native_frame_limits *limits = native_attachment_limits(screen, format, sample_count, bindings);
    if (limits) {
        const unsigned binding = opengpu_native_depth_format(format) >= 0 ? PIPE_BIND_DEPTH_STENCIL : PIPE_BIND_RENDER_TARGET;
        unsigned samples = sample_count ? sample_count : 1;
        unsigned storage = storage_sample_count ? storage_sample_count : 1;
        if (!(bindings & binding) || (samples != 1 && samples != 2 && samples != 4) ||
            samples != storage || samples > limits->samples)
            return false;
        if (samples > 1 && (bindings & PIPE_BIND_SAMPLER_VIEW))
            return (target == PIPE_TEXTURE_2D || target == PIPE_TEXTURE_2D_ARRAY) &&
                !(bindings & ~(binding | PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR)) &&
                opengpu_screen_fragment_textures(screen) &&
                pipe_opengpu_screen_native_interleaved_multisample(oscreen(screen)->gpu) &&
                opengpu_gallium_mip_sampler_format(format) >= 0;
        return target == PIPE_TEXTURE_2D && !(bindings & ~(binding | PIPE_BIND_LINEAR));
    }
#endif
    if (sample_count > 1 || storage_sample_count > 1)
        return false;
    if (target != PIPE_BUFFER && (bindings & PIPE_BIND_SHADER_IMAGE)) {
        return (target == PIPE_TEXTURE_2D || target == PIPE_TEXTURE_2D_ARRAY ||
                target == PIPE_TEXTURE_CUBE || target == PIPE_TEXTURE_3D) &&
            !(bindings & ~PIPE_BIND_SHADER_IMAGE) && opengpu_buffer_image_format(format) >= 0 &&
            pipe_opengpu_screen_compute_image_backings(oscreen(screen)->gpu);
    }
    if (target == PIPE_BUFFER && (bindings & (PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_SHADER_IMAGE))) {
        struct pipe_opengpu_screen *gpu=oscreen(screen)->gpu;
        if (bindings & PIPE_BIND_SAMPLER_VIEW) {
            bool buffer_textures = pipe_opengpu_screen_compute_buffer_textures(gpu);
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
            buffer_textures |= opengpu_screen_joint_textures(screen);
#endif
            int native = opengpu_buffer_sampler_format(format);
            if (!buffer_textures || native < 0 || !opengpu_texture_buffer_format_bytes((unsigned)native))
                return false;
        }
        if ((bindings & PIPE_BIND_SHADER_IMAGE) &&
            (!pipe_opengpu_screen_compute_buffer_images(gpu) ||
             opengpu_buffer_image_format(format)<0)) return false;
        /* These are untyped buffer allocations, not render/depth images.
         * Feature-level and texture-buffer API capability queries stay off. */
        return !(bindings & ~(PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_SHADER_IMAGE |
            PIPE_BIND_SHADER_BUFFER | PIPE_BIND_CONSTANT_BUFFER));
    }
    if (target != PIPE_BUFFER && target != PIPE_TEXTURE_2D &&
        target != PIPE_TEXTURE_RECT)
        return false;
    if (target == PIPE_TEXTURE_RECT && (bindings & PIPE_BIND_SAMPLER_VIEW))
        return false;
    return format_ok(format, bindings);
}

static uint32_t align_cacheline(uint32_t bytes)
{
    return (bytes + 63u) & ~63u;
}

/* The Gallium image path only owns a single 2D, single-sample level. Check
 * the full logical extent before rounding or passing it to any GEM allocator. */
static bool image_shape_supported(const struct pipe_resource *templ)
{
    uint64_t pixels;

    if (!templ->width0 || !templ->height0 || templ->depth0 != 1 ||
        templ->array_size != 1 || templ->last_level || templ->nr_samples > 1 ||
        templ->nr_storage_samples > 1)
        return false;
    pixels = (uint64_t)templ->width0 * templ->height0;
    return pixels <= (UINT32_MAX - 63u) / 4u;
}

static void resource_destroy(struct pipe_screen *screen,
                             struct pipe_resource *presource)
{
    struct opengpu_resource *res = opengpu_resource(presource);

    if (res->gpu)
        pipe_opengpu_resource_destroy(opengpu_screen_gpu(screen), res->gpu);
    FREE(res);
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static bool native_attachment_layout(struct pipe_screen *screen, const struct pipe_resource *templ,
    const struct opengpu_native_frame_limits *limits, unsigned format, struct opengpu_image_layout *image)
{
    if (!screen_is_format_supported(screen, templ->format, templ->target,
            templ->nr_samples, templ->nr_storage_samples, templ->bind) ||
        !templ->width0 || templ->width0 > limits->width ||
        !templ->height0 || templ->height0 > limits->height ||
        templ->last_level || templ->depth0 != 1 || !templ->array_size ||
        (templ->target == PIPE_TEXTURE_2D_ARRAY ? templ->array_size > OPENGPU_GALLIUM_TEXTURE_ARRAY_LAYERS :
            templ->array_size != 1))
        return false;
    unsigned samples = templ->nr_samples ? templ->nr_samples : 1;
    unsigned pixel_bytes = util_format_get_blocksize(templ->format) * samples;
    unsigned pitch = align_cacheline(templ->width0 * pixel_bytes);
    const bool sampled = samples > 1 && (templ->bind & PIPE_BIND_SAMPLER_VIEW);
    const uint64_t layer_bytes = (uint64_t)pitch * templ->height0;
    const uint64_t bytes = layer_bytes * templ->array_size;
    if (bytes > (sampled ? 128u * 1024u * 1024u : UINT32_MAX))
        return false;
    *image = (struct opengpu_image_layout){
        .bytes = bytes, .format = sampled ? (unsigned)opengpu_gallium_mip_sampler_format(templ->format) : format,
        .target = sampled ? opengpu_gallium_multisample_target(templ->target) : OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D,
        .block_bytes = pixel_bytes, .levels = 1,
        .level = {{.width = templ->width0, .height = templ->height0, .depth = 1,
                   .layers = templ->array_size, .planes = templ->array_size, .row_pitch = pitch, .plane_pitch = layer_bytes}},
    };
    return true;
}
#endif

static struct pipe_resource *resource_create(struct pipe_screen *screen,
                                             const struct pipe_resource *templ)
{
    struct opengpu_resource *res;
    uint32_t bytes;
    struct opengpu_image_layout image = {0};
    bool joint_color = false, joint_depth = false;

    if (!templ)
        return NULL;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    /* Mesa pixel pack/unpack buffers carry both RENDER_TARGET and SAMPLER_VIEW
     * on an R8_UNORM byte allocation. They have no framebuffer layout. */
    const struct opengpu_native_frame_limits *limits = templ->target == PIPE_BUFFER ? NULL :
        native_attachment_limits(screen, templ->format, templ->nr_samples, templ->bind);
    /* Existing single-level 2D RGBA8 views use the packed row pitch. A
     * mip chain needs independent offsets and pitches for every level. */
    const bool packed_rgba8 = templ->target == PIPE_TEXTURE_2D &&
        templ->format == PIPE_FORMAT_R8G8B8A8_UNORM && !templ->last_level;
    const bool color_mips = !packed_rgba8 && opengpu_gallium_color_texture_attachment_format(templ->format, templ->target,
        templ->nr_samples, templ->nr_storage_samples, templ->bind) && opengpu_screen_fragment_textures(screen);
    const bool depth_mips = (templ->format == PIPE_FORMAT_Z16_UNORM || opengpu_fp32_depth_format(templ->format) ||
        templ->target == PIPE_TEXTURE_1D || opengpu_gallium_layer_attachment_target(templ->target) ||
        templ->last_level || (templ->bind & PIPE_BIND_SAMPLER_VIEW)) &&
        opengpu_gallium_depth_texture_attachment_format(templ->format, templ->target,
            templ->nr_samples, templ->nr_storage_samples, templ->bind) &&
        opengpu_screen_fragment_textures(screen);
    if (limits && !color_mips) {
        const int depth_format = opengpu_native_depth_format(templ->format);
        int format = depth_format >= 0 ? depth_format : opengpu_native_color_format(templ->format);
        if (format < 0)
            format = joint_render_target_format(templ->format);
        if (!native_attachment_layout(screen, templ, limits, format, &image))
            return NULL;
        joint_depth = depth_format >= 0;
        joint_color = !joint_depth;
        bytes = image.bytes;
    } else if (templ->nr_samples > 1 && (templ->bind & PIPE_BIND_SAMPLER_VIEW)) {
        if (!screen_is_format_supported(screen, templ->format, templ->target,
                templ->nr_samples, templ->nr_storage_samples, templ->bind) ||
            !opengpu_gallium_sampled_multisample_layout(templ, &image))
            return NULL;
        bytes = image.bytes;
    } else if ((!packed_rgba8 && opengpu_gallium_sampled_mip_format(templ->format, templ->target,
                   templ->nr_samples, templ->nr_storage_samples, templ->bind)) ||
               depth_mips || color_mips) {
        if (!screen_is_format_supported(screen, templ->format, templ->target,
                templ->nr_samples, templ->nr_storage_samples, templ->bind) ||
            !opengpu_gallium_sampled_mip_layout(templ, &image))
            return NULL;
        joint_color = color_mips;
        joint_depth = !!(templ->bind & PIPE_BIND_DEPTH_STENCIL);
        bytes = image.bytes;
    } else
#endif
    if (templ->target != PIPE_BUFFER && (templ->bind & PIPE_BIND_SHADER_IMAGE)) {
        if (!screen_is_format_supported(screen, templ->format, templ->target,
                templ->nr_samples, templ->nr_storage_samples, templ->bind) ||
            !opengpu_gallium_image_layout(templ, &image)) return NULL;
        bytes = image.bytes;
    } else if (templ->target == PIPE_BUFFER) {
        if (!templ->width0 || templ->width0 > 0x7fffffffu ||
            templ->height0 != 1 || templ->depth0 != 1 ||
            templ->array_size != 1 || templ->last_level ||
            templ->nr_samples > 1 || templ->nr_storage_samples > 1)
            return NULL;
        bytes = align_cacheline((uint32_t)templ->width0);
    } else if (templ->target == PIPE_TEXTURE_2D ||
               templ->target == PIPE_TEXTURE_RECT) {
        if (!image_shape_supported(templ) ||
            !screen_is_format_supported(screen, templ->format, templ->target,
                templ->nr_samples, templ->nr_storage_samples, templ->bind))
            return NULL;
        if (opengpu_format(templ->format) < 0 &&
            templ->format != PIPE_FORMAT_Z24_UNORM_S8_UINT &&
            templ->format != PIPE_FORMAT_Z24X8_UNORM &&
            templ->format != PIPE_FORMAT_S8_UINT)
            return NULL;
        bytes = align_cacheline((uint32_t)templ->width0 * (uint32_t)templ->height0 * 4u);
    } else {
        return NULL;
    }

    res = CALLOC_STRUCT(opengpu_resource);
    if (!res)
        return NULL;
    res->base = *templ;
    res->base.screen = screen;
    res->base.reference.count = 1;
    res->image = image;
    res->joint_color = joint_color;
    res->joint_depth = joint_depth;
    if (image.levels || templ->target == PIPE_BUFFER) {
        res->gpu = pipe_opengpu_resource_create(opengpu_screen_gpu(screen), bytes);
    } else if (templ->format == PIPE_FORMAT_Z24_UNORM_S8_UINT ||
               templ->format == PIPE_FORMAT_Z24X8_UNORM ||
               templ->format == PIPE_FORMAT_S8_UINT) {
        /* Depth/stencil storage stays addressable through a linear logical
         * view; stencil-only S8 attachments use the separate frame slot. */
        res->gpu = pipe_opengpu_resource_create_linear(
            opengpu_screen_gpu(screen), (uint32_t)templ->width0,
            (uint32_t)templ->height0);
    } else if (!(templ->bind & PIPE_BIND_SAMPLER_VIEW) ||
               (templ->bind & (PIPE_BIND_SCANOUT | PIPE_BIND_DISPLAY_TARGET |
                              PIPE_BIND_SHARED))) {
        res->gpu = pipe_opengpu_resource_create_2d(
            opengpu_screen_gpu(screen), (uint32_t)templ->width0,
            (uint32_t)templ->height0);
    } else if (templ->last_level == 0) {
        /* Renderable GL textures still need the packed sampler layout.
         * Offscreen draws use the context's physical render target and copy
         * their logical rows back. Shared/scanout images retain their pitch. */
        res->gpu = pipe_opengpu_resource_create_linear(
            opengpu_screen_gpu(screen), (uint32_t)templ->width0,
            (uint32_t)templ->height0);
    }
    if (!res->gpu) {
        FREE(res);
        return NULL;
    }
    if (!image.levels && opengpu_format(templ->format) >= 0 &&
        pipe_opengpu_resource_set_format(opengpu_screen_gpu(screen), res->gpu,
                                          opengpu_format(templ->format))) {
        resource_destroy(screen, &res->base);
        return NULL;
    }
    return &res->base;
}

static bool resource_get_handle(struct pipe_screen *screen,
                               struct pipe_context *context,
                               struct pipe_resource *tex,
                               struct winsys_handle *whandle, unsigned usage)
{
    struct opengpu_resource *res = opengpu_resource(tex);
    uint32_t gem;
    uint32_t pitch;

    (void)screen;
    (void)context;
    (void)usage;
    if (!res || !res->gpu || res->image.levels || !whandle || whandle->plane)
        return false;
    if (whandle->type != WINSYS_HANDLE_TYPE_KMS &&
        whandle->type != WINSYS_HANDLE_TYPE_FD)
        return false;
    gem = pipe_opengpu_resource_handle(res->gpu);
    pitch = pipe_opengpu_resource_pitch(res->gpu);
    if (!pitch && tex->target != PIPE_BUFFER)
        pitch = (uint32_t)tex->width0 * 4u;
    if (whandle->type == WINSYS_HANDLE_TYPE_FD) {
        int fd = pipe_opengpu_resource_export_fd(opengpu_screen_gpu(screen), res->gpu);
        if (fd < 0)
            return false;
        whandle->handle = fd;
    } else {
        whandle->handle = gem;
    }
    whandle->stride = pitch;
    whandle->offset = 0;
    whandle->modifier = 0;
    whandle->format = tex->format;
    return gem != 0;
}

static struct pipe_resource *resource_from_handle(
    struct pipe_screen *screen, const struct pipe_resource *templ,
    struct winsys_handle *whandle, unsigned usage)
{
    struct opengpu_screen *og = oscreen(screen);
    struct opengpu_resource *res;

    (void)usage;
    if (!og || !templ || !whandle || templ->target != PIPE_TEXTURE_2D ||
        (templ->bind & PIPE_BIND_SHADER_IMAGE) ||
        !image_shape_supported(templ) ||
        !screen_is_format_supported(screen, templ->format, templ->target,
            templ->nr_samples, templ->nr_storage_samples, templ->bind) ||
        whandle->plane || whandle->offset ||
        (whandle->modifier != 0 && whandle->modifier != UINT64_C(0x00ffffffffffffff)) ||
        opengpu_format(templ->format) < 0)
        return NULL;
    if (whandle->type != WINSYS_HANDLE_TYPE_FD)
        return NULL;
    res = CALLOC_STRUCT(opengpu_resource);
    if (!res)
        return NULL;
    res->base = *templ;
    res->base.screen = screen;
    res->base.reference.count = 1;
    res->gpu = pipe_opengpu_resource_from_handle(
        og->gpu, templ->width0, templ->height0,
        whandle->stride ? whandle->stride : templ->width0 * 4u,
        whandle->handle, whandle->type == WINSYS_HANDLE_TYPE_FD);
    if (!res->gpu) {
        FREE(res);
        return NULL;
    }
    if (opengpu_format(templ->format) >= 0 &&
        pipe_opengpu_resource_set_format(opengpu_screen_gpu(screen), res->gpu,
                                          opengpu_format(templ->format))) {
        resource_destroy(screen, &res->base);
        return NULL;
    }
    return &res->base;
}

static bool resource_get_param(struct pipe_screen *screen,
                               struct pipe_context *context,
                               struct pipe_resource *tex, unsigned plane,
                               unsigned layer, unsigned level,
                               enum pipe_resource_param param,
                               unsigned handle_usage, uint64_t *value)
{
    struct opengpu_resource *res = opengpu_resource(tex);
    uint32_t pitch;

    if (!res || !res->gpu || plane || !value)
        return false;
    if (res->image.levels) {
        if (level >= res->image.levels || layer >= res->image.level[level].planes) return false;
        if (param == PIPE_RESOURCE_PARAM_STRIDE) { *value = res->image.level[level].row_pitch; return true; }
        if (param == PIPE_RESOURCE_PARAM_OFFSET) {
            *value = res->image.level[level].offset + (uint64_t)layer * res->image.level[level].plane_pitch;
            return true;
        }
    } else if (layer || level) return false;
    pitch = pipe_opengpu_resource_pitch(res->gpu);
    if (!pitch && tex->target != PIPE_BUFFER)
        pitch = (uint32_t)tex->width0 * 4u;
    switch (param) {
    case PIPE_RESOURCE_PARAM_NPLANES:
        *value = 1;
        return true;
    case PIPE_RESOURCE_PARAM_STRIDE:
        *value = pitch;
        return true;
    case PIPE_RESOURCE_PARAM_OFFSET:
        *value = 0;
        return true;
    case PIPE_RESOURCE_PARAM_MODIFIER:
        *value = 0;
        return true;
    case PIPE_RESOURCE_PARAM_HANDLE_TYPE_KMS:
    case PIPE_RESOURCE_PARAM_HANDLE_TYPE_FD: {
        struct winsys_handle handle = {
            .type = param == PIPE_RESOURCE_PARAM_HANDLE_TYPE_KMS ? WINSYS_HANDLE_TYPE_KMS : WINSYS_HANDLE_TYPE_FD,
        };
        if (!resource_get_handle(screen, context, tex, &handle, handle_usage))
            return false;
        *value = handle.handle;
        return true;
    }
    default:
        return false;
    }
}

static void flush_frontbuffer(struct pipe_screen *screen,
                              struct pipe_context *ctx,
                              struct pipe_resource *resource,
                              unsigned level, unsigned layer,
                              void *winsys_drawable_handle,
                              struct pipe_box *subbox)
{
    struct opengpu_resource *res = opengpu_resource(resource);

    (void)ctx;
    (void)level;
    (void)layer;
    (void)winsys_drawable_handle;
    (void)subbox;
    if (!res || !res->gpu)
        return;
    if (pipe_opengpu_present(opengpu_screen_gpu(screen), res->gpu))
        fprintf(stderr, "opengpu: present failed\n");
}

static void fence_reference(struct pipe_screen *screen,
                            struct pipe_fence_handle **ptr,
                            struct pipe_fence_handle *fence)
{
    (void)screen;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (!ptr || *ptr == fence)
        return;
    struct pipe_fence_handle *old = *ptr;
    if (pipe_reference(old ? &old->reference : NULL, fence ? &fence->reference : NULL)) {
        int saved = errno;
        opengpu_sync_destroy(old->fd, old->syncobj);
        FREE(old);
        errno = saved;
    }
    *ptr = fence;
#else
    /* OpenGPU waits for completion before every submit returns.  There is no
     * asynchronous handle to retain; NULL is the Gallium representation of an
     * already-signalled flush for this synchronous backend. */
    (void)fence;
    if (ptr)
        *ptr = NULL;
#endif
}

static bool fence_finish(struct pipe_screen *screen, struct pipe_context *ctx,
                         struct pipe_fence_handle *fence, uint64_t timeout)
{
    (void)screen;
    (void)ctx;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (fence) {
        uint64_t milliseconds = timeout / 1000000 + (timeout % 1000000 != 0);
        const uint64_t maximum = INT64_MAX / 2000000;
        return !opengpu_sync_wait(fence->fd, fence->syncobj, MIN2(milliseconds, maximum));
    }
#else
    (void)fence;
    (void)timeout;
#endif
    return true;
}

struct pipe_screen *opengpu_drm_screen_create(
    int fd, const struct pipe_screen_config *config)
{
    struct opengpu_screen *screen;

    (void)config;
    screen = CALLOC_STRUCT(opengpu_screen);
    if (!screen)
        return NULL;
    screen->gpu = pipe_opengpu_screen_create_fd(fd);
    if (!screen->gpu) {
        fprintf(stderr, "opengpu: screen init failed: %s\n", strerror(errno));
        FREE(screen);
        return NULL;
    }
    if (!(pipe_opengpu_screen_capabilities(screen->gpu) & OPENGPU_CAP_NATIVE_PIXEL_FORMATS)) {
        fprintf(stderr, "opengpu: native pixel format support required\n");
        pipe_opengpu_screen_destroy(screen->gpu);
        FREE(screen);
        return NULL;
    }
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (pipe_opengpu_screen_joint_geometry(screen->gpu)) {
        int saved = errno;
        struct opengpu_native_joint_geometry_runtime runtime;
        if (!opengpu_native_joint_geometry_runtime_query(pipe_opengpu_screen_fd(screen->gpu), &runtime)) {
            opengpu_native_frame_limits_gnc5(&runtime.frame, &screen->joint_frame);
            screen->joint_feedback = runtime.transform_feedback;
            screen->joint_textures = runtime.checked_textures;
            screen->joint_advanced_blend = runtime.advanced_blend;
        }
        errno = saved;
    }
    int sample_errno = errno;
    if (!opengpu_native_sample_runtime_query(pipe_opengpu_screen_fd(screen->gpu), &screen->sample_runtime))
        opengpu_native_frame_limits_gnc5(&screen->sample_runtime.limits.frame, &screen->sample_frame);
    errno = sample_errno;
#endif
    screen->line_width = (struct opengpu_line_width_range){.minimum = 1, .maximum = 64, .multisample_same = true};
    int saved = errno;
    opengpu_native_raster_line_width(pipe_opengpu_screen_fd(screen->gpu), &screen->line_width);
    errno = saved;
    screen->base.destroy = screen_destroy;
    screen->base.get_name = screen_get_name;
    screen->base.get_vendor = screen_get_vendor;
    screen->base.get_device_vendor = screen_get_vendor;
    screen->base.get_param = screen_get_param;
    screen->base.get_paramf = screen_get_paramf;
    screen->base.get_shader_param = screen_get_shader_param;
    screen->base.get_compute_param = screen_get_compute_param;
    screen->base.is_format_supported = screen_is_format_supported;
    screen->base.context_create = opengpu_pipe_context_create;
    screen->base.resource_create = resource_create;
    screen->base.resource_from_handle = resource_from_handle;
    screen->base.resource_destroy = resource_destroy;
    screen->base.resource_get_handle = resource_get_handle;
    screen->base.resource_get_param = resource_get_param;
    screen->base.flush_frontbuffer = flush_frontbuffer;
    screen->base.fence_reference = fence_reference;
    screen->base.fence_finish = fence_finish;
    return &screen->base;
}
