/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_JOINT_BUILD_SOURCE_H
#define OPENGPU_NATIVE_JOINT_BUILD_SOURCE_H
#include "opengpu_native_joint.h"
#include "opengpu_native_frame_internal.h"

struct pipe_screen;

/* Original Gallium object and exact window, retained independently of caller
 * bindings. Handles are derived from this object, never imported from a file. */
struct opengpu_native_joint_view {struct pipe_resource *resource;uint64_t offset,bytes;};
struct opengpu_native_joint_binding {struct opengpu_native_joint_view view;unsigned stride,divisor;};
struct opengpu_native_joint_raster {
    bool valid, front_ccw, scissor, polygon_offset;
    unsigned cull, width, height;
    int32_t x, y;
    unsigned min_x, min_y, max_x, max_y;
    float line_width, point_size, near_depth, far_depth;
    float polygon_offset_factor, polygon_offset_units;
};
struct opengpu_native_joint_catalog_draw {
    unsigned state_handle,token,count,instances,first_vertex,base_instance;
    unsigned indexed,index_format,first_index;int32_t base_vertex;
    struct opengpu_native_draw_attribute attributes[16];
    struct opengpu_native_joint_binding bindings[16];
    struct opengpu_native_joint_view indices,scratch;
    unsigned primitive_restart;
    struct opengpu_native_joint_raster raster;
};
struct opengpu_native_joint_invocation {
    uint64_t invocation_id;unsigned draw_index,patch_vertices;
};
struct opengpu_native_joint_range_request {
    unsigned sequence_index,invocation_index,draw_index,range_ordinal;
    unsigned flags,task_id_base,patch_count;
    unsigned first_ordinal,patches_per_instance,first_instance,instances;
};
struct opengpu_native_joint_range {
    unsigned sequence_index,invocation_index,original_draw_index,range_ordinal;
    unsigned flags,task_id_base,patch_count,reserved;
    unsigned slice_version,first_ordinal,patches_per_instance,first_instance,instances;
    struct opengpu_native_tess_patch_layout layout;
    struct opengpu_native_joint_component components[64];
};
struct opengpu_native_joint_image {struct opengpu_native_joint_view view;unsigned row_pitch,store;};
struct opengpu_native_joint_attachment {
    unsigned format,load_op,channel_mask,clear[4];
    struct opengpu_native_joint_image image,resolve;
};
struct opengpu_native_joint_depth_test {
    bool enabled, write;
    unsigned function;
};
struct opengpu_native_joint_frame {
    unsigned width,height,samples,color_mask,tile_log2,spill_count;
    struct opengpu_native_joint_depth_test depth_test;
    struct opengpu_native_joint_attachment attachments[6];
    struct opengpu_native_joint_view primitives,directory,pool[9],scratch[4];
};
struct opengpu_native_joint_texture_binding {
    unsigned stage, unit;
    struct opengpu_native_joint_view texels;
    struct drm_opengpu_compute_texture_view view;
    bool has_border_color;
    uint32_t border_float[4], border_int[4];
};
int opengpu_native_texture_source_binding(struct pipe_screen *,
    const struct opengpu_native_joint_texture_binding *, unsigned version, void *);
