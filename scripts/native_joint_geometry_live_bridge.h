#ifndef OPENGPU_NATIVE_JOINT_GEOMETRY_LIVE_BRIDGE_H
#define OPENGPU_NATIVE_JOINT_GEOMETRY_LIVE_BRIDGE_H

#include <stdbool.h>
#include "../driver/opengpu_protected_tessellation_joint_geometry_abi.h"
#include "../driver/tests/opengpu_native_submit_fixture.h"

struct opengpu_native_sample_runtime;
int native_sample_preflight_profile(const char *, struct opengpu_native_sample_runtime *, struct native_kernel_profile **);
struct native_kernel_session *native_sample_preflight_session(unsigned, const struct opengpu_native_sample_runtime *);
void native_sample_resolve_live(struct native_kernel_session *, const char *, unsigned, unsigned, bool);
void native_sample_recycle_resolve(struct native_kernel_session *, const char *, unsigned, unsigned);
void native_sample_gl_resolve_live(struct native_kernel_session *, const char *, unsigned, unsigned);
void native_sample_draw_live(struct native_kernel_session *, const char *,
    const struct drm_opengpu_native_draw_plan *, const unsigned [2], unsigned, unsigned);
uint64_t native_sample_gl_visibility_live(struct native_kernel_session *, const char *,
    const struct drm_opengpu_native_draw_plan *);
void native_sample_gl_feedback_live(struct native_kernel_session *, unsigned, const char *,
    const struct drm_opengpu_native_draw_plan *, unsigned, const struct drm_opengpu_compute_uniform_view *);
void native_sample_gl_vertex_live(struct native_kernel_session *, const char *,
    const struct drm_opengpu_native_draw_plan *, unsigned, const unsigned *, unsigned, bool);
void native_sample_gl_images_live(struct native_kernel_session *, const char *,
    const struct drm_opengpu_native_draw_plan *, const unsigned *, const struct drm_opengpu_compute_uniform_view [4],
    const struct drm_opengpu_compute_uniform_view *);
void native_sample_gl_buffers_live(struct native_kernel_session *, const char *,
    const struct drm_opengpu_native_draw_plan *, unsigned, const struct drm_opengpu_native_fragment_buffers *,
    const unsigned [4]);
void native_sample_gl_textures_live(struct native_kernel_session *, const char *,
    const struct drm_opengpu_compute_uniform_view *, unsigned);
void native_sample_gl_continue_draw_live(struct native_kernel_session *, const char *,
    const struct drm_opengpu_native_draw_plan *, const struct drm_opengpu_compute_uniform_view *, const char *,
    const unsigned *, unsigned);
#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
struct compute_host_session;
struct compute_host_session *native_rendered_compute_open(const char *profile);
struct compute_host_session *native_published_compute_open(const char *profile);
struct compute_host_snapshot;
void native_compute_snapshot(struct compute_host_session *, struct compute_host_snapshot *, bool indirect);
void native_rendered_compute_capture(struct compute_host_session *, const char *directory,
    unsigned input, unsigned output, unsigned samples, bool publish, bool indirect);
void native_rendered_draw_finish(struct native_kernel_session *, const char *directory);
#endif
#if defined(OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE) || defined(OPENGPU_TEST_GPU_INDIRECT_DRAW)
struct compute_host_session;
void native_compute_history_start(struct compute_host_session *);
uint64_t native_compute_history_finish(struct compute_host_session *);
void native_compute_recovery_begin(struct compute_host_session *, const char *directory);
void native_compute_recovery_resume(struct compute_host_session *);
int native_compute_watchdog(struct compute_host_session *, const char *directory);
void native_compute_finish_watchdog(struct compute_host_session *, const char *directory);
int native_compute_job_retire_failed(struct compute_host_session *, const char *directory, bool indirect);
void native_compute_job_finish_failed(struct compute_host_session *, const char *directory, bool indirect);
int native_compute_job_retire(struct compute_host_session *, const char *directory, bool indirect);
void native_compute_job_begin_cleanup(struct compute_host_session *, const char *directory);
void native_compute_job_end_cleanup(struct compute_host_session *, bool indirect);
void native_compute_job_finish(struct compute_host_session *, const char *directory, bool indirect);
#ifdef OPENGPU_TEST_GPU_INDIRECT_DRAW
void native_indirect_arguments_ready(struct compute_host_session *, const char *, unsigned);
void native_indirect_arguments_import(struct compute_host_session *, const char *);
void native_indirect_compute_finish(struct compute_host_session *, const char *);
#endif
#endif