enum opengpu_native_joint_blend_mode {
    OPENGPU_NATIVE_JOINT_BLEND_OFF,
    OPENGPU_NATIVE_JOINT_BLEND_INDEXED,
    OPENGPU_NATIVE_JOINT_BLEND_ADVANCED,
};
struct opengpu_native_joint_blend {
    enum opengpu_native_joint_blend_mode mode;
    uint32_t buffers[4];
    float constant[4];
};
struct opengpu_native_joint_build_request {
    struct pipe_context *context;struct opengpu_native_joint_source *source;
    unsigned pass,generation,state_count;
    const struct opengpu_native_joint_catalog_draw *draws;unsigned draw_count;
    const struct opengpu_native_joint_invocation *invocations;unsigned invocation_count;
    const struct opengpu_native_joint_range_request *ranges;unsigned range_count;
    struct opengpu_native_joint_frame frame;
    struct opengpu_native_joint_blend blend;
    unsigned feedback_id;
    bool feedback_discard;
    const struct opengpu_native_joint_texture_binding *textures;
    unsigned texture_count;
    bool ordered_dither, alpha_to_coverage;
};
struct opengpu_native_joint_build_plan {
    unsigned sequence_index,state_handle;
    struct drm_opengpu_native_program_view control_program,evaluation_program;
    struct drm_opengpu_native_uniform_stage control_uniforms,evaluation_uniforms;
};
struct opengpu_native_joint_state_plan {
    unsigned state_handle,reserved;
    struct drm_opengpu_native_program_view fragment_program;
    struct drm_opengpu_native_uniform_stage fragment_uniforms;
};
struct opengpu_native_joint_geometry_shader {
    struct drm_opengpu_native_program_view program;
    struct drm_opengpu_native_uniform_stage uniforms;
    uint32_t gng[256];
    uint32_t evaluation_components[64];
};
struct opengpu_native_joint_build_description {
    unsigned version,context,pass,generation,domain;
    unsigned draw_count,invocation_count,range_count,state_count;
    const uint32_t *job,*draws,*sequences,*states;
    const struct drm_opengpu_native_draw_plan *draw_plans;
    const struct opengpu_native_joint_invocation *invocations;
    const struct opengpu_native_joint_range *ranges;
    const struct opengpu_native_joint_build_plan *plans;
    const struct opengpu_native_joint_state_plan *state_plans;
    const struct opengpu_native_frame_encoding *frame;
    const struct opengpu_native_joint_geometry_shader *geometry;
};
struct opengpu_native_joint_build_source;
struct opengpu_native_five_source;
struct pipe_draw_info;
struct pipe_draw_start_count_bias;
#ifdef __cplusplus
extern "C" {
#endif
/* Use the currently bound vertex elements and original resources. Views are
 * borrowed through bundle creation and the output changes only on success. */
int opengpu_native_joint_capture_draw(struct pipe_context *, const struct pipe_draw_info *,
    const struct pipe_draw_start_count_bias *, unsigned attributes,
    struct opengpu_native_joint_catalog_draw *);
/* Borrow the selected depth image of the original resource through bundle creation. */
int opengpu_native_joint_depth_attachment(struct pipe_resource *, unsigned mip, unsigned layer,
    struct opengpu_native_joint_attachment *);
/* Pure source preparation. No verified profile, permission, ioctl, kernel
 * pointer, VA, CPU patch data or execution result is accepted or generated.
 * The context/screen outlive this lease. All arrays are captured before any
 * original-view callback; source program/uniforms and all extra views survive
 * caller rebind/destruction until this bundle is released. Data/fences still
 * require protected original-owner capture and producer exclusion. */
struct opengpu_native_joint_build_source *opengpu_native_joint_build_source_create(
    const struct opengpu_native_joint_build_request *);
/* Pure GNQ7–9 preparation from an explicit frame layout. Request.source
 * must be NULL. The five-stage lease supplies the original code and windows. */
struct opengpu_native_joint_build_source *opengpu_native_joint_geometry_build_source_create(
    const struct opengpu_native_joint_build_request *, struct opengpu_native_five_source *,
    const struct opengpu_native_binned_host_caps *);
/* Use the originating DRM device's verified geometry profile for submission. */
struct opengpu_native_joint_build_source *opengpu_native_joint_geometry_build_source_create_driver(
    const struct opengpu_native_joint_build_request *, struct opengpu_native_five_source *);
void opengpu_native_joint_build_source_destroy(struct opengpu_native_joint_build_source *);
/* Borrowed const arrays remain valid only while the opaque bundle is retained.
 * Changing a returned value copy cannot alter a bundle or compiler metadata. */
int opengpu_native_joint_build_source_describe(const struct opengpu_native_joint_build_source *,
    struct opengpu_native_joint_build_description *);
/* Submit the retained original objects through the dedicated joint DRM route.
 * The originating context must have selected its verified joint profile. */
int opengpu_native_joint_build_source_submit(const struct opengpu_native_joint_build_source *,
    unsigned in_syncobj,unsigned out_syncobj,uint64_t *fence_sequence);
#ifdef __cplusplus
}
#endif
#endif