enum {
    JOINT_GEOMETRY_LIVE_RECORDS = 3,
    JOINT_GEOMETRY_LIVE_RECOVERY_PER_DOMAIN = 5,
    JOINT_GEOMETRY_LIVE_RECOVERY_RECORDS = 3 * JOINT_GEOMETRY_LIVE_RECOVERY_PER_DOMAIN,
    JOINT_GEOMETRY_MESA_RECOVERY_PER_DOMAIN = 9,
    JOINT_GEOMETRY_MESA_RECOVERY_RECORDS = 3 * JOINT_GEOMETRY_MESA_RECOVERY_PER_DOMAIN,
    JOINT_GEOMETRY_MESA_CONTEXT_PER_DOMAIN = 6,
    JOINT_GEOMETRY_MESA_CONTEXT_RECORDS = JOINT_GEOMETRY_LIVE_RECORDS * JOINT_GEOMETRY_MESA_CONTEXT_PER_DOMAIN,
    JOINT_GEOMETRY_MESA_PAIRED_RECOVERY_PER_DOMAIN = 7,
    JOINT_GEOMETRY_MESA_PATCH_ENDPOINTS_PER_DOMAIN = 3,
};
enum joint_geometry_live_recipe {
    JOINT_GEOMETRY_LIVE_NORMAL,
    JOINT_GEOMETRY_LIVE_RECOVERY,
    JOINT_GEOMETRY_LIVE_MESA_RECOVERY,
    JOINT_GEOMETRY_LIVE_MESA_VERTEX_RECOVERY,
    JOINT_GEOMETRY_LIVE_MESA_FRAGMENT_RECOVERY,
    JOINT_GEOMETRY_LIVE_MESA_COMPRESSED_READ_FAULT,
    JOINT_GEOMETRY_LIVE_MESA_PAIRED,
    JOINT_GEOMETRY_LIVE_MESA_CONTEXT_SWITCH,
    JOINT_GEOMETRY_LIVE_MESA_PAIRED_RECOVERY,
    JOINT_GEOMETRY_LIVE_MESA_PATCH_EVALUATOR_FAULT,
    JOINT_GEOMETRY_LIVE_MESA_PATCH_VERTEX_FAULT,
    JOINT_GEOMETRY_LIVE_MESA_PATCH_CANCEL,
};
enum joint_geometry_texture_recipe {
    JOINT_GEOMETRY_TEXTURE_NONE,
    JOINT_GEOMETRY_TEXTURE_2D,
    JOINT_GEOMETRY_TEXTURE_BUFFER,
    JOINT_GEOMETRY_TEXTURE_GATHER,
    JOINT_GEOMETRY_TEXTURE_LAYERED,
    JOINT_GEOMETRY_TEXTURE_MULTISAMPLE,
    JOINT_GEOMETRY_TEXTURE_BORDER,
    JOINT_GEOMETRY_TEXTURE_ARRAY_SELECT,
    JOINT_GEOMETRY_TEXTURE_SHADOW_GATHER,
    JOINT_GEOMETRY_TEXTURE_COMPRESSED,
    JOINT_GEOMETRY_TEXTURE_EXTENTS,
    JOINT_GEOMETRY_TEXTURE_VOLUME_EXTENT,
    JOINT_GEOMETRY_TEXTURE_VOLUME,
    JOINT_GEOMETRY_TEXTURE_PROJECTIVE_SHADOW,
};
struct native_kernel_profile *joint_geometry_live_profile(const char *path, unsigned version, bool paired,
    bool advanced_blend, bool compressed);
struct joint_compressed_view_expectation {
    unsigned stage, format, block_width, block_height, block_bytes;
    uint8_t blocks[2][16];
};
void joint_geometry_live_check_compressed_preflight(struct native_kernel_session *,
    const struct joint_compressed_view_expectation *, unsigned count);
void joint_geometry_live_check_textures(struct native_kernel_session *, unsigned record,
    enum joint_geometry_texture_recipe);
int joint_geometry_feedback_control(struct native_kernel_session *, struct drm_opengpu_joint_feedback *);
int native_feedback_cpu_complete(struct native_kernel_session *, unsigned syncobj,
    bool restore, bool discard, int error);
void joint_geometry_feedback_live_run(struct native_kernel_session *, unsigned syncobj, const char *directory,
    bool append);
void joint_geometry_feedback_live_cleanup(struct native_kernel_session *);
void joint_geometry_live_export(struct native_kernel_session *,const char *directory);
enum joint_continuation_mode {
    JOINT_CONTINUE_NORMAL, JOINT_CONTINUE_READ_FAULT, JOINT_CONTINUE_CANCEL, JOINT_CONTINUE_GL_CANCEL,
    JOINT_CONTINUE_GL_TIMEOUT, JOINT_CONTINUE_GL_SCHEDULER, JOINT_CONTINUE_GL_VERTEX_FAULT,
    JOINT_CONTINUE_GL_UBO_FAULT, JOINT_CONTINUE_GL_FRAGMENT_FETCH_FAULT, JOINT_CONTINUE_GL_FRAGMENT_UBO_FAULT,
    JOINT_CONTINUE_GL_PATCH_FETCH_FAULT
};
static inline bool joint_gl_recovery(enum joint_continuation_mode mode)
{
    return mode == JOINT_CONTINUE_GL_PATCH_FETCH_FAULT ||
           mode == JOINT_CONTINUE_GL_VERTEX_FAULT || mode == JOINT_CONTINUE_GL_UBO_FAULT ||
           mode == JOINT_CONTINUE_GL_FRAGMENT_FETCH_FAULT || mode == JOINT_CONTINUE_GL_FRAGMENT_UBO_FAULT;
}
static inline bool joint_gl_timeout(enum joint_continuation_mode mode)
{
    return mode == JOINT_CONTINUE_GL_TIMEOUT || mode == JOINT_CONTINUE_GL_SCHEDULER;
}
struct drm_opengpu_context_reset;
int joint_geometry_context_reset(struct native_kernel_session *, struct drm_opengpu_context_reset *);
void joint_geometry_live_continuation_draw(struct native_kernel_session *, const char *directory,
    unsigned record, enum joint_continuation_mode mode);
void joint_geometry_live_finish(struct native_kernel_session *, unsigned count);
void joint_geometry_live_run(struct native_kernel_session *,unsigned count,bool cpu_preflight,
    enum joint_geometry_live_recipe,bool geometry_first);
#endif
