/* SPDX-License-Identifier: MIT */
/* Gallium context. A draw is a GPU vertex-core submit: the vertex shader and
 * the fragment shader binaries in opengpu_shaders.h run on the shader cores,
 * and the RTL rasterizes the triangle. A TGSI program that is not a colour
 * copy, a mat4 position multiply, a 2D texture sample, or that sample
 * multiplied by an interpolated colour, a fragment vec4, or a replicated
 * float uniform fails the draw. A vec2 sprite position may be padded to
 * (x, y, 0, 1) when it is packed; the vertex core still multiplies it.
 * A fragment vec4 uniform may be copied into that colour interpolant.
 * The fragment core copies it. One extra multiply of a sampled product
 * by CONST[0][0].xxxx, or by the whole CONST[0][0] vec4, runs on the
 * fragment core, as does a multiply of an interpolated colour by that
 * same .xxxx swizzle when there is no sample. Qt's vertex-colour
 * material multiplies the attribute by CONST[0][4].xxxx in the vertex
 * shader. The vertex program has no bytes left for that scale, and the
 * factor is constant, so the same fragment multiply runs it. The CPU
 * only packs the float or the vec4 into the fragment kernarg uniform.
 * The Gallium draw module is not used. A fragment program the matchers
 * miss is emitted by opengpu_fs_emit, including sqrt, a uniform if/else,
 * and discard. A vertex program that
 * adds CONST[0][0].x to position x is emitted by opengpu_vs_emit; the
 * clang images stay vertex_passthrough, vertex_mvp, and vertex_mvp2.
 * A GTK position that is only CONST[0][4] times the matrix is still
 * vertex_mvp: the draw stages that vec4 in place of an attribute. */
#include "opengpu_internal.h"
#include "util/u_debug_cb.h"
#include "opengpu_kernarg_va.h"
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
#include "opengpu.h"
#include "opengpu_native_advanced_blend_abi.h"
#include "opengpu_native_five_stage.h"
#include "opengpu_native_joint_build_source.h"
#include "opengpu_native_uniform_emit.h"
#include "opengpu_texture_image_level_abi.h"
#include "opengpu_texture_sampler_abi.h"
#include "opengpu_typed_fragment_state_abi.h"
#include "compiler/shader_enums.h"
#include "util/ralloc.h"
#include "opengpu_native_sample_program.h"
#endif
#include "opengpu_native_graphics_internal.h"
#include "opengpu_fs_emit.h"
#include "opengpu_vs_emit.h"
#include "opengpu_cs_emit.h"
#include "opengpu_buffer_views.h"
#include "opengpu_image_views.h"
#include "opengpu_shader_abi.h"
#include "opengpu_shader_resources.h"
#include "opengpu_framebuffer_blit.h"
#include "opengpu_native_layout.h"
#include "opengpu_texture_layout.h"
#include "opengpu_uniform_abi.h"
#include "opengpu_sampler_lowering.h"
#include "opengpu_vertex_formats.h"
#include "opengpu_shaders.h"
#include "opengpu_retry.h"
#include "gpu_abi.h"

#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "tgsi/tgsi_dump.h"
#include "tgsi/tgsi_parse.h"
#include "util/bitscan.h"
#include "util/u_inlines.h"
#include "util/u_memory.h"
#include "util/u_pack_color.h"
#include "util/u_transfer.h"
#include "util/u_surface.h"
#include "util/u_upload_mgr.h"

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define OPENGPU_ATTRIBS 8u

/* A vertex output the fragment shader can match by semantic. src is the
 * attribute slot; imm means the output is a constant, not an attribute. */
struct opengpu_link {
    int semantic;
    int index;
    int src;
    int imm;
    float value[4];
};

struct opengpu_shader {
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    struct opengpu_native_five_stage *joint;
    struct tgsi_token *sample_tokens;
    bool joint_only;
#endif
    int is_fs;
    int pos_src;
    int color_src;
    int color_sem;
    int color_sem_index;
    int color_imm;
    float color[4];
    int samples;
    int sample_swizzle;
    int sample_alpha_one;
    int modulate;
    /* The modulate colour is fragment CONST[0][0], packed into the
     * interpolant. The fragment core still does the multiply.
     * color_const_chan is -1 for the whole vec4, or 0..3 when one
     * channel is replicated (a float opacity). */
    int color_const;
    int color_const_chan;
    /* After sample * colour, multiply by CONST[0][0]. scale_const_chan
     * is 0 when that factor is .xxxx, and -1 when it is the whole vec4.
     * The packed word is written to both fragment kernarg banks at byte 288. */
    int scale_const;
    int scale_const_chan;
    int sample_sem;
    int sample_sem_index;
    int mvp;
    /* gl_Position = CONST[0][0..3] * CONST[0][4]. There is no position
     * attribute. vertex_mvp multiplies the staged vec4. */
    int const_position;
    /* A second mat4 in CONST[0][4..7]. The vertex core multiplies that
     * block first, then the matrix in CONST[0][0..3]. */
    int mvp2;
    /* OUT colour = IN colour * CONST[0][4].xxxx. The fragment core scales
     * the copied colour; the vertex program only copies it. */
    int vs_opacity;
    struct opengpu_link link[4];
    int nlink;
    /* Straight-line ALU fragment program, when the fixed matchers do not
     * accept it. alu_code runs on the fragment core. */
    int alu;
    uint32_t alu_code[256];
    unsigned alu_words;
    unsigned alu_nconst;
    float alu_imm[8];
    unsigned alu_nimm;
    unsigned alu_patch_n;
    unsigned alu_patch_at[4];
    unsigned alu_patch_src[4];
};

/* temp_file value: the temporary holds the vtex.sample result. */
#define TEMP_SAMPLE (-2)
/* temp_file value: the temporary holds sample * colour. */
#define TEMP_MODULATE (-4)
/* temp_file value: the temporary holds mat4 * position. */
#define TEMP_MVP (-3)
/* temp_file value: the temporary holds fragment CONST[0][0]. */
#define TEMP_CONST (-5)

struct opengpu_compute_state {
    struct opengpu_cs_program program;
    struct opengpu_cs_image_info images;
    struct opengpu_cs_texture_info textures;
    struct pipe_context *owner;
    struct opengpu_compute_state *next;
};

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
struct pipe_query {
    struct pipe_query *next;
    struct pipe_context *owner;
    uint64_t value;
    uint32_t id, target;
    unsigned type;
    bool recording, failed, ready;
};

struct opengpu_joint_feedback_target {
    struct pipe_stream_output_target base;
    unsigned offset;
    struct opengpu_joint_capture *checkpoint;
};

struct opengpu_joint_capture {
    struct opengpu_joint_capture *next;
    /* The stage and target destructors remove their capture entries. The
     * active binding holds the target references and the DRM object holds GEMs. */
    const struct opengpu_native_five_stage *stage;
    struct drm_opengpu_native_program_view program;
    struct pipe_stream_output_target *targets[PIPE_MAX_SO_BUFFERS];
    uint64_t primitives;
    unsigned starts[PIPE_MAX_SO_BUFFERS];
    unsigned id, buffers, state, kind;
    bool failed;
};
#endif

struct opengpu_context {
    struct pipe_context base;
    struct pipe_opengpu_context *gpu;
    /* A separate kernel context avoids shader/texture slot aliasing with draws. */
    struct pipe_opengpu_context *cs_gpu;
    bool notify_reset;
    enum pipe_reset_status pending_reset;
    bool robust_access;
    bool cs_buffer_bounds;
    bool cs_texel_fetch_bounds;
    bool graphics_uniform_bounds;
    bool vertex_attribute_bounds;
    bool graphics_texel_fetch_bounds;
    bool fragment_buffer_bounds;
    struct opengpu_compute_state *cs, *cs_states;
    struct pipe_shader_buffer cs_buffers[4], fs_buffers[4];
    unsigned fs_access[4], fs_binding_errors;
    struct pipe_shader_buffer cs_counter;
    int cs_counter_error;
    struct pipe_constant_buffer cs_constants[13];
    unsigned cs_constant_errors;
    struct pipe_constant_buffer native_constants[PIPE_SHADER_COMPUTE][13];
    unsigned native_constant_errors[PIPE_SHADER_COMPUTE];
    struct opengpu_native_shader_layout native_layout;
    bool native_layout_valid;
    void *native_sample_cache;
    size_t native_sample_cache_bytes;
    unsigned native_min_samples;
    struct opengpu_native_joint_runtime native_joint_runtime;
    bool native_joint_geometry;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    bool joint_textures, fragment_textures, vertex_textures;
    struct pipe_query *queries, *active_visibility_query, *active_feedback_query;
    bool queries_paused;
    bool discard_conditional_rendering;
    struct opengpu_native_five_stage *joint_stages[5];
    struct pipe_sampler_view *joint_views[5][OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE];
    struct pipe_sampler_state joint_samplers[PIPE_SHADER_COMPUTE + 1][OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE];
    uint32_t joint_sampler_masks[PIPE_SHADER_COMPUTE + 1];
    struct opengpu_native_five_program *joint_programs[OPENGPU_FRAGMENT_RATE_VARIANTS];
    struct opengpu_shader *sample_shaders[2];
    struct opengpu_native_sample_program *sample_program;
    unsigned joint_patch_vertices;
    unsigned joint_pass;
    unsigned joint_sample_mask;
    unsigned attachmentless_samples, attachmentless_layers;
    struct pipe_fence_handle *joint_fence;
    bool joint_fence_complete;
    int server_wait_error;
    struct pipe_stream_output_target *joint_targets[PIPE_MAX_SO_BUFFERS];
    unsigned joint_target_count;
    int joint_feedback_error;
    struct opengpu_joint_capture *joint_capture, *joint_captures;
#endif
    unsigned cs_access[4];
    int cs_binding_error;
    struct pipe_sampler_view *cs_sampler_views[32];
    struct pipe_image_view cs_image_views[4], fs_image_views[4];
    unsigned fs_image_errors;
    int cs_sampler_error, cs_image_error;
    struct pipe_surface *cbufs[4];
    struct pipe_surface *zsbuf;
    struct pipe_opengpu_resource *sample_upload;
    uint32_t width;
    uint32_t height;
    struct opengpu_shader *vs;
    struct opengpu_shader *fs;
    struct pipe_sampler_view *fs_view;
    struct pipe_sampler_state fs_sampler;
    bool fs_sampler_bound;
    struct pipe_vertex_buffer vb[OPENGPU_BOUND_INPUTS];
    struct pipe_vertex_element ve[OPENGPU_BOUND_INPUTS];
    unsigned nr_ve;
    struct pipe_rasterizer_state rast;
    struct pipe_depth_stencil_alpha_state dsa;
    struct pipe_blend_state blend;
    struct pipe_blend_color blend_color;
    struct pipe_stencil_ref stencil_ref;
    struct pipe_scissor_state scissor;
    int scissor_set;
    bool depth_range_supported;
    bool viewport_y_positive;
    bool viewport_set;
    struct pipe_viewport_state viewport;
    float mvp[16];
    int mvp_set;
    /* CONST[0][0..] as uploaded. const_position reads floats 16..19. */
    float vs_block[20];
    unsigned vs_block_n;
    /* CONST[0][4..7], the matrix applied before mvp. */
    float mvp_b[16];
    int mvp_b_set;
    /* CONST[0][4].x from the vertex constant buffer. */
    float vs_opacity;
    int vs_opacity_set;
    /* Raw bits of CONST[0][0].x for the vertex position add. */
    uint32_t vs_alu_word;
    int vs_alu_set;
    float fs_const[4];
    int fs_const_set;
    float fs_block[32];
    unsigned fs_block_n;
    struct pipe_opengpu_resource *packed;
    uint32_t packed_bytes;
    uint32_t clear_pattern;
    int64_t fence_timeout_ms;
    bool trace_draws;
    unsigned long long draw_sequence;
};


struct hw_vertex {
    int32_t x, y, z, w;
    uint32_t color;
    int32_t depth;
    uint32_t u, v;
};

static struct opengpu_context *octx(struct pipe_context *pipe)
{
    return (struct opengpu_context *)pipe;
}

/* The kernel driver owns the hardware watchdog. This is the userspace
 * wait, shared with the guest examples through opengpu.h. An environment
 * value replaces it so a fast host run can use a shorter budget. */
#ifndef OPENGPU_FENCE_TIMEOUT_MS
#define OPENGPU_FENCE_TIMEOUT_MS 900000
#endif

static int64_t opengpu_fence_timeout_ms(void)
{
    const int64_t timeout = OPENGPU_FENCE_TIMEOUT_MS;
    const char *value;
    char *end;
    unsigned long long parsed;

    value = getenv("OPENGPU_FENCE_TIMEOUT_MS");
    if (!value || !*value)
        return timeout;
    errno = 0;
    parsed = strtoull(value, &end, 10);
    if (errno || value[0] < '0' || value[0] > '9' ||
        end == value || *end || !parsed || parsed > INT_MAX) {
        fprintf(stderr, "opengpu: invalid OPENGPU_FENCE_TIMEOUT_MS; using %lld ms\n",
                (long long)timeout);
        return timeout;
    }
    return (int64_t)parsed;
}

static enum pipe_reset_status get_device_reset_status(struct pipe_context *pipe)
{
    struct opengpu_context *ctx = octx(pipe);
    if (ctx->pending_reset != PIPE_NO_RESET) {
        enum pipe_reset_status status = ctx->pending_reset;
        ctx->pending_reset = PIPE_NO_RESET;
        return status;
    }
    switch (pipe_opengpu_context_reset_status(ctx->gpu)) {
    case OPENGPU_CONTEXT_RESET_NONE:
        return PIPE_NO_RESET;
    case OPENGPU_CONTEXT_RESET_GUILTY:
        return PIPE_GUILTY_CONTEXT_RESET;
    case OPENGPU_CONTEXT_RESET_INNOCENT:
        /* Both VMs receive the same reset. Only consume the private
         * notification after the primary has observed that event. */
        if (ctx->cs_gpu) {
            int status = pipe_opengpu_context_reset_status(ctx->cs_gpu);
            if (status == OPENGPU_CONTEXT_RESET_GUILTY)
                return PIPE_GUILTY_CONTEXT_RESET;
            /* An indeterminate private owner cannot establish innocence. */
            if (status < 0 || status == OPENGPU_CONTEXT_RESET_UNKNOWN)
                return PIPE_UNKNOWN_CONTEXT_RESET;
        }
        return PIPE_INNOCENT_CONTEXT_RESET;
    default:
        return PIPE_UNKNOWN_CONTEXT_RESET;
    }
}

static void reject(const char *why)
{
    fprintf(stderr, "opengpu: %s\n", why);
}

static void gpu_failed(const char *why)
{
    fprintf(stderr, "opengpu: %s (%s)\n", why, strerror(errno));
}

/* util_debug_message allocates one filterable ID per expansion. Keep
 * unrelated draw, dispatch and publication errors independently selectable.
 * Mesa recognizes the literal launch format to attach the GL program. */
#define GPU_CONTEXT_FAILED(pipe, reason) do { \
    const int saved_error = errno; \
    const char *failure_reason = (reason); \
    gpu_failed(failure_reason); \
    util_debug_message(&(pipe)->debug, ERROR, "opengpu: " reason " (%s)", strerror(saved_error)); \
    errno = saved_error; \
} while (0)

static bool conditional_render_discards(const struct opengpu_context *ctx)
{
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    return ctx->discard_conditional_rendering;
#else
    (void)ctx;
    return false;
#endif
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static void feedback_query_failed(struct opengpu_context *ctx)
{
    if (ctx->active_feedback_query && ctx->active_feedback_query->recording)
        ctx->active_feedback_query->failed = true;
}

/* A lost ordering dependency invalidates the logical scope even while
 * recording is paused for internal draws. Leave hardware teardown to END. */
static void fail_active_queries(struct opengpu_context *ctx)
{
    if (ctx->active_visibility_query)
        ctx->active_visibility_query->failed = true;
    if (ctx->active_feedback_query)
        ctx->active_feedback_query->failed = true;
}

static void draw_queries_failed(struct opengpu_context *ctx)
{
    if (ctx->active_visibility_query && ctx->active_visibility_query->recording)
        ctx->active_visibility_query->failed = true;
    if (ctx->joint_target_count || ctx->joint_feedback_error)
        feedback_query_failed(ctx);
}
#endif

static int wait_joint_draw(struct opengpu_context *ctx)
{
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (ctx->server_wait_error) {
        errno = ctx->server_wait_error;
        return -1;
    }
    if (!ctx->joint_fence || ctx->joint_fence_complete)
        return 0;
    const struct pipe_fence_handle *fence = ctx->joint_fence;
    int status;
    do {
        status = opengpu_sync_wait(fence->fd, fence->syncobj, ctx->fence_timeout_ms);
    } while (status && errno == EINTR);
    if (!status)
        ctx->joint_fence_complete = true;
    return status;
#else
    (void)ctx;
    return 0;
#endif
}

static int identity_swizzle(const struct tgsi_src_register *src)
{
    return !src->Indirect && !src->Dimension && !src->Absolute && !src->Negate &&
           src->SwizzleX == TGSI_SWIZZLE_X && src->SwizzleY == TGSI_SWIZZLE_Y &&
           src->SwizzleZ == TGSI_SWIZZLE_Z && src->SwizzleW == TGSI_SWIZZLE_W;
}

/* The GPU vertex format carries position and one colour. Mesa may still
 * emit point size or clip outputs; those do not change the triangle. */
static int ignored_output(unsigned sem)
{
    return sem == TGSI_SEMANTIC_PSIZE || sem == TGSI_SEMANTIC_EDGEFLAG ||
           sem == TGSI_SEMANTIC_CLIPDIST || sem == TGSI_SEMANTIC_CLIPVERTEX ||
           sem == TGSI_SEMANTIC_FOG;
}

static int color_semantic(unsigned sem)
{
    return sem == TGSI_SEMANTIC_COLOR || sem == TGSI_SEMANTIC_GENERIC ||
           sem == TGSI_SEMANTIC_TEXCOORD;
}

/* X and Y must be the coordinate. Z and W are unused by the sampler. */
static int xy_swizzle(const struct tgsi_src_register *src)
{
    return !src->Indirect && !src->Absolute && !src->Negate &&
           src->SwizzleX == TGSI_SWIZZLE_X && src->SwizzleY == TGSI_SWIZZLE_Y;
}

static int add_link(struct opengpu_shader *shader, int semantic, int index,
                    int src, int imm, const float *value)
{
    struct opengpu_link *link;

    if (shader->nlink >= 4)
        return -1;
    link = &shader->link[shader->nlink++];
    link->semantic = semantic;
    link->index = index;
    link->src = src;
    link->imm = imm;
    if (imm && value)
        memcpy(link->value, value, sizeof(link->value));
    return 0;
}

static int plain_swizzle(const struct tgsi_src_register *src)
{
    return !src->Indirect && !src->Absolute && !src->Negate &&
           src->SwizzleX == TGSI_SWIZZLE_X && src->SwizzleY == TGSI_SWIZZLE_Y &&
           src->SwizzleZ == TGSI_SWIZZLE_Z && src->SwizzleW == TGSI_SWIZZLE_W;
}

static int broadcast_swizzle(const struct tgsi_src_register *src,
                             unsigned channel)
{
    return !src->Indirect && !src->Dimension && !src->Absolute && !src->Negate &&
           src->SwizzleX == channel && src->SwizzleY == channel &&
           src->SwizzleZ == channel && src->SwizzleW == channel;
}

/* CONST[0][index], the column Mesa uploads for a column-major mat4. */
static int const_column(const struct tgsi_full_src_register *src, int index)
{
    if (src->Register.File != TGSI_FILE_CONSTANT || src->Register.Indirect ||
        src->Register.Index != index || src->Register.Negate ||
        src->Register.Absolute || !plain_swizzle(&src->Register))
        return 0;
    if (src->Register.Dimension &&
        (src->Dimension.Indirect || src->Dimension.Index != 0))
        return 0;
    return 1;
}

/* CONST[0][index].cccc, one float replicated across the colour. */
static int const_scalar(const struct tgsi_full_src_register *src, int index,
                        unsigned channel)
{
    const struct tgsi_src_register *reg = &src->Register;

    if (reg->File != TGSI_FILE_CONSTANT || reg->Indirect ||
        reg->Index != index || reg->Negate || reg->Absolute ||
        reg->SwizzleX != channel || reg->SwizzleY != channel ||
        reg->SwizzleZ != channel || reg->SwizzleW != channel)
        return 0;
    if (reg->Dimension &&
        (src->Dimension.Indirect || src->Dimension.Index != 0))
        return 0;
    return 1;
}

/* Column of CONST[0][base + column]. base is 0 or 4. src_temp < 0 means
 * the vector is an INPUT; otherwise it is that temporary. The broadcast
 * channel is the column within the mat4, not the constant index. */
static int mvp_column(const struct tgsi_full_src_register *a,
                      const struct tgsi_full_src_register *b,
                      int src_temp, unsigned *src_in, int *block)
{
    const struct tgsi_full_src_register *col = NULL;
    const struct tgsi_full_src_register *in = NULL;
    int index, column;
    unsigned vector_file;

    vector_file = src_temp < 0 ? TGSI_FILE_INPUT : TGSI_FILE_TEMPORARY;
    if (a->Register.File == TGSI_FILE_CONSTANT &&
        b->Register.File == vector_file) {
        col = a;
        in = b;
    } else if (b->Register.File == TGSI_FILE_CONSTANT &&
               a->Register.File == vector_file) {
        col = b;
        in = a;
    } else {
        return -1;
    }
    index = col->Register.Index;
    if (index < 0 || index > 7)
        return -1;
    *block = index & ~3;
    column = index & 3;
    if ((*block != 0 && *block != 4) || !const_column(col, index) ||
        !broadcast_swizzle(&in->Register, (unsigned)column) ||
        in->Register.Index < 0 || in->Register.Index >= (int)OPENGPU_ATTRIBS)
        return -1;
    if (src_temp >= 0 && in->Register.Index != src_temp)
        return -1;
    *src_in = (unsigned)in->Register.Index;
    return column;
}

/* gl_Position = u_mvp * vec4(pos.xy, 0, 1). Mesa drops the zero column and
 * adds column 3, the w=1 term, as a vector. The packed vertex is still
 * (x, y, 0, 1), so the full matrix program computes the same product.
 * One MAD is "column * component + column 3". The other adds that
 * temporary. Returns 0 when this MAD is part of that product. */
static int match_sprite_mad(const struct tgsi_full_instruction *insn,
                            int *sprite_temp, int *sprite_in, int *sprite_xy,
                            int *sprite_w, struct opengpu_shader *shader,
                            const int *sem_out)
{
    const struct tgsi_full_src_register *col, *in, *add;
    const struct tgsi_dst_register *dst = &insn->Dst[0].Register;
    int column, input;

    if (insn->Instruction.Opcode != TGSI_OPCODE_MAD ||
        insn->Instruction.Saturate || insn->Instruction.NumDstRegs != 1 ||
        insn->Instruction.NumSrcRegs != 3 || dst->Indirect ||
        dst->WriteMask != TGSI_WRITEMASK_XYZW)
        return -1;
    add = &insn->Src[2];
    if (insn->Src[0].Register.File == TGSI_FILE_CONSTANT) {
        col = &insn->Src[0];
        in = &insn->Src[1];
    } else if (insn->Src[1].Register.File == TGSI_FILE_CONSTANT) {
        col = &insn->Src[1];
        in = &insn->Src[0];
    } else {
        return -1;
    }
    column = col->Register.Index;
    if ((column != 0 && column != 1) || !const_column(col, column) ||
        in->Register.File != TGSI_FILE_INPUT ||
        !broadcast_swizzle(&in->Register, (unsigned)column))
        return -1;
    input = in->Register.Index;
    if (input < 0 || input >= (int)OPENGPU_ATTRIBS ||
        (*sprite_in >= 0 && *sprite_in != input) ||
        (*sprite_xy & (1 << column)))
        return -1;
    if (add->Register.File == TGSI_FILE_CONSTANT) {
        if (*sprite_w || !const_column(add, 3) ||
            dst->File != TGSI_FILE_TEMPORARY ||
            dst->Index >= OPENGPU_ATTRIBS)
            return -1;
        *sprite_w = 1;
        *sprite_temp = dst->Index;
    } else if (add->Register.File == TGSI_FILE_TEMPORARY) {
        if (*sprite_temp < 0 || add->Register.Index != *sprite_temp ||
            !plain_swizzle(&add->Register))
            return -1;
        if (dst->File == TGSI_FILE_TEMPORARY) {
            if (dst->Index != *sprite_temp)
                return -1;
        } else if (dst->File == TGSI_FILE_OUTPUT) {
            if (dst->Index >= OPENGPU_ATTRIBS ||
                sem_out[dst->Index] != TGSI_SEMANTIC_POSITION ||
                shader->mvp)
                return -1;
            shader->mvp = 1;
            shader->pos_src = input;
        } else {
            return -1;
        }
    } else {
        return -1;
    }
    *sprite_in = input;
    *sprite_xy |= 1 << column;
    return 0;
}

/* gl_Position = u_mvp * pos. Mesa may emit the four columns in any order.
 * The first term is a MUL into a temporary. Each later term is a MAD that
 * adds the same temporary. The last term may write that temporary or
 * OUT.POSITION directly. */
/* gl_Position = u_mvp * pos, or one mat4 of a two-matrix product.
 * base is 0 or 4 once the first column is seen. src_temp < 0 reads an
 * INPUT; otherwise the vector is that temporary (the other matrix's
 * result). pos_attr >= 0 records that attribute as the position source
 * and marks the second matrix. A finished product may stay in *temp. */
static int match_mvp(const struct tgsi_full_instruction *insn, int *used,
                     int *temp, int *input, int *base, int src_temp,
                     int pos_attr, struct opengpu_shader *shader,
                     const int *sem_out)
{
    const struct tgsi_dst_register *dst = &insn->Dst[0].Register;
    unsigned opcode = insn->Instruction.Opcode;
    unsigned src_in = 0;
    int column, block = -1, to_position;

    if (insn->Instruction.Saturate || insn->Instruction.NumDstRegs != 1 ||
        dst->Indirect || dst->WriteMask != TGSI_WRITEMASK_XYZW)
        return -1;
    if (*used == 0) {
        if (opcode != TGSI_OPCODE_MUL || insn->Instruction.NumSrcRegs != 2)
            return -1;
    } else if (*used != 0xf) {
        if (opcode != TGSI_OPCODE_MAD || insn->Instruction.NumSrcRegs != 3 ||
            insn->Src[2].Register.File != TGSI_FILE_TEMPORARY ||
            insn->Src[2].Register.Index != *temp ||
            !plain_swizzle(&insn->Src[2].Register))
            return -1;
    } else {
        return -1;
    }
    column = mvp_column(&insn->Src[0], &insn->Src[1], src_temp, &src_in,
                        &block);
    if (column < 0 || (*used & (1 << column)))
        return -1;
    if (*used == 0) {
        if (*base >= 0 && block != *base)
            return -1;
        if (dst->File != TGSI_FILE_TEMPORARY || dst->Index >= OPENGPU_ATTRIBS)
            return -1;
        *base = block;
        *temp = dst->Index;
        *input = (int)src_in;
    } else if (block != *base || (int)src_in != *input) {
        return -1;
    }
    *used |= 1 << column;
    to_position = dst->File == TGSI_FILE_OUTPUT &&
                  dst->Index < OPENGPU_ATTRIBS &&
                  sem_out[dst->Index] == TGSI_SEMANTIC_POSITION;
    if (*used != 0xf) {
        if (dst->File != TGSI_FILE_TEMPORARY || dst->Index != *temp)
            return -1;
        return 0;
    }
    if (dst->File == TGSI_FILE_TEMPORARY && dst->Index == *temp)
        return 0;
    if (!to_position || shader->pos_src >= 0)
        return -1;
    /* One matrix lives in CONST[0][0..3]. The second matrix of a pair
     * may be either block; the other block was the first product. */
    if (pos_attr < 0 && *base != 0)
        return -1;
    shader->mvp = 1;
    shader->mvp2 = pos_attr >= 0;
    shader->pos_src = pos_attr >= 0 ? pos_attr : *input;
    return 0;
}

/* CONST[0][4].cccc is the object-space vector. The other source is a
 * matrix column. Either source may come first. */
static int const_position_sources(const struct tgsi_full_src_register *a,
                                  const struct tgsi_full_src_register *b,
                                  const struct tgsi_full_src_register **vec,
                                  const struct tgsi_full_src_register **col)
{
    unsigned ch;
    int a_vec = 0;

    if (a->Register.File != TGSI_FILE_CONSTANT ||
        b->Register.File != TGSI_FILE_CONSTANT)
        return -1;
    for (ch = 0; ch < 4; ch++) {
        if (const_scalar(a, 4, ch))
            a_vec = 1;
    }
    *vec = a_vec ? a : b;
    *col = a_vec ? b : a;
    return 0;
}

int opengpu_stage_const_position(const float *uniform, unsigned nfloat,
                                 float staged[4])
{
    if (!uniform || !staged || nfloat < 20)
        return -1;
    memcpy(staged, uniform + 16, 4 * sizeof(float));
    return 0;
}

/* Some GTK composition shaders fold the position vector into CONST[0][4]
 * instead of reading a vertex input. vertex_mvp multiplies whatever floats
 * the draw stages, so those four uniforms replace the attribute. */
static int match_const_position(const struct tgsi_full_instruction *insn,
                                int *used, int *temp,
                                struct opengpu_shader *shader,
                                const int *sem_out)
{
    const struct tgsi_dst_register *dst = &insn->Dst[0].Register;
    const struct tgsi_full_src_register *vec = NULL, *col = NULL;
    unsigned column;

    if (insn->Instruction.Saturate || insn->Instruction.NumDstRegs != 1 ||
        dst->Indirect || dst->WriteMask != TGSI_WRITEMASK_XYZW ||
        insn->Instruction.NumSrcRegs != (*used ? 3 : 2))
        return -1;
    if (*used == 0) {
        if (insn->Instruction.Opcode != TGSI_OPCODE_MUL)
            return -1;
        if (const_position_sources(&insn->Src[0], &insn->Src[1], &vec, &col))
            return -1;
        if (!const_scalar(vec, 4, 0) && !const_scalar(vec, 4, 1) &&
            !const_scalar(vec, 4, 2) && !const_scalar(vec, 4, 3))
            return -1;
        if (dst->File != TGSI_FILE_TEMPORARY || dst->Index >= OPENGPU_ATTRIBS)
            return -1;
        *temp = dst->Index;
    } else {
        if (insn->Instruction.Opcode != TGSI_OPCODE_MAD ||
            insn->Src[2].Register.File != TGSI_FILE_TEMPORARY ||
            insn->Src[2].Register.Index != *temp ||
            !plain_swizzle(&insn->Src[2].Register))
            return -1;
        if (const_position_sources(&insn->Src[0], &insn->Src[1], &vec, &col))
            return -1;
        if (!const_scalar(vec, 4, 0) && !const_scalar(vec, 4, 1) &&
            !const_scalar(vec, 4, 2) && !const_scalar(vec, 4, 3))
            return -1;
    }
    if (col->Register.File != TGSI_FILE_CONSTANT ||
        col->Register.Index < 0 || col->Register.Index > 3 ||
        !const_column(col, col->Register.Index))
        return -1;
    column = vec->Register.SwizzleX;
    if (*used & (1 << column))
        return -1;
    *used |= 1 << column;
    if (*used != 0xf)
        return dst->File == TGSI_FILE_TEMPORARY && dst->Index == *temp ? 0 : -1;
    if (dst->File != TGSI_FILE_OUTPUT || dst->Index >= OPENGPU_ATTRIBS ||
        sem_out[dst->Index] != TGSI_SEMANTIC_POSITION || shader->mvp)
        return -1;
    shader->mvp = 1;
    shader->const_position = 1;
    return 0;
}

/* gl_FragColor = (texture * v_color) * u_opacity, the second MUL only.
 * The first MUL left sample * colour in a temporary. This one writes the
 * colour output and multiplies by CONST[0][0].xxxx. Returns 0 on that
 * program. */
static int match_shade_mul(const struct tgsi_full_instruction *insn,
                           const int *temp_file, struct opengpu_shader *shader,
                           const int *sem_out)
{
    const struct tgsi_full_src_register *temp = &insn->Src[0];
    const struct tgsi_full_src_register *factor = &insn->Src[1];
    int index;

    if (shader->modulate || shader->color_const || shader->scale_const ||
        insn->Instruction.Saturate ||
        insn->Instruction.NumDstRegs != 1 ||
        insn->Instruction.NumSrcRegs != 2 ||
        insn->Dst[0].Register.Indirect ||
        insn->Dst[0].Register.File != TGSI_FILE_OUTPUT ||
        insn->Dst[0].Register.WriteMask != TGSI_WRITEMASK_XYZW)
        return -1;
    index = insn->Dst[0].Register.Index;
    if (index < 0 || index >= (int)OPENGPU_ATTRIBS || sem_out[index] < 0 ||
        !color_semantic((unsigned)sem_out[index]))
        return -1;
    if (temp->Register.File != TGSI_FILE_TEMPORARY ||
        temp->Register.Indirect || !plain_swizzle(&temp->Register) ||
        temp->Register.Index < 0 ||
        temp->Register.Index >= (int)OPENGPU_ATTRIBS ||
        temp_file[temp->Register.Index] != TEMP_MODULATE)
        return -1;
    if (!const_scalar(factor, 0, 0))
        return -1;
    shader->scale_const = 1;
    shader->scale_const_chan = 0;
    shader->modulate = 1;
    return 0;
}

/* gl_FragColor = (texture * v_color) * u_color, the second MUL only.
 * Same shape as match_shade_mul, except the factor is the whole
 * CONST[0][0] rather than .xxxx. Returns 0 on that program. */
static int match_wash_mul(const struct tgsi_full_instruction *insn,
                          const int *temp_file, struct opengpu_shader *shader,
                          const int *sem_out)
{
    const struct tgsi_full_src_register *temp = &insn->Src[0];
    const struct tgsi_full_src_register *factor = &insn->Src[1];
    int index;

    if (shader->modulate || shader->color_const || shader->scale_const ||
        insn->Instruction.Saturate ||
        insn->Instruction.NumDstRegs != 1 ||
        insn->Instruction.NumSrcRegs != 2 ||
        insn->Dst[0].Register.Indirect ||
        insn->Dst[0].Register.File != TGSI_FILE_OUTPUT ||
        insn->Dst[0].Register.WriteMask != TGSI_WRITEMASK_XYZW)
        return -1;
    index = insn->Dst[0].Register.Index;
    if (index < 0 || index >= (int)OPENGPU_ATTRIBS || sem_out[index] < 0 ||
        !color_semantic((unsigned)sem_out[index]))
        return -1;
    if (temp->Register.File != TGSI_FILE_TEMPORARY ||
        temp->Register.Indirect || !plain_swizzle(&temp->Register) ||
        temp->Register.Index < 0 ||
        temp->Register.Index >= (int)OPENGPU_ATTRIBS ||
        temp_file[temp->Register.Index] != TEMP_MODULATE)
        return -1;
    if (!const_column(factor, 0))
        return -1;
    shader->scale_const = 1;
    shader->scale_const_chan = -1;
    shader->modulate = 1;
    return 0;
}

/* OUT colour = IN colour * CONST[0][4].xxxx, once the mat4 has been
 * matched. Returns 0 on that instruction. The caller only tries this
 * after the matrix is complete, so a matrix column cannot land here. */
static int match_vs_opacity(const struct tgsi_full_instruction *insn,
                            struct opengpu_shader *shader,
                            const int *sem_in, const int *sem_out,
                            const int *sem_out_index)
{
    const struct tgsi_dst_register *dst = &insn->Dst[0].Register;
    const struct tgsi_src_register *in;
    int out_sem;

    if (shader->vs_opacity || insn->Instruction.Opcode != TGSI_OPCODE_MUL ||
        insn->Instruction.Saturate || insn->Instruction.NumDstRegs != 1 ||
        insn->Instruction.NumSrcRegs != 2 || dst->Indirect ||
        dst->WriteMask != TGSI_WRITEMASK_XYZW ||
        dst->File != TGSI_FILE_OUTPUT || dst->Index >= OPENGPU_ATTRIBS)
        return -1;
    out_sem = sem_out[dst->Index];
    if (out_sem < 0 || !color_semantic((unsigned)out_sem))
        return -1;
    in = &insn->Src[0].Register;
    if (in->File != TGSI_FILE_INPUT || in->Indirect || !plain_swizzle(in) ||
        in->Index < 0 || in->Index >= (int)OPENGPU_ATTRIBS ||
        sem_in[in->Index] < 0 ||
        !color_semantic((unsigned)sem_in[in->Index]))
        return -1;
    if (!const_scalar(&insn->Src[1], 4, 0))
        return -1;
    if (add_link(shader, out_sem, sem_out_index[dst->Index], (int)in->Index,
                 0, NULL))
        return -1;
    shader->vs_opacity = 1;
    return 0;
}

/* gl_FragColor = v_color * u_opacity, with no texture. The colour is the
 * interpolated varying and the factor is CONST[0][0].xxxx. Returns 0 on
 * that program. */
static int match_fade_mul(const struct tgsi_full_instruction *insn,
                          struct opengpu_shader *shader, const int *sem_in,
                          const int *sem_in_index, const int *sem_out)
{
    const struct tgsi_full_src_register *color = &insn->Src[0];
    const struct tgsi_full_src_register *factor = &insn->Src[1];
    int index, src;

    if (shader->samples || shader->modulate || shader->scale_const ||
        shader->color_src >= 0 || shader->color_const || shader->color_imm ||
        insn->Instruction.Saturate ||
        insn->Instruction.NumDstRegs != 1 ||
        insn->Instruction.NumSrcRegs != 2 ||
        insn->Dst[0].Register.Indirect ||
        insn->Dst[0].Register.File != TGSI_FILE_OUTPUT ||
        insn->Dst[0].Register.WriteMask != TGSI_WRITEMASK_XYZW)
        return -1;
    index = insn->Dst[0].Register.Index;
    if (index < 0 || index >= (int)OPENGPU_ATTRIBS || sem_out[index] < 0 ||
        !color_semantic((unsigned)sem_out[index]))
        return -1;
    if (color->Register.File != TGSI_FILE_INPUT ||
        color->Register.Indirect || !plain_swizzle(&color->Register))
        return -1;
    src = color->Register.Index;
    if (src < 0 || src >= (int)OPENGPU_ATTRIBS || sem_in[src] < 0 ||
        !color_semantic((unsigned)sem_in[src]))
        return -1;
    if (!const_scalar(factor, 0, 0))
        return -1;
    shader->color_src = src;
    shader->color_sem = sem_in[src];
    shader->color_sem_index = sem_in_index[src];
    shader->scale_const = 1;
    shader->scale_const_chan = 0;
    return 0;
}

/* gl_FragColor = u_color. The uniform is packed into the colour interpolant
 * and the fragment core copies it. Returns 0 when this MOV is that copy.
 * A temporary may hold the uniform first. */
static int match_fill_mov(const struct tgsi_full_instruction *insn,
                          int *temp_file, int *temp_index,
                          struct opengpu_shader *shader, const int *sem_out)
{
    const struct tgsi_dst_register *dst = &insn->Dst[0].Register;
    const struct tgsi_src_register *src = &insn->Src[0].Register;
    int from_const;

    if (insn->Instruction.Opcode != TGSI_OPCODE_MOV ||
        insn->Instruction.Saturate || insn->Instruction.NumDstRegs != 1 ||
        insn->Instruction.NumSrcRegs != 1 || dst->Indirect ||
        dst->WriteMask != TGSI_WRITEMASK_XYZW)
        return -1;
    from_const = const_column(&insn->Src[0], 0);
    if (!from_const) {
        if (src->File != TGSI_FILE_TEMPORARY || src->Indirect ||
            src->Index < 0 || src->Index >= (int)OPENGPU_ATTRIBS ||
            temp_file[src->Index] != TEMP_CONST || !plain_swizzle(src))
            return -1;
    }
    if (dst->File == TGSI_FILE_TEMPORARY) {
        if (!from_const || dst->Index >= OPENGPU_ATTRIBS)
            return -1;
        temp_file[dst->Index] = TEMP_CONST;
        temp_index[dst->Index] = 0;
        return 0;
    }
    if (dst->File != TGSI_FILE_OUTPUT || dst->Index >= OPENGPU_ATTRIBS ||
        sem_out[dst->Index] < 0 ||
        !color_semantic((unsigned)sem_out[dst->Index]) ||
        shader->color_const || shader->color_src >= 0 || shader->color_imm ||
        shader->samples || shader->modulate)
        return -1;
    shader->color_const = 1;
    shader->color_const_chan = -1;
    return 0;
}

static struct opengpu_shader *lower_fragment_alu(
    const struct pipe_shader_state *state)
{
    struct opengpu_fs_alu alu;
    struct opengpu_shader *shader;

    if (!state || state->type != PIPE_SHADER_IR_TGSI || !state->tokens)
        return NULL;
    if (opengpu_fs_emit(state->tokens, &alu))
        return NULL;
    shader = CALLOC_STRUCT(opengpu_shader);
    if (!shader)
        return NULL;
    shader->is_fs = 1;
    shader->alu = 1;
    shader->color_src = -1;
    shader->color_sem = -1;
    shader->sample_sem = -1;
    shader->pos_src = -1;
    shader->alu_words = alu.words;
    shader->alu_nconst = alu.nconst;
    shader->alu_nimm = alu.nimm;
    shader->alu_patch_n = alu.patch_n;
    memcpy(shader->alu_patch_at, alu.patch_at, sizeof(shader->alu_patch_at));
    memcpy(shader->alu_patch_src, alu.patch_src, sizeof(shader->alu_patch_src));
    if (alu.samples) {
        shader->samples = 1;
        shader->sample_sem = alu.sample_sem;
        shader->sample_sem_index = alu.sample_sem_index;
    }
    memcpy(shader->alu_code, alu.code, alu.words * sizeof(uint32_t));
    memcpy(shader->alu_imm, alu.imm, alu.nimm * sizeof(float));
    return shader;
}

static struct opengpu_shader *lower_vertex_alu(
    const struct pipe_shader_state *state)
{
    struct opengpu_vs_alu alu;
    struct opengpu_shader *shader;

    if (!state || state->type != PIPE_SHADER_IR_TGSI || !state->tokens)
        return NULL;
    if (opengpu_vs_emit(state->tokens, &alu))
        return NULL;
    shader = CALLOC_STRUCT(opengpu_shader);
    if (!shader)
        return NULL;
    shader->alu = 1;
    shader->color_src = -1;
    shader->color_sem = -1;
    shader->sample_sem = -1;
    shader->pos_src = alu.pos_src;
    shader->nlink = 1;
    shader->link[0].semantic = alu.color_sem;
    shader->link[0].index = alu.color_sem_index;
    shader->link[0].src = alu.color_src;
    shader->alu_words = alu.words;
    shader->alu_nconst = 1;
    memcpy(shader->alu_code, alu.code, alu.words * sizeof(uint32_t));
    return shader;
}

/* Record which input feeds gl_Position and which feeds the colour. Anything
 * other than MOV/END, a mat4 multiply, or a write the fixed vertex format
 * cannot carry, fails. */
static struct opengpu_shader *lower_shader(const struct pipe_shader_state *state,
                                           int want_fs)
{
    struct tgsi_parse_context parse;
    struct opengpu_shader *shader;
    int sem_in[OPENGPU_ATTRIBS];
    int sem_out[OPENGPU_ATTRIBS];
    int sem_in_index[OPENGPU_ATTRIBS];
    int sem_out_index[OPENGPU_ATTRIBS];
    int temp_file[OPENGPU_ATTRIBS];
    int temp_index[OPENGPU_ATTRIBS];
    float imm[4];
    int nimm = 0, saw_end = 0, i;
    int mvp_used = 0, mvp_temp = -1, mvp_in = -1, mvp_base = -1;
    int chain_temp = -1, chain_attr = -1;
    int saw_modulate = 0;
    int sprite_temp = -1, sprite_in = -1, sprite_xy = 0, sprite_w = 0;

    if (!state || state->type != PIPE_SHADER_IR_TGSI || !state->tokens)
        return NULL;
    if (tgsi_get_processor_type(state->tokens) !=
        (want_fs ? PIPE_SHADER_FRAGMENT : PIPE_SHADER_VERTEX))
        return NULL;
    if (tgsi_parse_init(&parse, state->tokens) != TGSI_PARSE_OK)
        return NULL;

    for (i = 0; i < (int)OPENGPU_ATTRIBS; i++) {
        sem_in[i] = sem_out[i] = -1;
        sem_in_index[i] = sem_out_index[i] = 0;
        temp_file[i] = -1;
        temp_index[i] = -1;
    }
    shader = CALLOC_STRUCT(opengpu_shader);
    if (!shader) {
        tgsi_parse_free(&parse);
        return NULL;
    }
    shader->is_fs = want_fs;
    shader->pos_src = -1;
    shader->color_src = -1;
    shader->color_sem = -1;
    shader->sample_sem = -1;
    shader->color_const_chan = -1;

    while (!tgsi_parse_end_of_tokens(&parse)) {
        const struct tgsi_full_instruction *insn;
        const struct tgsi_full_declaration *decl;
        unsigned file, index, sem;

        tgsi_parse_token(&parse);
        switch (parse.FullToken.Token.Type) {
        case TGSI_TOKEN_TYPE_DECLARATION:
            decl = &parse.FullToken.FullDeclaration;
            file = decl->Declaration.File;
            if (file == TGSI_FILE_TEMPORARY || file == TGSI_FILE_CONSTANT ||
                file == TGSI_FILE_CONSTBUF || file == TGSI_FILE_SYSTEM_VALUE ||
                file == TGSI_FILE_ADDRESS || file == TGSI_FILE_NULL ||
                file == TGSI_FILE_SAMPLER || file == TGSI_FILE_SAMPLER_VIEW)
                break;
            if (decl->Range.First != decl->Range.Last ||
                decl->Range.First >= OPENGPU_ATTRIBS)
                goto fail;
            index = decl->Range.First;
            if (file != TGSI_FILE_INPUT && file != TGSI_FILE_OUTPUT)
                goto fail;
            /* nir_to_tgsi emits DCL IN[n] with no semantic. n is the
             * attribute slot from glBindAttribLocation. */
            if (file == TGSI_FILE_INPUT && !decl->Declaration.Semantic) {
                if (want_fs)
                    goto fail;
                sem_in[index] = TGSI_SEMANTIC_GENERIC;
                break;
            }
            if (!decl->Declaration.Semantic)
                goto fail;
            sem = decl->Semantic.Name;
            if (file == TGSI_FILE_INPUT) {
                sem_in[index] = (int)sem;
                sem_in_index[index] = (int)decl->Semantic.Index;
            } else {
                sem_out[index] = (int)sem;
                sem_out_index[index] = (int)decl->Semantic.Index;
            }
            break;
        case TGSI_TOKEN_TYPE_IMMEDIATE:
            if (nimm || parse.FullToken.FullImmediate.Immediate.NrTokens < 5)
                goto fail;
            for (i = 0; i < 4; i++)
                imm[i] = parse.FullToken.FullImmediate.u[i].Float;
            nimm = 1;
            break;
        case TGSI_TOKEN_TYPE_INSTRUCTION:
            insn = &parse.FullToken.FullInstruction;
            if (insn->Instruction.Opcode == TGSI_OPCODE_END) {
                saw_end = 1;
                break;
            }
            if (!want_fs &&
                (insn->Instruction.Opcode == TGSI_OPCODE_MUL ||
                 insn->Instruction.Opcode == TGSI_OPCODE_MAD)) {
                if (shader->mvp && mvp_used == 0xf &&
                    !match_vs_opacity(insn, shader, sem_in, sem_out,
                                      sem_out_index))
                    break;
                if (!match_const_position(insn, &mvp_used, &mvp_temp,
                                          shader, sem_out)) {
                    temp_file[mvp_temp] = TEMP_MVP;
                    temp_index[mvp_temp] = 0;
                    break;
                }
                if (!match_mvp(insn, &mvp_used, &mvp_temp, &mvp_in, &mvp_base,
                               chain_temp, chain_attr, shader, sem_out)) {
                    temp_file[mvp_temp] = TEMP_MVP;
                    temp_index[mvp_temp] = mvp_in;
                    /* The first mat4 finished in a temporary. The next
                     * one multiplies that result and uses the other
                     * constant block. */
                    if (!shader->mvp && mvp_used == 0xf && chain_temp < 0) {
                        chain_attr = mvp_in;
                        chain_temp = mvp_temp;
                        mvp_base = mvp_base == 0 ? 4 : 0;
                        mvp_used = 0;
                        mvp_temp = -1;
                        mvp_in = -1;
                    }
                    break;
                }
                if (!match_sprite_mad(insn, &sprite_temp, &sprite_in,
                                      &sprite_xy, &sprite_w, shader, sem_out))
                    break;
                goto fail;
            }
            if (insn->Instruction.Opcode == TGSI_OPCODE_TEX) {
                unsigned src_file, src;
                int src_index;

                if (!want_fs || shader->samples || insn->Instruction.Saturate ||
                    insn->Instruction.NumDstRegs != 1 ||
                    insn->Instruction.NumSrcRegs < 1 ||
                    insn->Texture.Texture != TGSI_TEXTURE_2D)
                    goto fail;
                if (insn->Instruction.NumSrcRegs >= 2 &&
                    ((insn->Src[1].Register.File != TGSI_FILE_SAMPLER &&
                      insn->Src[1].Register.File != TGSI_FILE_SAMPLER_VIEW) ||
                     insn->Src[1].Register.Index != 0))
                    goto fail;
                if (insn->Dst[0].Register.WriteMask != TGSI_WRITEMASK_XYZW ||
                    insn->Dst[0].Register.Indirect || !xy_swizzle(&insn->Src[0].Register))
                    goto fail;
                src_file = insn->Src[0].Register.File;
                src_index = insn->Src[0].Register.Index;
                if (src_file == TGSI_FILE_TEMPORARY) {
                    if (src_index < 0 || src_index >= (int)OPENGPU_ATTRIBS ||
                        temp_file[src_index] < 0)
                        goto fail;
                    src_file = (unsigned)temp_file[src_index];
                    src_index = temp_index[src_index];
                }
                if (src_file != TGSI_FILE_INPUT)
                    goto fail;
                src = (unsigned)src_index;
                if (src >= OPENGPU_ATTRIBS || sem_in[src] < 0)
                    goto fail;
                index = (unsigned)insn->Dst[0].Register.Index;
                if (index >= OPENGPU_ATTRIBS)
                    goto fail;
                if (insn->Dst[0].Register.File == TGSI_FILE_TEMPORARY) {
                    temp_file[index] = TEMP_SAMPLE;
                    temp_index[index] = 0;
                } else if (insn->Dst[0].Register.File != TGSI_FILE_OUTPUT ||
                           sem_out[index] < 0 ||
                           !color_semantic((unsigned)sem_out[index])) {
                    goto fail;
                }
                shader->samples = 1;
                shader->sample_sem = sem_in[src];
                shader->sample_sem_index = sem_in_index[src];
                break;
            }
            /* GtkGLArea emits texture2D() followed by a uniform-controlled
             * BGRA swizzle. Keep this on the sampler path: the generic ALU
             * emitter intentionally has no texture instruction. */
            if (want_fs && insn->Instruction.Opcode == TGSI_OPCODE_SEQ) {
                if (insn->Instruction.NumDstRegs != 1 ||
                    insn->Instruction.NumSrcRegs != 2 ||
                    insn->Dst[0].Register.File != TGSI_FILE_TEMPORARY ||
                    insn->Dst[0].Register.Index >= OPENGPU_ATTRIBS ||
                    !const_scalar(&insn->Src[0], 0, 0) ||
                    insn->Src[1].Register.File != TGSI_FILE_IMMEDIATE ||
                    insn->Src[1].Register.Index != 0 ||
                    !broadcast_swizzle(&insn->Src[1].Register,
                                       TGSI_SWIZZLE_X))
                    goto fail;
                break;
            }
            if (want_fs && insn->Instruction.Opcode == TGSI_OPCODE_CMP) {
                if (!shader->samples || insn->Instruction.NumDstRegs != 1 ||
                    insn->Instruction.NumSrcRegs != 3 ||
                    insn->Dst[0].Register.File != TGSI_FILE_OUTPUT ||
                    insn->Dst[0].Register.Index >= OPENGPU_ATTRIBS ||
                    sem_out[insn->Dst[0].Register.Index] < 0 ||
                    !color_semantic((unsigned)sem_out[insn->Dst[0].Register.Index]) ||
                    insn->Src[0].Register.File != TGSI_FILE_TEMPORARY ||
                    insn->Src[1].Register.File != TGSI_FILE_TEMPORARY ||
                    insn->Src[2].Register.File != TGSI_FILE_TEMPORARY ||
                    insn->Src[1].Register.Index != insn->Src[2].Register.Index ||
                    insn->Src[1].Register.SwizzleX != TGSI_SWIZZLE_Z ||
                    insn->Src[1].Register.SwizzleY != TGSI_SWIZZLE_Y ||
                    insn->Src[1].Register.SwizzleZ != TGSI_SWIZZLE_X ||
                    insn->Src[1].Register.SwizzleW != TGSI_SWIZZLE_W ||
                    !plain_swizzle(&insn->Src[2].Register))
                    goto fail;
                shader->sample_swizzle = 1;
                break;
            }
            /* gl_FragColor = texture2D(tex, uv) * colour. One source is the
             * sample temporary. The other is a colour varying, CONST[0][0],
             * or one channel of that constant replicated across RGBA. */
            if (want_fs && insn->Instruction.Opcode == TGSI_OPCODE_MUL) {
                int sample_src = -1, color_src = -1, color_const = 0, which;
                int const_chan = -1;

                if (saw_modulate && !shader->modulate) {
                    if (!match_shade_mul(insn, temp_file, shader, sem_out) ||
                        !match_wash_mul(insn, temp_file, shader, sem_out))
                        break;
                    goto fail;
                }
                if (!match_fade_mul(insn, shader, sem_in, sem_in_index, sem_out))
                    break;
                if (shader->modulate || saw_modulate ||
                    insn->Instruction.Saturate ||
                    insn->Instruction.NumDstRegs != 1 ||
                    insn->Instruction.NumSrcRegs != 2 ||
                    insn->Dst[0].Register.Indirect ||
                    insn->Dst[0].Register.WriteMask != TGSI_WRITEMASK_XYZW)
                    goto fail;
                for (which = 0; which < 2; which++) {
                    unsigned src_file = insn->Src[which].Register.File;
                    int src_index = insn->Src[which].Register.Index;
                    unsigned chan;

                    if (src_file == TGSI_FILE_CONSTANT) {
                        if (color_const || color_src >= 0)
                            goto fail;
                        if (const_column(&insn->Src[which], 0)) {
                            color_const = 1;
                            const_chan = -1;
                            continue;
                        }
                        for (chan = 0; chan < 4; chan++) {
                            if (const_scalar(&insn->Src[which], 0, chan)) {
                                color_const = 1;
                                const_chan = (int)chan;
                                break;
                            }
                        }
                        if (!color_const)
                            goto fail;
                        continue;
                    }
                    if (!plain_swizzle(&insn->Src[which].Register))
                        goto fail;
                    if (src_file == TGSI_FILE_TEMPORARY) {
                        if (src_index < 0 || src_index >= (int)OPENGPU_ATTRIBS)
                            goto fail;
                        if (temp_file[src_index] == TEMP_SAMPLE) {
                            if (sample_src >= 0)
                                goto fail;
                            sample_src = src_index;
                            continue;
                        }
                        if (temp_file[src_index] < 0)
                            goto fail;
                        src_file = (unsigned)temp_file[src_index];
                        src_index = temp_index[src_index];
                    }
                    if (src_file != TGSI_FILE_INPUT || src_index < 0 ||
                        src_index >= (int)OPENGPU_ATTRIBS ||
                        sem_in[src_index] < 0 ||
                        !color_semantic((unsigned)sem_in[src_index]))
                        goto fail;
                    if (color_src >= 0 || color_const)
                        goto fail;
                    color_src = src_index;
                }
                if (sample_src < 0 || (color_src < 0 && !color_const))
                    goto fail;
                index = (unsigned)insn->Dst[0].Register.Index;
                if (index >= OPENGPU_ATTRIBS)
                    goto fail;
                if (color_const) {
                    shader->color_const = 1;
                    shader->color_const_chan = const_chan;
                } else {
                    shader->color_sem = sem_in[color_src];
                    shader->color_sem_index = sem_in_index[color_src];
                }
                saw_modulate = 1;
                if (insn->Dst[0].Register.File == TGSI_FILE_TEMPORARY) {
                    temp_file[index] = TEMP_MODULATE;
                    temp_index[index] = color_src;
                    break;
                }
                if (insn->Dst[0].Register.File != TGSI_FILE_OUTPUT ||
                    sem_out[index] < 0 ||
                    !color_semantic((unsigned)sem_out[index]))
                    goto fail;
                shader->modulate = 1;
                break;
            }
            if (want_fs && insn->Instruction.Opcode == TGSI_OPCODE_MOV &&
                insn->Instruction.NumSrcRegs == 1 &&
                (insn->Src[0].Register.File == TGSI_FILE_CONSTANT ||
                 (insn->Src[0].Register.File == TGSI_FILE_TEMPORARY &&
                  insn->Src[0].Register.Index >= 0 &&
                  insn->Src[0].Register.Index < (int)OPENGPU_ATTRIBS &&
                  temp_file[insn->Src[0].Register.Index] == TEMP_CONST))) {
                if (match_fill_mov(insn, temp_file, temp_index, shader, sem_out))
                    goto fail;
                break;
            }
            /* NIR/TGSI commonly materializes texture2D() as a sample
             * temporary followed by a self-copy of RGB and an explicit
             * alpha write:
             *
             *   TEX TEMP[0], ...
             *   MOV TEMP[0].xyz, TEMP[0]
             *   MOV TEMP[0].w, IMM[0].xxxx
             *
             * The RGB self-copy is a no-op. The alpha write must execute on
             * the fragment core before any modulation.
             */
            if (want_fs && insn->Instruction.Opcode == TGSI_OPCODE_MOV &&
                !insn->Instruction.Saturate &&
                insn->Instruction.NumDstRegs == 1 &&
                insn->Instruction.NumSrcRegs == 1 &&
                !insn->Dst[0].Register.Indirect &&
                insn->Dst[0].Register.File == TGSI_FILE_TEMPORARY &&
                insn->Dst[0].Register.Index >= 0 &&
                insn->Dst[0].Register.Index < (int)OPENGPU_ATTRIBS &&
                temp_file[insn->Dst[0].Register.Index] == TEMP_SAMPLE) {
                unsigned dst_mask = insn->Dst[0].Register.WriteMask;
                const struct tgsi_full_src_register *src = &insn->Src[0];

                if (src->Register.File == TGSI_FILE_TEMPORARY &&
                    src->Register.Index == insn->Dst[0].Register.Index &&
                    dst_mask == TGSI_WRITEMASK_XYZ &&
                    identity_swizzle(&src->Register))
                    break;
                if (src->Register.File == TGSI_FILE_IMMEDIATE &&
                    dst_mask == TGSI_WRITEMASK_W && nimm &&
                    src->Register.Index == 0 &&
                    !saw_modulate &&
                    broadcast_swizzle(&src->Register, TGSI_SWIZZLE_X) &&
                    imm[0] == 1.0f) {
                    shader->sample_alpha_one = 1;
                    break;
                }
            }
            if (insn->Instruction.Opcode != TGSI_OPCODE_MOV ||
                insn->Instruction.Saturate || insn->Instruction.NumDstRegs != 1 ||
                insn->Instruction.NumSrcRegs != 1)
                goto fail;
            if ((insn->Dst[0].Register.File != TGSI_FILE_OUTPUT &&
                 insn->Dst[0].Register.File != TGSI_FILE_TEMPORARY) ||
                insn->Dst[0].Register.Indirect)
                goto fail;
            if (insn->Dst[0].Register.File == TGSI_FILE_OUTPUT &&
                insn->Dst[0].Register.Index < OPENGPU_ATTRIBS &&
                sem_out[insn->Dst[0].Register.Index] >= 0 &&
                ignored_output((unsigned)sem_out[insn->Dst[0].Register.Index]))
                break;
            /* A vec2 varying is MOV OUT.xy, IN.xyxx. X and Y still come from
             * the attribute; the rasterizer only interpolates those two. */
            if (insn->Dst[0].Register.WriteMask != TGSI_WRITEMASK_XYZW ||
                !identity_swizzle(&insn->Src[0].Register)) {
                int sem = -1;
                int position_zw_imm = 0;

                if (insn->Dst[0].Register.File == TGSI_FILE_OUTPUT &&
                    insn->Dst[0].Register.Index < OPENGPU_ATTRIBS)
                    sem = sem_out[insn->Dst[0].Register.Index];
                position_zw_imm = sem == TGSI_SEMANTIC_POSITION &&
                    insn->Dst[0].Register.WriteMask == TGSI_WRITEMASK_ZW &&
                    insn->Src[0].Register.File == TGSI_FILE_IMMEDIATE &&
                    insn->Src[0].Register.Index == 0 && nimm &&
                    !insn->Src[0].Register.Indirect &&
                    insn->Src[0].Register.SwizzleX == TGSI_SWIZZLE_X &&
                    insn->Src[0].Register.SwizzleY == TGSI_SWIZZLE_Y &&
                    insn->Src[0].Register.SwizzleZ == TGSI_SWIZZLE_X &&
                    insn->Src[0].Register.SwizzleW == TGSI_SWIZZLE_Y;
                if (sem < 0 ||
                    (sem == TGSI_SEMANTIC_POSITION &&
                     !position_zw_imm &&
                     insn->Dst[0].Register.WriteMask != TGSI_WRITEMASK_XY) ||
                    (sem != TGSI_SEMANTIC_POSITION &&
                     (insn->Dst[0].Register.WriteMask & TGSI_WRITEMASK_XY) !=
                         TGSI_WRITEMASK_XY) ||
                    (!position_zw_imm && !xy_swizzle(&insn->Src[0].Register)))
                    goto fail;
                if (position_zw_imm)
                    break;
            }
            index = (unsigned)insn->Dst[0].Register.Index;
            if (index >= OPENGPU_ATTRIBS)
                goto fail;
            if (insn->Dst[0].Register.File == TGSI_FILE_TEMPORARY) {
                unsigned src_file = insn->Src[0].Register.File;
                int src_index = insn->Src[0].Register.Index;

                if (src_file == TGSI_FILE_TEMPORARY) {
                    if (src_index < 0 || src_index >= (int)OPENGPU_ATTRIBS)
                        goto fail;
                    if (temp_file[src_index] == TEMP_SAMPLE) {
                        temp_file[index] = TEMP_SAMPLE;
                        break;
                    }
                    if (temp_file[src_index] < 0)
                        goto fail;
                    src_file = (unsigned)temp_file[src_index];
                    src_index = temp_index[src_index];
                }
                if (src_file != TGSI_FILE_INPUT && src_file != TGSI_FILE_IMMEDIATE)
                    goto fail;
                temp_file[index] = (int)src_file;
                temp_index[index] = src_index;
                break;
            }
            if (sem_out[index] < 0)
                goto fail;
            sem = (unsigned)sem_out[index];
            {
                unsigned src_file = insn->Src[0].Register.File;
                int src_index = insn->Src[0].Register.Index;

                if (src_file == TGSI_FILE_TEMPORARY) {
                    if (src_index < 0 || src_index >= (int)OPENGPU_ATTRIBS)
                        goto fail;
                    if (temp_file[src_index] == TEMP_MVP) {
                        if (want_fs || sem != TGSI_SEMANTIC_POSITION ||
                            shader->mvp || mvp_used != 0xf)
                            goto fail;
                        shader->mvp = 1;
                        shader->pos_src = mvp_in;
                        break;
                    }
                    if (temp_file[src_index] == TEMP_SAMPLE) {
                        if (!want_fs || !color_semantic(sem))
                            goto fail;
                        break;
                    }
                    if (temp_file[src_index] == TEMP_MODULATE) {
                        if (!want_fs || !color_semantic(sem))
                            goto fail;
                        shader->modulate = 1;
                        break;
                    }
                    if (temp_file[src_index] < 0)
                        goto fail;
                    src_file = (unsigned)temp_file[src_index];
                    src_index = temp_index[src_index];
                }
                if (src_file == TGSI_FILE_IMMEDIATE) {
                    if (!nimm || src_index != 0)
                        goto fail;
                    if (!want_fs) {
                        if (add_link(shader, (int)sem, sem_out_index[index],
                                     -1, 1, imm))
                            goto fail;
                    } else {
                        if (!color_semantic(sem))
                            goto fail;
                        shader->color_imm = 1;
                        memcpy(shader->color, imm, sizeof(shader->color));
                    }
                } else if (src_file == TGSI_FILE_INPUT) {
                    unsigned src = (unsigned)src_index;

                    if (src >= OPENGPU_ATTRIBS || sem_in[src] < 0)
                        goto fail;
                    if (!want_fs && sem == TGSI_SEMANTIC_POSITION) {
                        if (shader->pos_src >= 0)
                            goto fail;
                        shader->pos_src = (int)src;
                    } else if (!want_fs) {
                        if (add_link(shader, (int)sem, sem_out_index[index],
                                     (int)src, 0, NULL))
                            goto fail;
                    } else if (color_semantic(sem)) {
                        if (shader->color_src >= 0 || shader->color_imm)
                            goto fail;
                        shader->color_src = (int)src;
                        shader->color_sem = sem_in[src];
                        shader->color_sem_index = sem_in_index[src];
                    } else {
                        goto fail;
                    }
                } else {
                    goto fail;
                }
            }
            break;
        case TGSI_TOKEN_TYPE_PROPERTY:
            break;
        default:
            goto fail;
        }
    }
    tgsi_parse_free(&parse);
    if (!saw_end ||
        (want_fs && !shader->samples && shader->color_src < 0 &&
         !shader->color_imm && !shader->color_const) ||
        (want_fs && shader->samples && shader->sample_sem < 0) ||
        (!want_fs && shader->pos_src < 0 && !shader->const_position) ||
        (mvp_used != 0 && !shader->mvp) ||
        (saw_modulate && !shader->modulate) ||
        ((sprite_xy || sprite_w) &&
         (!shader->mvp || sprite_xy != 0x3 || !sprite_w))) {
        FREE(shader);
        return want_fs ? lower_fragment_alu(state) : lower_vertex_alu(state);
    }
    return shader;
fail:
    tgsi_parse_free(&parse);
    FREE(shader);
    return want_fs ? lower_fragment_alu(state) : lower_vertex_alu(state);
}

int opengpu_fragment_lower_kind(const void *tokens, uint32_t *code,
                                unsigned capacity, unsigned *words)
{
    struct pipe_shader_state state;
    struct opengpu_shader *shader;

    if (!tokens || !words)
        return -1;
    memset(&state, 0, sizeof(state));
    state.type = PIPE_SHADER_IR_TGSI;
    state.tokens = tokens;
    shader = lower_shader(&state, 1);
    if (!shader)
        return -1;
    if (!shader->alu) {
        FREE(shader);
        return 1;
    }
    if (!code || shader->alu_words > capacity) {
        FREE(shader);
        return -1;
    }
    memcpy(code, shader->alu_code, shader->alu_words * sizeof(uint32_t));
    *words = shader->alu_words;
    FREE(shader);
    return 0;
}

int opengpu_vertex_lower_kind(const void *tokens, uint32_t *code,
                              unsigned capacity, unsigned *words)
{
    struct pipe_shader_state state;
    struct opengpu_shader *shader;

    if (!tokens || !words)
        return -1;
    memset(&state, 0, sizeof(state));
    state.type = PIPE_SHADER_IR_TGSI;
    state.tokens = tokens;
    shader = lower_shader(&state, 0);
    if (!shader)
        return -1;
    if (!shader->alu) {
        int kind = shader->const_position ? 2 : 1;

        FREE(shader);
        return kind;
    }
    if (!code || shader->alu_words > capacity) {
        FREE(shader);
        return -1;
    }
    memcpy(code, shader->alu_code, shader->alu_words * sizeof(uint32_t));
    *words = shader->alu_words;
    FREE(shader);
    return 0;
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static struct opengpu_joint_feedback_target *joint_feedback_target(struct pipe_stream_output_target *target)
{
    return (struct opengpu_joint_feedback_target *)target;
}

static int joint_feedback_control(struct opengpu_context *ctx, struct drm_opengpu_joint_feedback *request)
{
    request->version = OPENGPU_JOINT_FEEDBACK_VERSION;
    request->context_id = opengpu_gallium_context_id(&ctx->base);
    const int fd = pipe_opengpu_screen_fd(opengpu_screen_gpu(ctx->base.screen));
    return opengpu_joint_feedback_control(fd, request);
}

static int joint_feedback_transition(struct opengpu_context *ctx, struct opengpu_joint_capture *capture,
    unsigned operation, unsigned state)
{
    struct drm_opengpu_joint_feedback request = {.operation = operation, .feedback_id = capture->id};
    if (joint_feedback_control(ctx, &request))
        return -1;
    capture->state = state;
    return 0;
}

static void joint_feedback_remove(struct opengpu_context *ctx, struct opengpu_joint_capture **link)
{
    struct opengpu_joint_capture *capture = *link;
    *link = capture->next;
    if (ctx->joint_capture == capture)
        ctx->joint_capture = NULL;
    for (unsigned i = 0; i < capture->buffers; i++) {
        struct opengpu_joint_feedback_target *target = joint_feedback_target(capture->targets[i]);
        if (target->checkpoint == capture)
            target->checkpoint = NULL;
    }
    int saved = errno;
    if (joint_feedback_transition(ctx, capture, OPENGPU_JOINT_FEEDBACK_DESTROY, OPENGPU_JOINT_FEEDBACK_IDLE))
        gpu_failed("joint feedback object destruction");
    errno = saved;
    FREE(capture);
}

static int joint_feedback_checkpoint(struct opengpu_context *ctx, struct opengpu_joint_capture *capture)
{
    struct drm_opengpu_joint_feedback query = {
        .operation = OPENGPU_JOINT_FEEDBACK_QUERY, .feedback_id = capture->id,
    };
    if (joint_feedback_control(ctx, &query))
        return -1;
    if (query.primitives < capture->primitives) {
        errno = EIO;
        return -1;
    }
    for (unsigned i = 0; i < capture->buffers; i++) {
        const struct pipe_stream_output_target *target = capture->targets[i];
        if (query.offsets[i] > target->buffer_size - capture->starts[i]) {
            errno = EIO;
            return -1;
        }
    }
    for (unsigned i = 0; i < capture->buffers; i++)
        joint_feedback_target(capture->targets[i])->offset = capture->starts[i] + query.offsets[i];
    struct pipe_query *active = ctx->active_feedback_query;
    if (active && active->recording && !active->failed)
        active->value += MIN2(query.primitives - capture->primitives, UINT64_MAX - active->value);
    capture->primitives = query.primitives;
    return 0;
}

static int pause_joint_feedback_capture(struct opengpu_context *ctx)
{
    struct opengpu_joint_capture *capture = ctx->joint_capture;
    if (!capture)
        return 0;
    if (capture->state == OPENGPU_JOINT_FEEDBACK_ACTIVE &&
        joint_feedback_transition(ctx, capture, OPENGPU_JOINT_FEEDBACK_PAUSE, OPENGPU_JOINT_FEEDBACK_PAUSED)) {
        /* END can retire a drained failed draw and preserve the old cursor. */
        if (errno == ETIME || errno == ETIMEDOUT || errno == EINTR ||
            joint_feedback_transition(ctx, capture, OPENGPU_JOINT_FEEDBACK_END, OPENGPU_JOINT_FEEDBACK_IDLE))
            return -1;
        capture->failed = true;
    } else if (joint_feedback_checkpoint(ctx, capture)) {
        return -1;
    }
    ctx->joint_capture = NULL;
    return 0;
}

static struct pipe_stream_output_target *create_joint_feedback_target(struct pipe_context *pipe,
    struct pipe_resource *buffer, unsigned offset, unsigned bytes)
{
    if (!buffer || buffer->screen != pipe->screen || buffer->target != PIPE_BUFFER ||
        (offset & 3) || (bytes & 3) || !bytes || offset > buffer->width0 || bytes > buffer->width0 - offset) {
        errno = EINVAL;
        return NULL;
    }
    struct opengpu_joint_feedback_target *target = CALLOC_STRUCT(opengpu_joint_feedback_target);
    if (!target)
        return NULL;
    target->base.context = pipe;
    target->base.reference.count = 1;
    target->base.buffer_offset = offset;
    target->base.buffer_size = bytes;
    pipe_resource_reference(&target->base.buffer, buffer);
    return &target->base;
}

static void destroy_joint_feedback_target(struct pipe_context *pipe, struct pipe_stream_output_target *target)
{
    struct opengpu_context *ctx = octx(pipe);
    struct opengpu_joint_capture **link = &ctx->joint_captures;
    while (*link) {
        struct opengpu_joint_capture *capture = *link;
        bool found = false;
        for (unsigned i = 0; i < capture->buffers; i++)
            found |= capture->targets[i] == target;
        if (found)
            joint_feedback_remove(ctx, link);
        else
            link = &capture->next;
    }
    pipe_resource_reference(&target->buffer, NULL);
    FREE(joint_feedback_target(target));
}

static uint32_t joint_feedback_target_offset(struct pipe_stream_output_target *target)
{
    return joint_feedback_target(target)->offset;
}

static void set_joint_feedback_targets(struct pipe_context *pipe, unsigned count,
    struct pipe_stream_output_target **targets, const unsigned *offsets)
{
    struct opengpu_context *ctx = octx(pipe);
    if (count > ARRAY_SIZE(ctx->joint_targets) || (count && (!targets || !offsets)))
        goto invalid;
    for (unsigned i = 0; i < count; i++)
        if (targets[i] && (targets[i]->context != pipe ||
            (offsets[i] != UINT_MAX && ((offsets[i] & 3) || offsets[i] >= targets[i]->buffer_size))))
            goto invalid;
    if (pause_joint_feedback_capture(ctx))
        goto fail;
    /* Retain the new binding before dropping any of the previous slots. */
    struct pipe_stream_output_target *next[PIPE_MAX_SO_BUFFERS] = {0};
    for (unsigned i = 0; i < count; i++) {
        pipe_so_target_reference(&next[i], targets[i]);
        if (next[i] && offsets[i] != UINT_MAX) {
            struct opengpu_joint_feedback_target *target = joint_feedback_target(next[i]);
            target->offset = offsets[i];
            target->checkpoint = NULL;
        }
    }
    for (unsigned i = 0; i < ARRAY_SIZE(next); i++) {
        pipe_so_target_reference(&ctx->joint_targets[i], NULL);
        ctx->joint_targets[i] = next[i];
    }
    ctx->joint_target_count = count;
    ctx->joint_feedback_error = 0;
    return;
invalid:
    errno = EINVAL;
fail:
    ctx->joint_feedback_error = errno;
    feedback_query_failed(ctx);
    gpu_failed("joint feedback target binding");
}

static struct opengpu_joint_capture **joint_feedback_slot(struct opengpu_context *ctx,
    const struct opengpu_native_five_stage *stage, const struct drm_opengpu_native_program_view *program,
    unsigned kind, unsigned buffers)
{
    struct opengpu_joint_capture **link = &ctx->joint_captures;
    while (*link) {
        struct opengpu_joint_capture *capture = *link;
        if (capture->stage == stage && capture->kind == kind && capture->buffers == buffers &&
            !memcmp(&capture->program, program, sizeof(*program)) &&
            !memcmp(capture->targets, ctx->joint_targets, buffers * sizeof(capture->targets[0])))
            break;
        link = &capture->next;
    }
    return link;
}

static struct opengpu_joint_capture *create_joint_feedback_capture(struct opengpu_context *ctx,
    const struct opengpu_native_five_stage *stage, const struct opengpu_native_five_feedback *feedback,
    const struct drm_opengpu_native_program_view *program, unsigned kind)
{
    struct pipe_opengpu_screen *screen = opengpu_screen_gpu(ctx->base.screen);
    struct drm_opengpu_joint_feedback_layout layout = {
        .program = *program, .kind = kind,
        .buffers = feedback->buffers,
        .flags = feedback->buffers == 1 ? OPENGPU_JOINT_FEEDBACK_INTERLEAVED : 0,
    };
    memcpy(layout.components, feedback->components, sizeof(layout.components));
    memcpy(layout.selectors, feedback->selectors, sizeof(layout.selectors));
    struct opengpu_joint_capture *capture = CALLOC_STRUCT(opengpu_joint_capture);
    if (!capture)
        return NULL;
    capture->stage = stage;
    capture->program = *program;
    capture->kind = kind;
    capture->buffers = feedback->buffers;
    for (unsigned i = 0; i < capture->buffers; i++) {
        struct pipe_stream_output_target *target = ctx->joint_targets[i];
        unsigned start = joint_feedback_target(target)->offset;
        const struct pipe_opengpu_uniform_view view = {
            opengpu_resource(target->buffer)->gpu, (uint64_t)target->buffer_offset + start,
            target->buffer_size - start,
        };
        if (pipe_opengpu_native_source_view(screen, &view, &layout.targets[i]))
            goto fail;
        capture->targets[i] = target;
        capture->starts[i] = start;
    }
    struct drm_opengpu_joint_feedback request = {
        .operation = OPENGPU_JOINT_FEEDBACK_CREATE, .layout = (uintptr_t)&layout,
    };
    if (joint_feedback_control(ctx, &request))
        goto fail;
    if (!request.feedback_id) {
        errno = EIO;
        goto fail;
    }
    capture->id = request.feedback_id;
    return capture;
fail:
    FREE(capture);
    return NULL;
}

static int prepare_joint_feedback_capture(struct opengpu_context *ctx,
    const struct opengpu_native_five_stage *stage, const struct opengpu_native_five_feedback *feedback,
    const struct drm_opengpu_native_program_view *program, unsigned kind)
{
    const unsigned buffers = feedback->buffers;
    if (!buffers || buffers > ctx->joint_target_count) {
        errno = ENOTSUP;
        return -1;
    }
    for (unsigned i = 0; i < buffers; i++)
        if (!ctx->joint_targets[i]) {
            errno = EINVAL;
            return -1;
        }
    struct opengpu_joint_capture **slot = joint_feedback_slot(ctx, stage, program, kind, buffers);
    struct opengpu_joint_capture *capture = *slot;
    if (ctx->joint_capture != capture && pause_joint_feedback_capture(ctx))
        return -1;
    if (capture) {
        bool append = true, same_starts = true;
        for (unsigned i = 0; i < buffers; i++) {
            const struct opengpu_joint_feedback_target *target = joint_feedback_target(capture->targets[i]);
            append &= target->checkpoint == capture;
            same_starts &= capture->starts[i] == target->offset;
        }
        if (append && capture->state == OPENGPU_JOINT_FEEDBACK_PAUSED) {
            if (joint_feedback_transition(ctx, capture, OPENGPU_JOINT_FEEDBACK_RESUME, OPENGPU_JOINT_FEEDBACK_ACTIVE))
                return -1;
            ctx->joint_capture = capture;
            return 0;
        }
        if (append && capture->state == OPENGPU_JOINT_FEEDBACK_ACTIVE && ctx->joint_capture == capture)
            return 0;
        if (append && capture->failed) {
            errno = EIO;
            return -1;
        }
        if (same_starts) {
            if (capture->state != OPENGPU_JOINT_FEEDBACK_IDLE &&
                joint_feedback_transition(ctx, capture, OPENGPU_JOINT_FEEDBACK_END, OPENGPU_JOINT_FEEDBACK_IDLE))
                return -1;
        } else {
            joint_feedback_remove(ctx, slot);
            capture = NULL;
        }
    }
    if (!capture) {
        capture = create_joint_feedback_capture(ctx, stage, feedback, program, kind);
        if (!capture)
            return -1;
        capture->next = *slot;
        *slot = capture;
    }
    if (joint_feedback_transition(ctx, capture, OPENGPU_JOINT_FEEDBACK_BEGIN, OPENGPU_JOINT_FEEDBACK_ACTIVE))
        return -1;
    capture->primitives = 0;
    capture->failed = false;
    for (unsigned i = 0; i < buffers; i++)
        joint_feedback_target(capture->targets[i])->checkpoint = capture;
    ctx->joint_capture = capture;
    return 0;
}

static void release_joint_programs(struct opengpu_context *ctx)
{
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->joint_programs); ++i) {
        opengpu_native_five_program_destroy(ctx->joint_programs[i]);
        ctx->joint_programs[i] = NULL;
    }
}

static void bind_joint_stage(struct opengpu_context *ctx, enum pipe_shader_type stage,
    struct opengpu_native_five_stage *shader)
{
    if (ctx->joint_stages[stage] == shader)
        return;
    ctx->joint_stages[stage] = shader;
    release_joint_programs(ctx);
}

static void set_joint_patch_vertices(struct pipe_context *pipe, uint8_t vertices)
{
    struct opengpu_context *ctx = octx(pipe);
    if (ctx->joint_patch_vertices == vertices)
        return;
    ctx->joint_patch_vertices = vertices;
    release_joint_programs(ctx);
}

static void delete_joint_stage(struct opengpu_context *ctx, struct opengpu_native_five_stage *shader)
{
    if (!shader)
        return;
    struct opengpu_joint_capture **link = &ctx->joint_captures;
    while (*link) {
        if ((*link)->stage == shader)
            joint_feedback_remove(ctx, link);
        else
            link = &(*link)->next;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->joint_stages); i++)
        if (ctx->joint_stages[i] == shader)
            bind_joint_stage(ctx, i, NULL);
    pipe_opengpu_resource_destroy(opengpu_screen_gpu(ctx->base.screen), shader->geometry_code.resource);
    opengpu_native_five_stage_destroy(shader);
}

static void *create_joint_tcs(struct pipe_context *pipe, const struct pipe_shader_state *state)
{
    return opengpu_native_five_stage_create(pipe->screen, state, PIPE_SHADER_TESS_CTRL);
}

static void *create_joint_tes(struct pipe_context *pipe, const struct pipe_shader_state *state)
{
    return opengpu_native_five_stage_create(pipe->screen, state, PIPE_SHADER_TESS_EVAL);
}

static void *create_joint_gs(struct pipe_context *pipe, const struct pipe_shader_state *state)
{
    return opengpu_native_five_stage_create(pipe->screen, state, PIPE_SHADER_GEOMETRY);
}

static void bind_joint_tcs(struct pipe_context *pipe, void *shader)
{
    bind_joint_stage(octx(pipe), PIPE_SHADER_TESS_CTRL, shader);
}

static void bind_joint_tes(struct pipe_context *pipe, void *shader)
{
    bind_joint_stage(octx(pipe), PIPE_SHADER_TESS_EVAL, shader);
}

static void bind_joint_gs(struct pipe_context *pipe, void *shader)
{
    bind_joint_stage(octx(pipe), PIPE_SHADER_GEOMETRY, shader);
}

static void delete_joint_shader(struct pipe_context *pipe, void *shader)
{
    delete_joint_stage(octx(pipe), shader);
}

static enum opengpu_native_fragment_sample_rate joint_fragment_rate(const struct opengpu_context *ctx,
    const struct opengpu_native_fragment_reflection_v3 *fragment)
{
    const bool force_interpolation = ctx->rast.force_persample_interp;
    if (!ctx->rast.multisample || ctx->rast.rasterizer_discard ||
        (!force_interpolation && (ctx->native_min_samples <= 1 ||
                                  (fragment->static_inputs & OPENGPU_FRAGMENT_V3_SAMPLE_INPUTS))))
        return OPENGPU_FRAGMENT_RATE_FROM_SHADER;

    for (unsigned i = 0; i < ARRAY_SIZE(ctx->cbufs); ++i) {
        const struct pipe_surface *surface = ctx->cbufs[i];
        if (surface && surface->texture && surface->texture->nr_samples > 1)
            return force_interpolation ? OPENGPU_FRAGMENT_RATE_PER_SAMPLE_INTERPOLATE :
                                         OPENGPU_FRAGMENT_RATE_PER_SAMPLE;
    }
    return OPENGPU_FRAGMENT_RATE_FROM_SHADER;
}

struct opengpu_native_five_source *opengpu_native_five_context_source(struct pipe_context *pipe)
{
    if (!pipe) { errno = EINVAL; return NULL; }
    struct opengpu_context *ctx = octx(pipe);
    struct opengpu_native_five_stage *const *stages = ctx->joint_stages;
    if (!ctx->native_joint_geometry) { errno = ENOTSUP; return NULL; }
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->joint_stages); i++)
        if (!stages[i] || (!stages[i]->linked && !stages[i]->separable)) { errno = EINVAL; return NULL; }
    const struct opengpu_native_five_stage *fs = stages[PIPE_SHADER_FRAGMENT];
    const struct opengpu_native_five_stage *gs = stages[PIPE_SHADER_GEOMETRY];
    if (fs->separable && !opengpu_stage_interface_matches(&gs->interface, &fs->interface)) {
        errno = EINVAL;
        return NULL;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->joint_stages); ++i)
        if (stages[i]->separable != stages[PIPE_SHADER_FRAGMENT]->separable) { errno = EINVAL; return NULL; }
    if (stages[PIPE_SHADER_VERTEX]->next != PIPE_SHADER_TESS_CTRL ||
        stages[PIPE_SHADER_TESS_EVAL]->next != PIPE_SHADER_GEOMETRY) { errno = EINVAL; return NULL; }
    const enum opengpu_native_fragment_sample_rate rate =
        joint_fragment_rate(ctx, &stages[PIPE_SHADER_FRAGMENT]->fragment);
    struct opengpu_native_five_program **program = &ctx->joint_programs[rate];
    if (!*program) {
        struct opengpu_native_five_input input = {
            .fragment = stages[PIPE_SHADER_FRAGMENT]->fragment,
            .feedback = stages[PIPE_SHADER_GEOMETRY]->feedback,
            .maps = {
                stages[PIPE_SHADER_VERTEX]->output,
                stages[PIPE_SHADER_TESS_CTRL]->input, stages[PIPE_SHADER_TESS_CTRL]->output,
                stages[PIPE_SHADER_TESS_EVAL]->input, stages[PIPE_SHADER_TESS_EVAL]->output,
                stages[PIPE_SHADER_GEOMETRY]->input, stages[PIPE_SHADER_GEOMETRY]->output,
                stages[PIPE_SHADER_FRAGMENT]->input,
            },
        };
        for (unsigned i = 0; i < ARRAY_SIZE(ctx->joint_stages); i++) {
            input.tokens[i] = stages[i]->tokens;
            input.words[i] = stages[i]->words;
            input.textures[i] = stages[i]->textures;
        }
        *program = opengpu_native_five_compile_driver(pipe, &input, ctx->joint_patch_vertices, rate,
            &stages[PIPE_SHADER_GEOMETRY]->geometry_code);
        if (!*program)
            return NULL;
    }
    return opengpu_native_five_source_create_bound(*program);
}
#endif

static void *create_shader(struct pipe_context *pipe,
                           const struct pipe_shader_state *state, int want_fs)
{
    bool legacy = true;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    struct opengpu_native_five_stage *joint = NULL;
    struct pipe_shader_state converted;
    const bool native_sample = opengpu_screen_sample_runtime(pipe->screen) != NULL;
    if (native_sample) {
        /* Legacy draw_vbo_impl needs both cores. A protected sample host
         * can omit either one and uses the original stage tokens instead. */
        const uint64_t cores = OPENGPU_CAP_VERTEX_CORE | OPENGPU_CAP_FRAGMENT_CORE;
        legacy = (pipe_opengpu_screen_capabilities(opengpu_screen_gpu(pipe->screen)) & cores) == cores;
    }
    if (state && state->type == PIPE_SHADER_IR_NIR) {
        joint = opengpu_native_five_stage_create(pipe->screen, state,
            want_fs ? PIPE_SHADER_FRAGMENT : PIPE_SHADER_VERTEX);
        if (!joint)
            return NULL;
        if (joint->fragment_buffers)
            legacy = false;
        converted = *state;
        converted.type = PIPE_SHADER_IR_TGSI;
        converted.tokens = joint->tokens;
        state = &converted;
    }
#endif
    struct opengpu_shader *shader = legacy ? lower_shader(state, want_fs) : NULL;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (!shader && ((joint && joint->linked && octx(pipe)->native_joint_geometry) ||
                    (native_sample && state && state->type == PIPE_SHADER_IR_TGSI && state->tokens))) {
        shader = CALLOC_STRUCT(opengpu_shader);
        if (shader)
            shader->joint_only = true;
    }
    if (shader) {
        shader->joint = joint;
        if (!joint && native_sample && state && state->type == PIPE_SHADER_IR_TGSI && state->tokens) {
            shader->sample_tokens = tgsi_dup_tokens(state->tokens);
            if (!shader->sample_tokens) {
                FREE(shader);
                return NULL;
            }
        }
    }
#endif

    if (octx(pipe)->trace_draws && state &&
        state->type == PIPE_SHADER_IR_TGSI && state->tokens) {
        fprintf(stderr, "opengpu: %s shader TGSI\n", want_fs ? "fragment" : "vertex");
        tgsi_dump(state->tokens, 0);
    }
    if (!shader) {
        reject(want_fs ? "fragment shader did not lower onto the fragment core"
                       : "vertex shader did not lower onto the vertex core");
        if (state && state->type == PIPE_SHADER_IR_TGSI && state->tokens)
            tgsi_dump(state->tokens, 0);
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        opengpu_native_five_stage_destroy(joint);
#endif
    }
    return shader;
}

static void *create_fs_state(struct pipe_context *pipe,
                             const struct pipe_shader_state *state)
{
    return create_shader(pipe, state, 1);
}

static void *create_vs_state(struct pipe_context *pipe,
                             const struct pipe_shader_state *state)
{
    return create_shader(pipe, state, 0);
}

/* Only our compiler output passes through layout conversion. The pipe and
 * DRM binding interfaces continue to accept explicit machine-code programs. */
static int bind_shader_program(struct opengpu_context *ctx, bool vertex,
                                const void *code, size_t bytes)
{
    uint32_t converted[OPENGPU_ABI_TARGET_WORDS];
    struct pipe_opengpu_screen *screen = opengpu_screen_gpu(ctx->base.screen);
    uint64_t caps = pipe_opengpu_screen_capabilities(screen);
    size_t words;

    if (!(caps & OPENGPU_CAP_RUNTIME_SHADER_ABI)) {
        /* The installed historical backend retains its original shader ABI. */
        uint32_t resources = pipe_opengpu_screen_shader_config(screen);
        if (resources && (opengpu_shader_resource_lanes(resources) != 4u ||
                          opengpu_shader_resource_warps(resources) != 2u)) {
            errno = ENOTSUP;
            return -1;
        }
        return vertex ? pipe_opengpu_bind_vs(ctx->gpu, code, bytes) :
                        pipe_opengpu_bind_fs(ctx->gpu, code, bytes);
    }
    if (!code || !bytes || (bytes & 3u) ||
        opengpu_shader_lower_runtime_abi(code, bytes / 4u, vertex,
                                        converted, ARRAY_SIZE(converted), &words)) {
        errno = EINVAL;
        return -1;
    }
    return vertex ? pipe_opengpu_bind_vs(ctx->gpu, converted, words * 4u) :
                    pipe_opengpu_bind_fs(ctx->gpu, converted, words * 4u);
}

/* The fixed sampling programs put the packed RGBA result in v2. Insert
 * alpha = 255 immediately after sampling, before the program multiplies it. */
static int bind_sample_program(struct opengpu_context *ctx,
                               const uint32_t *code, size_t bytes)
{
    uint32_t patched[256];
    size_t words = bytes / sizeof(uint32_t), i;

    if (!ctx->fs->sample_alpha_one)
        return bind_shader_program(ctx, false, code, bytes);
    if (words + 2 > ARRAY_SIZE(patched))
        return -1;
    for (i = 0; i < words; i++) {
        unsigned vd;

        /* opengpu.vtex.sample vd, vs1, vs2. Clang does not pin vd to v2. */
        if ((code[i] & 0xfe00707fu) != 0x0600002bu)
            continue;
        vd = (code[i] >> 7) & 31u;
        memcpy(patched, code, (i + 1) * sizeof(uint32_t));
        patched[i + 1] = 0x0ff00393u; /* addi x7, zero, 255 */
        patched[i + 2] = (10u << 26) | (1u << 25) | (vd << 20) | (7u << 15) |
                         (4u << 12) | (vd << 7) | 0x57u; /* vor.vx vd, vd, x7 */
        memcpy(patched + i + 3, code + i + 1,
               (words - i - 1) * sizeof(uint32_t));
        return bind_shader_program(ctx, false, patched, bytes + 8);
    }
    return -1;
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static void bind_sample_shader(struct opengpu_context *ctx, unsigned stage, struct opengpu_shader *shader)
{
    if (ctx->sample_shaders[stage] == shader)
        return;
    ctx->sample_shaders[stage] = shader;
    opengpu_native_sample_program_destroy(ctx->sample_program);
    ctx->sample_program = NULL;
}
#endif

static void bind_fs_state(struct pipe_context *pipe, void *hw)
{
    struct opengpu_context *ctx = octx(pipe);

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    struct opengpu_shader *shader = hw;
    bind_sample_shader(ctx, 1, shader);
    bind_joint_stage(ctx, PIPE_SHADER_FRAGMENT, shader ? shader->joint : NULL);
    if (shader && shader->joint_only)
        hw = NULL;
#endif
    ctx->fs = hw;
    if (!hw)
        return;
    if (ctx->fs->alu) {
        if (bind_shader_program(ctx, false, ctx->fs->alu_code,
                                 ctx->fs->alu_words * sizeof(uint32_t)))
            reject("fragment shader bind failed");
        return;
    }
    if (ctx->fs->scale_const && ctx->fs->modulate &&
        ctx->fs->scale_const_chan < 0) {
        if (bind_sample_program(ctx, opengpu_fragment_wash,
                                 OPENGPU_FRAGMENT_WASH_BYTES))
            reject("fragment shader bind failed");
    } else if (ctx->fs->scale_const && ctx->fs->modulate) {
        if (bind_sample_program(ctx, opengpu_fragment_shade,
                                 OPENGPU_FRAGMENT_SHADE_BYTES))
            reject("fragment shader bind failed");
    } else if (ctx->fs->modulate) {
        if (bind_sample_program(ctx, opengpu_fragment_modulate,
                                 OPENGPU_FRAGMENT_MODULATE_BYTES))
            reject("fragment shader bind failed");
    } else if (ctx->fs->scale_const) {
        if (bind_shader_program(ctx, false, opengpu_fragment_fade,
                                 OPENGPU_FRAGMENT_FADE_BYTES))
            reject("fragment shader bind failed");
    } else if (ctx->fs->sample_swizzle) {
        if (bind_shader_program(ctx, false, opengpu_fragment_swizzle,
                                 OPENGPU_FRAGMENT_SWIZZLE_BYTES))
            reject("fragment shader bind failed");
    } else if (ctx->fs->samples) {
        if (bind_sample_program(ctx, opengpu_fragment_sample,
                                 OPENGPU_FRAGMENT_SAMPLE_BYTES))
            reject("fragment shader bind failed");
    } else if (ctx->fs->color_const && !ctx->fs->modulate &&
               !ctx->fs->scale_const) {
        if (bind_shader_program(ctx, false, opengpu_fragment_uniform_color,
                                 OPENGPU_FRAGMENT_UNIFORM_COLOR_BYTES))
            reject("fragment shader bind failed");
    } else if (ctx->vs && ctx->vs->vs_opacity && ctx->fs->color_src >= 0 &&
               !ctx->fs->color_const && !ctx->fs->color_imm) {
        if (bind_shader_program(ctx, false, opengpu_fragment_fade,
                                 OPENGPU_FRAGMENT_FADE_BYTES))
            reject("fragment shader bind failed");
    } else if (bind_shader_program(ctx, false, opengpu_fragment_color,
                                    OPENGPU_FRAGMENT_COLOR_BYTES)) {
        reject("fragment shader bind failed");
    }
}

static void bind_vs_state(struct pipe_context *pipe, void *hw)
{
    struct opengpu_context *ctx = octx(pipe);

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    struct opengpu_shader *shader = hw;
    bind_sample_shader(ctx, 0, shader);
    bind_joint_stage(ctx, PIPE_SHADER_VERTEX, shader ? shader->joint : NULL);
    if (shader && shader->joint_only)
        hw = NULL;
#endif
    ctx->vs = hw;
    if (!hw)
        return;
    if (ctx->vs->alu) {
        if (bind_shader_program(ctx, true, ctx->vs->alu_code,
                                 ctx->vs->alu_words * sizeof(uint32_t)))
            reject("vertex shader bind failed");
        return;
    }
    if (ctx->vs->mvp2) {
        if (bind_shader_program(ctx, true, opengpu_vertex_mvp2,
                                 OPENGPU_VERTEX_MVP2_BYTES))
            reject("vertex shader bind failed");
    } else if (ctx->vs->mvp) {
        if (bind_shader_program(ctx, true, opengpu_vertex_mvp,
                                 OPENGPU_VERTEX_MVP_BYTES))
            reject("vertex shader bind failed");
    } else if (bind_shader_program(ctx, true, opengpu_vertex_passthrough,
                                    OPENGPU_VERTEX_PASSTHROUGH_BYTES)) {
        reject("vertex shader bind failed");
    }
    /* The fragment shader may already have been bound as a colour copy.
     * This multiply is only visible once the vertex shader is bound. */
    if (ctx->vs->vs_opacity && ctx->fs && ctx->fs->color_src >= 0 &&
        !ctx->fs->alu &&
        !ctx->fs->samples && !ctx->fs->modulate && !ctx->fs->scale_const &&
        !ctx->fs->color_const && !ctx->fs->color_imm) {
        if (bind_shader_program(ctx, false, opengpu_fragment_fade,
                                 OPENGPU_FRAGMENT_FADE_BYTES))
            reject("fragment shader bind failed");
    }
}

static void delete_shader(struct pipe_context *pipe, void *hw)
{
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    struct opengpu_context *ctx = octx(pipe);
    struct opengpu_shader *shader = hw;
    if (shader) {
        for (unsigned stage = 0; stage < ARRAY_SIZE(ctx->sample_shaders); ++stage)
            if (ctx->sample_shaders[stage] == shader)
                bind_sample_shader(ctx, stage, NULL);
        if (ctx->vs == shader)
            ctx->vs = NULL;
        if (ctx->fs == shader)
            ctx->fs = NULL;
        delete_joint_stage(ctx, shader->joint);
        tgsi_free_tokens(shader->sample_tokens);
    }
#else
    (void)pipe;
#endif
    FREE(hw);
}

static void *create_state(struct pipe_context *pipe, const void *templ,
                          size_t bytes)
{
    void *copy;

    (void)pipe;
    copy = MALLOC(bytes);
    if (copy)
        memcpy(copy, templ, bytes);
    return copy;
}

static void *create_blend(struct pipe_context *pipe,
                          const struct pipe_blend_state *templ)
{
    return create_state(pipe, templ, sizeof(*templ));
}

static void bind_blend(struct pipe_context *pipe, void *hw)
{
    struct opengpu_context *ctx = octx(pipe);

    if (hw)
        ctx->blend = *(const struct pipe_blend_state *)hw;
    else
        memset(&ctx->blend, 0, sizeof(ctx->blend));
}

/* Gallium's factor enum is not the RTL's encoding. */
static int hw_blend_factor(unsigned factor, unsigned *out)
{
    switch (factor) {
    case PIPE_BLENDFACTOR_ZERO:
        *out = 0;
        return 0;
    case PIPE_BLENDFACTOR_ONE:
        *out = 1;
        return 0;
    case PIPE_BLENDFACTOR_SRC_COLOR:
        *out = 2;
        return 0;
    case PIPE_BLENDFACTOR_INV_SRC_COLOR:
        *out = 3;
        return 0;
    case PIPE_BLENDFACTOR_SRC_ALPHA:
        *out = 4;
        return 0;
    case PIPE_BLENDFACTOR_INV_SRC_ALPHA:
        *out = 5;
        return 0;
    case PIPE_BLENDFACTOR_DST_COLOR:
        *out = 6;
        return 0;
    case PIPE_BLENDFACTOR_INV_DST_COLOR:
        *out = 7;
        return 0;
    case PIPE_BLENDFACTOR_DST_ALPHA:
        *out = 8;
        return 0;
    case PIPE_BLENDFACTOR_INV_DST_ALPHA:
        *out = 9;
        return 0;
    case PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE:
        *out = 10;
        return 0;
    case PIPE_BLENDFACTOR_CONST_COLOR:
        *out = OPENGPU_DRAW_BLEND_CONSTANT_COLOR;
        return 0;
    case PIPE_BLENDFACTOR_INV_CONST_COLOR:
        *out = OPENGPU_DRAW_BLEND_INV_CONSTANT_COLOR;
        return 0;
    case PIPE_BLENDFACTOR_CONST_ALPHA:
        *out = OPENGPU_DRAW_BLEND_CONSTANT_ALPHA;
        return 0;
    case PIPE_BLENDFACTOR_INV_CONST_ALPHA:
        *out = OPENGPU_DRAW_BLEND_INV_CONSTANT_ALPHA;
        return 0;
    default:
        return -1;
    }
}

static int known_blend_factor(unsigned factor)
{
    unsigned ignored;

    switch (factor) {
    case PIPE_BLENDFACTOR_CONST_COLOR:
    case PIPE_BLENDFACTOR_INV_CONST_COLOR:
    case PIPE_BLENDFACTOR_CONST_ALPHA:
    case PIPE_BLENDFACTOR_INV_CONST_ALPHA:
        return 0;
    default:
        return hw_blend_factor(factor, &ignored);
    }
}

static int hw_blend(const struct pipe_blend_state *blend, uint32_t *config,
                    bool constant_blend)
{
    const struct pipe_rt_blend_state *rt = &blend->rt[0];
    unsigned src, dst;

    *config = 0;
    if (!rt->blend_enable)
        return 0;
    if (blend->independent_blend_enable || blend->logicop_enable ||
        blend->alpha_to_coverage || blend->alpha_to_one ||
        blend->advanced_blend_func ||
        rt->rgb_func != rt->alpha_func ||
        rt->rgb_src_factor != rt->alpha_src_factor ||
        rt->rgb_dst_factor != rt->alpha_dst_factor ||
        rt->rgb_func > PIPE_BLEND_MAX)
        return -1;
    if (rt->rgb_func == PIPE_BLEND_MIN || rt->rgb_func == PIPE_BLEND_MAX) {
        /* MIN/MAX compare the original components; weighting factors and
         * blend color do not participate. Encode supported factors as ONE,
         * including constants the legacy merger cannot otherwise consume. */
        if (known_blend_factor(rt->rgb_src_factor) ||
            known_blend_factor(rt->rgb_dst_factor))
            return -1;
        src = dst = 1;
    } else if (hw_blend_factor(rt->rgb_src_factor, &src) ||
               hw_blend_factor(rt->rgb_dst_factor, &dst) ||
               (!constant_blend && (src >= OPENGPU_DRAW_BLEND_CONSTANT_COLOR ||
                                     dst >= OPENGPU_DRAW_BLEND_CONSTANT_COLOR))) {
        return -1;
    }
    *config = OPENGPU_DRAW_BLEND_PRESENT |
              (src << OPENGPU_DRAW_BLEND_SRC_SHIFT) |
              (dst << OPENGPU_DRAW_BLEND_DST_SHIFT) |
              (rt->rgb_func << OPENGPU_DRAW_BLEND_EQ_SHIFT);
    return 0;
}

struct opengpu_blend_pass {
    uint32_t config;
    unsigned color_mask;
    bool write_depth_stencil;
};

struct opengpu_blend_plan {
    struct opengpu_blend_pass pass[2];
    unsigned count;
};

/* The legacy merger applies one equation to all components. When both RGB
 * and alpha need different state, render RGB first while preserving alpha and
 * suppressing depth/stencil writes, then render alpha with the original tests
 * and writes. RGB must precede alpha because its factors can use destination
 * alpha. The caller keeps each primitive's two passes adjacent. */
static int make_blend_plan(const struct pipe_blend_state *blend,
                           struct opengpu_blend_plan *plan, bool constant_blend)
{
    const unsigned rgb_mask = PIPE_MASK_R | PIPE_MASK_G | PIPE_MASK_B;
    const struct pipe_rt_blend_state *rt = &blend->rt[0];
    struct pipe_blend_state rgb = *blend, alpha = *blend;
    unsigned mask = rt->colormask & PIPE_MASK_RGBA;
    bool need_rgb = (mask & rgb_mask) != 0;
    bool need_alpha = (mask & PIPE_MASK_A) != 0;
    uint32_t rgb_config = 0, alpha_config = 0;

    memset(plan, 0, sizeof(*plan));
    if (!mask) {
        /* Color is restored after the draw, but depth and stencil must still
         * execute. Blend factors do not affect those results. Keep rejecting
         * unsupported coverage and other non-factor state. */
        if (blend->independent_blend_enable || blend->logicop_enable ||
            blend->alpha_to_coverage || blend->alpha_to_one ||
            blend->advanced_blend_func)
            return -1;
        if (rt->blend_enable &&
            (rt->rgb_func > PIPE_BLEND_MAX || rt->alpha_func > PIPE_BLEND_MAX ||
             known_blend_factor(rt->rgb_src_factor) || known_blend_factor(rt->rgb_dst_factor) ||
             known_blend_factor(rt->alpha_src_factor) || known_blend_factor(rt->alpha_dst_factor)))
            return -1;
        plan->count = 1;
        plan->pass[0] = (struct opengpu_blend_pass){0, 0, true};
        return 0;
    }
    rgb.rt[0].alpha_func = rt->rgb_func;
    rgb.rt[0].alpha_src_factor = rt->rgb_src_factor;
    rgb.rt[0].alpha_dst_factor = rt->rgb_dst_factor;

    /* SRC_ALPHA_SATURATE has alpha factor ONE in GL. Using ONE here also
     * supports older legacy mergers that apply the RGB factor to alpha. */
    if (alpha.rt[0].alpha_src_factor == PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE)
        alpha.rt[0].alpha_src_factor = PIPE_BLENDFACTOR_ONE;
    if (alpha.rt[0].alpha_dst_factor == PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE)
        alpha.rt[0].alpha_dst_factor = PIPE_BLENDFACTOR_ONE;
    alpha.rt[0].rgb_func = alpha.rt[0].alpha_func;
    alpha.rt[0].rgb_src_factor = alpha.rt[0].alpha_src_factor;
    alpha.rt[0].rgb_dst_factor = alpha.rt[0].alpha_dst_factor;

    if ((need_rgb || !need_alpha) && hw_blend(&rgb, &rgb_config, constant_blend))
        return -1;
    if (need_alpha && hw_blend(&alpha, &alpha_config, constant_blend))
        return -1;
    if (need_rgb && need_alpha && rgb_config != alpha_config) {
        plan->count = 2;
        plan->pass[0] = (struct opengpu_blend_pass){rgb_config, mask & rgb_mask, false};
        plan->pass[1] = (struct opengpu_blend_pass){alpha_config, mask & PIPE_MASK_A, true};
    } else {
        plan->count = 1;
        plan->pass[0] = (struct opengpu_blend_pass){need_rgb || !need_alpha ? rgb_config : alpha_config,
                                                   mask, true};
    }
    return 0;
}

static void *create_rast(struct pipe_context *pipe,
                         const struct pipe_rasterizer_state *templ)
{
    return create_state(pipe, templ, sizeof(*templ));
}

static void bind_rast(struct pipe_context *pipe, void *hw)
{
    if (hw)
        octx(pipe)->rast = *(struct pipe_rasterizer_state *)hw;
}

static void *create_dsa(struct pipe_context *pipe,
                        const struct pipe_depth_stencil_alpha_state *templ)
{
    return create_state(pipe, templ, sizeof(*templ));
}

static void bind_dsa(struct pipe_context *pipe, void *hw)
{
    if (hw)
        octx(pipe)->dsa = *(struct pipe_depth_stencil_alpha_state *)hw;
}

static void delete_state(struct pipe_context *pipe, void *hw)
{
    (void)pipe;
    FREE(hw);
}

struct opengpu_ve {
    unsigned nr;
    struct pipe_vertex_element ve[OPENGPU_BOUND_INPUTS];
};

static void *create_ve(struct pipe_context *pipe, unsigned num,
                       const struct pipe_vertex_element *elems)
{
    struct opengpu_ve *box;

    if (num > opengpu_vertex_buffer_slots(pipe->screen) || (num && !elems))
        return NULL;
    box = CALLOC_STRUCT(opengpu_ve);
    if (!box)
        return NULL;
    box->nr = num;
    if (num)
        memcpy(box->ve, elems, sizeof(*elems) * num);
    return box;
}

static void bind_ve(struct pipe_context *pipe, void *hw)
{
    struct opengpu_context *ctx = octx(pipe);
    struct opengpu_ve *box = hw;

    ctx->nr_ve = 0;
    if (!box)
        return;
    ctx->nr_ve = box->nr;
    memcpy(ctx->ve, box->ve, sizeof(box->ve));
}

static void set_vertex_buffers(struct pipe_context *pipe, unsigned start,
                               unsigned num, unsigned unbind, bool take,
                               const struct pipe_vertex_buffer *buffers)
{
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_vertex_buffer next[OPENGPU_BOUND_INPUTS] = {{0}};
    unsigned slots = opengpu_vertex_buffer_slots(pipe->screen);
    unsigned i;

    if (start > slots || num > slots - start || unbind > slots - start - num) {
        /* Release bounded inputs whose ownership was transferred even though
         * this range cannot be bound. */
        if (take && buffers && num <= ARRAY_SIZE(next)) {
            for (i = 0; i < num; i++) {
                if (!buffers[i].is_user_buffer) {
                    struct pipe_resource *owned = buffers[i].buffer.resource;
                    pipe_resource_reference(&owned, NULL);
                }
            }
        }
        reject("too many vertex buffers");
        return;
    }
    /* Hold all incoming references before dropping any previous slot. The
     * old slots can be the last owners, including when the inputs alias or
     * swap them. A NULL array unbinds the requested range. */
    for (i = 0; buffers && i < num; i++) {
        next[i] = buffers[i];
        if (!take && !buffers[i].is_user_buffer) {
            next[i].buffer.resource = NULL;
            pipe_resource_reference(&next[i].buffer.resource, buffers[i].buffer.resource);
        }
    }
    for (i = 0; i < num; i++) {
        unsigned slot = start + i;
        struct pipe_vertex_buffer *dst = &ctx->vb[slot];

        if (!dst->is_user_buffer)
            pipe_resource_reference(&dst->buffer.resource, NULL);
        *dst = next[i];
    }
    for (i = 0; i < unbind; i++) {
        struct pipe_vertex_buffer *dst = &ctx->vb[start + num + i];

        if (!dst->is_user_buffer)
            pipe_resource_reference(&dst->buffer.resource, NULL);
        memset(dst, 0, sizeof(*dst));
    }
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static int native_patch_vertex_format(enum pipe_format format)
{
#define VERTEX_FORMAT(bits, gallium, native) \
    case PIPE_FORMAT_R##bits##_##gallium: \
    case PIPE_FORMAT_R##bits##G##bits##_##gallium: \
    case PIPE_FORMAT_R##bits##G##bits##B##bits##_##gallium: \
    case PIPE_FORMAT_R##bits##G##bits##B##bits##A##bits##_##gallium: \
        return OPENGPU_NATIVE_BINNED_INPUT_FORMAT_##native;
    switch (format) {
    VERTEX_FORMAT(8, UINT, UINT8)
    VERTEX_FORMAT(8, SINT, SINT8)
    VERTEX_FORMAT(8, UNORM, UNORM8)
    VERTEX_FORMAT(8, SNORM, SNORM8)
    VERTEX_FORMAT(8, USCALED, UINT8_FLOAT)
    VERTEX_FORMAT(8, SSCALED, SINT8_FLOAT)
    VERTEX_FORMAT(16, UINT, UINT16)
    VERTEX_FORMAT(16, SINT, SINT16)
    VERTEX_FORMAT(16, UNORM, UNORM16)
    VERTEX_FORMAT(16, SNORM, SNORM16)
    VERTEX_FORMAT(16, USCALED, UINT16_FLOAT)
    VERTEX_FORMAT(16, SSCALED, SINT16_FLOAT)
    VERTEX_FORMAT(16, FLOAT, FLOAT16)
    VERTEX_FORMAT(32, UINT, UINT32)
    VERTEX_FORMAT(32, SINT, SINT32)
    VERTEX_FORMAT(32, UNORM, UNORM32)
    VERTEX_FORMAT(32, SNORM, SNORM32)
    VERTEX_FORMAT(32, USCALED, UINT32_FLOAT)
    VERTEX_FORMAT(32, SSCALED, SINT32_FLOAT)
    VERTEX_FORMAT(32, FLOAT, FLOAT32)
    VERTEX_FORMAT(32, FIXED, FIXED16_16)
    case PIPE_FORMAT_R10G10B10A2_UNORM: return OPENGPU_NATIVE_BINNED_INPUT_FORMAT_UNORM2101010_REV;
    case PIPE_FORMAT_R10G10B10A2_SNORM: return OPENGPU_NATIVE_BINNED_INPUT_FORMAT_SNORM2101010_REV;
    case PIPE_FORMAT_R10G10B10A2_USCALED: return OPENGPU_NATIVE_BINNED_INPUT_FORMAT_UINT2101010_REV_FLOAT;
    case PIPE_FORMAT_R10G10B10A2_SSCALED: return OPENGPU_NATIVE_BINNED_INPUT_FORMAT_SINT2101010_REV_FLOAT;
    default: return -1;
    }
#undef VERTEX_FORMAT
}

static int capture_native_draw_inputs(struct pipe_context *pipe,
    const struct pipe_draw_info *info, const struct pipe_draw_start_count_bias *draw,
    unsigned attributes, struct opengpu_native_joint_catalog_draw *out)
{
    struct opengpu_native_joint_catalog_draw captured = {0};
    unsigned required = 0, used = 0, original_slot[OPENGPU_BOUND_INPUTS];

    if (!pipe || !info || !draw || !out)
        goto invalid;
    struct opengpu_context *ctx = octx(pipe);
    if (info->view_mask || (info->index_size && info->has_user_indices)) {
        errno = ENOTSUP;
        return -1;
    }
    if (!draw->count || !info->instance_count || attributes > ctx->nr_ve)
        goto invalid;

    captured.count = draw->count;
    captured.instances = info->instance_count;
    captured.base_instance = info->start_instance;
    if (info->index_size) {
        struct pipe_resource *resource = info->index.resource;
        unsigned size = info->index_size;
        uint64_t offset = (uint64_t)draw->start * size;
        uint64_t bytes = (uint64_t)draw->count * size;

        if ((size != 1 && size != 2 && size != 4) ||
            !resource || resource->screen != pipe->screen || resource->target != PIPE_BUFFER ||
            offset + bytes > resource->width0)
            goto invalid;
        captured.indices = (struct opengpu_native_joint_view){resource, offset, bytes};
        captured.indexed = 1;
        captured.index_format = size == 4 ? 3 : size;
        captured.base_vertex = draw->index_bias;
        /* Retain the original request for the selected draw path's restart policy. */
        captured.primitive_restart = info->primitive_restart;
    } else {
        if ((uint64_t)draw->start + draw->count > (UINT64_C(1) << 32))
            goto invalid;
        captured.first_vertex = draw->start;
    }

    for (unsigned a = 0; a < attributes; ++a) {
        unsigned slot = ctx->ve[a].vertex_buffer_index;
        if (slot >= ARRAY_SIZE(ctx->vb))
            goto invalid;
        required |= 1u << slot;
    }
    for (unsigned a = 0; a < attributes; ++a) {
        const struct pipe_vertex_element *element = &ctx->ve[a];
        unsigned slot = element->vertex_buffer_index;
        const struct pipe_vertex_buffer *buffer = &ctx->vb[slot];
        struct pipe_resource *resource = buffer->is_user_buffer ? NULL : buffer->buffer.resource;
        int format = native_patch_vertex_format(element->src_format);

        if (format < 0 || element->dual_slot || buffer->is_user_buffer) {
            errno = ENOTSUP;
            return -1;
        }
        if (!resource || resource->screen != pipe->screen || resource->target != PIPE_BUFFER ||
            buffer->buffer_offset >= resource->width0)
            goto invalid;

        unsigned binding;
        for (binding = 0; binding < ARRAY_SIZE(captured.bindings); ++binding)
            if ((used & (1u << binding)) && original_slot[binding] == slot &&
                captured.bindings[binding].divisor == element->instance_divisor)
                break;
        if (binding == ARRAY_SIZE(captured.bindings)) {
            binding = slot;
            if (used & (1u << slot)) {
                /* Gallium assigns divisors to elements and the device assigns
                 * them to bindings. Keep separate slots for each divisor. */
                unsigned available = BITFIELD_MASK(ARRAY_SIZE(captured.bindings)) & ~(used | required);
                if (!available)
                    goto invalid;
                binding = u_bit_scan(&available);
            }
            used |= 1u << binding;
            original_slot[binding] = slot;
            captured.bindings[binding] = (struct opengpu_native_joint_binding){
                .view = {resource, buffer->buffer_offset, resource->width0 - buffer->buffer_offset},
                .stride = buffer->stride,
                .divisor = element->instance_divisor,
            };
        }
        captured.attributes[a] = (struct opengpu_native_draw_attribute){
            .enabled = 1,
            .binding = binding,
            .components = util_format_get_nr_components(element->src_format),
            .format = format,
            .offset = element->src_offset,
        };
    }
    *out = captured;
    return 0;

invalid:
    errno = EINVAL;
    return -1;
}

int opengpu_native_joint_capture_draw(struct pipe_context *pipe,
    const struct pipe_draw_info *info, const struct pipe_draw_start_count_bias *draw,
    unsigned attributes, struct opengpu_native_joint_catalog_draw *out)
{
    if (!pipe || !info) {
        errno = EINVAL;
        return -1;
    }
    /* Ordinary draws reach the joint path only with geometry and
     * tessellation stages bound (see draw_vbo routing); capture accepts
     * both PATCHES and those ordinary draws. The submission derives its
     * patch count from the TCS layout, so the API mode is not recorded. */
    const struct opengpu_context *ctx = octx(pipe);
    const bool ordinary_gs = ctx->joint_stages[PIPE_SHADER_GEOMETRY] &&
        ctx->joint_stages[PIPE_SHADER_TESS_CTRL] && ctx->joint_stages[PIPE_SHADER_TESS_EVAL];
    if (!ctx->native_joint_geometry || (info->mode != PIPE_PRIM_PATCHES && !ordinary_gs)) {
        errno = ENOTSUP;
        return -1;
    }
    return capture_native_draw_inputs(pipe, info, draw, attributes, out);
}
#endif

static struct pipe_surface *create_surface(struct pipe_context *ctx,
                            struct pipe_resource *resource,
                            const struct pipe_surface *templ)
{
    struct pipe_surface *surf;
    bool native_attachment = false, mip_attachment = false, layer_attachment = false;

    /* A native attachment selects one image of the original backing. */
    if (!ctx || !ctx->screen || !resource || !templ ||
        resource->screen != ctx->screen ||
        !resource->width0 || resource->width0 > UINT16_MAX ||
        !resource->height0 ||
        templ->u.tex.level > resource->last_level ||
        templ->u.tex.first_layer != templ->u.tex.last_layer ||
        (resource->target == PIPE_TEXTURE_3D ?
            (resource->array_size != 1 || !resource->depth0) :
            (resource->depth0 != 1 || templ->u.tex.first_layer >= resource->array_size)))
        return NULL;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    const struct opengpu_resource *image = opengpu_resource(resource);
    native_attachment = image->joint_color || image->joint_depth;
    mip_attachment = (image->joint_depth && opengpu_gallium_depth_texture_format(resource->format) >= 0) ||
        (image->joint_color && opengpu_gallium_color_texture_attachment_format(resource->format,
            resource->target, resource->nr_samples, resource->nr_storage_samples, resource->bind));
    layer_attachment = (mip_attachment || (native_attachment &&
        image->image.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY)) &&
        (image->joint_color ? opengpu_gallium_color_plane_target(resource->target) :
                              opengpu_gallium_layer_attachment_target(resource->target)) &&
        templ->u.tex.level < image->image.levels &&
        templ->u.tex.first_layer < image->image.level[templ->u.tex.level].planes;
#endif
    if (templ->format != resource->format &&
        !(native_attachment && resource->format == PIPE_FORMAT_R8G8B8A8_SRGB &&
          templ->format == PIPE_FORMAT_R8G8B8A8_UNORM))
        return NULL;
    if (resource->target != PIPE_TEXTURE_2D && resource->target != PIPE_TEXTURE_RECT &&
        !(resource->target == PIPE_TEXTURE_1D && mip_attachment) && !layer_attachment)
        return NULL;
    if (!layer_attachment && (resource->array_size != 1 || templ->u.tex.first_layer))
        return NULL;
    if (resource->last_level && !mip_attachment)
        return NULL;
    if (native_attachment) {
        if (templ->nr_samples && templ->nr_samples != resource->nr_samples)
            return NULL;
    } else if (resource->nr_samples > 1 || resource->nr_storage_samples > 1 ||
               templ->nr_samples > 1 ||
               (opengpu_format(templ->format) < 0 &&
                templ->format != PIPE_FORMAT_Z24_UNORM_S8_UINT &&
                templ->format != PIPE_FORMAT_Z24X8_UNORM &&
                templ->format != PIPE_FORMAT_S8_UINT)) {
        return NULL;
    }

    surf = CALLOC_STRUCT(pipe_surface);

    if (!surf)
        return NULL;
    *surf = *templ;
    surf->context = ctx;
    surf->reference.count = 1;
    surf->texture = NULL;
    /* Mesa sizes the window framebuffer from the surface, not the texture. */
    surf->width = u_minify(resource->width0, templ->u.tex.level);
    surf->height = u_minify(resource->height0, templ->u.tex.level);
    pipe_resource_reference(&surf->texture, resource);
    return surf;
}

static void surface_destroy(struct pipe_context *pipe, struct pipe_surface *surf)
{
    (void)pipe;
    pipe_resource_reference(&surf->texture, NULL);
    FREE(surf);
}

static void set_framebuffer(struct pipe_context *pipe,
                            const struct pipe_framebuffer_state *state)
{
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_surface *colors[ARRAY_SIZE(ctx->cbufs)] = {0}, *depth = NULL;
    struct pipe_opengpu_resource *gcres[ARRAY_SIZE(ctx->cbufs)] = {0};
    struct opengpu_resource *dres = NULL;
    unsigned count = state->nr_cbufs;
    unsigned i;

    if (count > ARRAY_SIZE(colors)) {
        reject("too many framebuffer color surfaces");
        count = 0;
    }
    /* A rebind can reorder or alias the previously bound surfaces. Acquire
     * all the new references before releasing any old ones. */
    for (i = 0; i < count; ++i)
        pipe_surface_reference(&colors[i], state->cbufs[i]);
    pipe_surface_reference(&depth, state->zsbuf);
    for (i = 0; i < ARRAY_SIZE(colors); ++i) {
        pipe_surface_reference(&ctx->cbufs[i], NULL);
        ctx->cbufs[i] = colors[i];
        if (colors[i] && colors[i]->texture) {
            struct opengpu_resource *resource = opengpu_resource(colors[i]->texture);
            if (!resource->joint_color)
                gcres[i] = resource->gpu;
        }
    }
    pipe_surface_reference(&ctx->zsbuf, NULL);
    ctx->zsbuf = depth;
    ctx->width = state->width;
    ctx->height = state->height;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    ctx->attachmentless_samples = 0;
    if (!state->zsbuf && count == state->nr_cbufs) {
        bool has_color = false;
        for (i = 0; i < count; ++i)
            has_color |= colors[i] != NULL;
        if (!has_color) {
            ctx->attachmentless_samples = MAX2(state->samples, 1);
            ctx->attachmentless_layers = state->layers;
        }
    }
#endif
    if (ctx->zsbuf && ctx->zsbuf->texture) {
        dres = opengpu_resource(ctx->zsbuf->texture);
        if (dres->joint_depth)
            dres = NULL;
    }
    /* The job carries this attachment's extent independently of KMS. A
     * display-sized intermediate changes the clip-space mapping and cropping
     * it back loses pixels from offscreen targets such as GtkGLArea FBOs. */
    pipe_opengpu_set_framebuffer_mrt(ctx->gpu, gcres, count,
                                     state->width, state->height);
    /* An API attachment retains its contents across draws; the private
     * scratch depth plane is still cleared by the kernel when none is bound. */
    pipe_opengpu_set_depth(ctx->gpu, dres ? dres->gpu : NULL, dres != NULL);
    /* The legacy route uses single-sample storage. Each joint draw captures
     * the native attachments and their sample layout independently. */
    pipe_opengpu_set_sample_mode(ctx->gpu, 0);
}

static bool depth_layout_supported(const struct opengpu_context *ctx)
{
    struct opengpu_resource *color, *depth;
    uint64_t color_pitch, depth_pitch;

    if (!ctx->zsbuf || !ctx->zsbuf->texture)
        return true;
    if (!ctx->cbufs[0] || !ctx->cbufs[0]->texture || !ctx->width || !ctx->height ||
        ctx->width > ctx->zsbuf->texture->width0 ||
        ctx->height > ctx->zsbuf->texture->height0)
        return false;
    color = opengpu_resource(ctx->cbufs[0]->texture);
    depth = opengpu_resource(ctx->zsbuf->texture);
    color_pitch = pipe_opengpu_resource_pitch(color->gpu);
    depth_pitch = pipe_opengpu_resource_pitch(depth->gpu);
    if (!color_pitch)
        color_pitch = (uint64_t)ctx->width * 4u;
    if (!depth_pitch)
        depth_pitch = (uint64_t)ctx->zsbuf->texture->width0 * 4u;
    /* The legacy render descriptor has one shared stride for colour and
     * depth. A mismatch needs a temporary depth plane. */
    return color_pitch == depth_pitch && color_pitch >= (uint64_t)ctx->width * 4u &&
           depth_pitch <= pipe_opengpu_resource_size(depth->gpu) / ctx->height;
}

struct depth_staging {
    struct pipe_opengpu_resource *original, *temporary;
    size_t row_bytes, original_pitch, render_pitch;
    unsigned height;
};

/* The legacy output merger writes all colour channels. Preserve masked
 * channels around each synchronous draw until the native mask is connected. */
struct color_mask_staging {
    struct pipe_opengpu_resource *resource;
    uint8_t *original;
    size_t row_bytes, pitch;
    unsigned height;
    bool enabled[4];
};

static int sync_mapped_resource(struct opengpu_context *ctx,
                               struct pipe_opengpu_resource *resource)
{
    struct pipe_opengpu_fence *fence = NULL;
    uint64_t bytes = pipe_opengpu_resource_size(resource);
    int status, saved;

    if (!bytes || (bytes & 63u)) {
        errno = EINVAL;
        return -1;
    }
    status = pipe_opengpu_invalidate(ctx->gpu, resource, 0, bytes, &fence);
    if (!status)
        status = pipe_opengpu_fence_finish(ctx->gpu, fence, ctx->fence_timeout_ms);
    saved = errno;
    pipe_opengpu_fence_reference(&fence, NULL);
    errno = saved;
    return status;
}

static uint64_t depth_stencil_mask(enum pipe_format format, bool depth, bool stencil)
{
    return util_pack64_mask_z_stencil(format, depth ? UINT32_MAX : 0, stencil ? UINT8_MAX : 0);
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static int clear_joint_color(struct opengpu_context *ctx, const struct pipe_surface *surface,
    const union pipe_color_union *color, unsigned x, unsigned y, unsigned width, unsigned height)
{
    struct opengpu_resource *resource = opengpu_resource(surface->texture);
    const struct opengpu_image_level *level = &resource->image.level[surface->u.tex.level];
    const unsigned pixel_bytes = resource->image.block_bytes;
    const unsigned sample_bytes = util_format_get_blocksize(surface->format);
    if (!width || !height)
        return 0;
    const unsigned layer = surface->u.tex.first_layer;
    if (!color || layer >= level->planes || x > level->width || width > level->width - x ||
        y > level->height || height > level->height - y) {
        errno = EINVAL;
        return -1;
    }
    uint8_t *map = pipe_opengpu_resource_map(resource->gpu);
    if (!map)
        return -1;
    union util_color packed;
    util_pack_color_union(surface->format, &packed, color);
    const uint64_t offset = opengpu_gallium_image_plane_offset(level, layer);
    for (unsigned row = y; row < y + height; ++row) {
        uint8_t *destination = map + offset + (size_t)row * level->row_pitch +
            (size_t)x * pixel_bytes;
        for (size_t byte = 0; byte < (size_t)width * pixel_bytes; byte += sample_bytes)
            memcpy(destination + byte, &packed, sample_bytes);
    }
    return sync_mapped_resource(ctx, resource->gpu);
}

static int clear_native_depth(struct opengpu_context *ctx, struct opengpu_resource *resource, unsigned mip,
    unsigned layer, unsigned flags, double depth, unsigned stencil,
    unsigned x, unsigned y, unsigned width, unsigned height)
{
    if (mip >= resource->image.levels || layer >= resource->image.level[mip].planes) {
        errno = EINVAL;
        return -1;
    }
    const struct opengpu_image_level *level = &resource->image.level[mip];
    const enum pipe_format format = resource->base.format;
    const unsigned pixel_bytes = resource->image.block_bytes;
    const unsigned sample_bytes = util_format_get_blocksize(format);
    const uint64_t mask = depth_stencil_mask(format, flags & PIPE_CLEAR_DEPTH, flags & PIPE_CLEAR_STENCIL);
    const uint64_t packed = util_pack64_z_stencil(format, depth, (uint8_t)stencil) & mask;
    const bool partial = mask != (UINT64_MAX >> (8 * (sizeof(packed) - sample_bytes)));
    if (partial && sync_mapped_resource(ctx, resource->gpu))
        return -1;
    uint8_t *map = pipe_opengpu_resource_map(resource->gpu);
    if (!map)
        return -1;
    const uint64_t offset = opengpu_gallium_image_plane_offset(level, layer);
    for (unsigned row = y; row < y + height; ++row) {
        uint8_t *samples = map + offset + (size_t)row * level->row_pitch + (size_t)x * pixel_bytes;
        for (size_t i = 0; i < (size_t)width * pixel_bytes; i += sample_bytes) {
            uint64_t old = 0;
            if (partial)
                memcpy(&old, samples + i, sample_bytes);
            const uint64_t merged = (old & ~mask) | packed;
            memcpy(samples + i, &merged, sample_bytes);
        }
    }
    return sync_mapped_resource(ctx, resource->gpu);
}

#endif

static unsigned color_mask_batch_capacity(const struct pipe_blend_state *blend,
                                          unsigned capacity)
{
    /* With blending, later overlapping triangles must see the preserved
     * destination channels (not the previous triangle's masked outputs). */
    if (blend->rt[0].blend_enable && blend->rt[0].colormask != PIPE_MASK_RGBA)
        return MIN2(capacity, 3u);
    return capacity;
}

static unsigned blend_plan_batch_capacity(const struct pipe_blend_state *blend,
                                          const struct opengpu_blend_plan *plan,
                                          unsigned capacity)
{
    capacity = color_mask_batch_capacity(blend, capacity);
    /* Complete both passes of one triangle before the next can read colour,
     * depth or stencil modified by that triangle. */
    return plan->count == 2 ? MIN2(capacity, 3u) : capacity;
}

static int prepare_color_mask_staging(struct opengpu_context *ctx,
                                      struct color_mask_staging *stage,
                                      unsigned mask)
{
    struct pipe_resource *texture;
    uint64_t row, pitch, size;
    uint8_t *data;
    memset(stage, 0, sizeof(*stage));
    if (mask == PIPE_MASK_RGBA)
        return 0;
    if (!ctx->cbufs[0] || !(texture = ctx->cbufs[0]->texture) || !ctx->width ||
        !ctx->height || ctx->cbufs[0]->format != texture->format ||
        ctx->width != texture->width0 || ctx->height != texture->height0) {
        errno = EINVAL;
        return -1;
    }
    switch (ctx->cbufs[0]->format) {
    case PIPE_FORMAT_R8G8B8A8_UNORM:
    case PIPE_FORMAT_R8G8B8X8_UNORM:
        stage->enabled[0] = !!(mask & PIPE_MASK_R);
        stage->enabled[2] = !!(mask & PIPE_MASK_B);
        break;
    case PIPE_FORMAT_B8G8R8A8_UNORM:
    case PIPE_FORMAT_B8G8R8X8_UNORM:
        stage->enabled[0] = !!(mask & PIPE_MASK_B);
        stage->enabled[2] = !!(mask & PIPE_MASK_R);
        break;
    default:
        errno = EINVAL;
        return -1;
    }
    stage->enabled[1] = !!(mask & PIPE_MASK_G);
    stage->enabled[3] = !!(mask & PIPE_MASK_A);
    stage->resource = opengpu_resource(texture)->gpu;
    row = (uint64_t)ctx->width * 4u;
    pitch = pipe_opengpu_resource_pitch(stage->resource);
    if (!pitch)
        pitch = row;
    size = pipe_opengpu_resource_size(stage->resource);
    if (pitch < row || row > SIZE_MAX || pitch > SIZE_MAX ||
        row > SIZE_MAX / ctx->height || size < row ||
        ctx->height - 1u > (size - row) / pitch ||
        ctx->height - 1u > (SIZE_MAX - row) / pitch) {
        errno = EINVAL;
        return -1;
    }
    stage->row_bytes = (size_t)row;
    stage->pitch = (size_t)pitch;
    stage->height = ctx->height;
    stage->original = malloc(stage->row_bytes * stage->height);
    if (!stage->original)
        return -1;
    if (sync_mapped_resource(ctx, stage->resource))
        goto fail;
    data = pipe_opengpu_resource_map(stage->resource);
    if (!data) {
        errno = EFAULT;
        goto fail;
    }
    for (unsigned y = 0; y < stage->height; y++)
        memcpy(stage->original + y * stage->row_bytes, data + y * stage->pitch,
               stage->row_bytes);
    return 0;
fail:
    {
        int saved = errno;
        free(stage->original);
        stage->original = NULL;
        errno = saved;
        return -1;
    }
}

static int finish_color_mask_staging(struct opengpu_context *ctx,
                                     struct color_mask_staging *stage, bool publish)
{
    uint8_t *data;
    int status = 0, saved;

    if (!stage->original)
        return 0;
    if (publish) {
        status = sync_mapped_resource(ctx, stage->resource);
        if (!status) {
            data = pipe_opengpu_resource_map(stage->resource);
            if (!data) {
                errno = EFAULT;
                status = -1;
            } else {
                for (unsigned y = 0; y < stage->height; y++) {
                    uint8_t *dst = data + y * stage->pitch;
                    const uint8_t *src = stage->original + y * stage->row_bytes;
                    for (size_t x = 0; x < stage->row_bytes; x += 4)
                        for (unsigned ch = 0; ch < 4; ch++)
                            if (!stage->enabled[ch])
                                dst[x + ch] = src[x + ch];
                }
                status = sync_mapped_resource(ctx, stage->resource);
            }
        }
    }
    saved = errno;
    free(stage->original);
    memset(stage, 0, sizeof(*stage));
    errno = saved;
    return status;
}

static int prepare_depth_staging(struct opengpu_context *ctx,
                                 struct depth_staging *stage)
{
    struct pipe_resource *texture;
    struct pipe_opengpu_resource *color, *original, *temporary;
    struct pipe_opengpu_screen *screen;
    uint64_t row, src_pitch, dst_pitch, src_size, needed, allocation;
    uint8_t *src, *dst;
    unsigned y;

    memset(stage, 0, sizeof(*stage));
    if (!ctx->zsbuf || !ctx->zsbuf->texture || depth_layout_supported(ctx))
        return 0;
    texture = ctx->zsbuf->texture;
    if (!ctx->cbufs[0] || !ctx->cbufs[0]->texture || !ctx->width || !ctx->height ||
        ctx->width > texture->width0 || ctx->height > texture->height0) {
        errno = EINVAL;
        return -1;
    }
    color = opengpu_resource(ctx->cbufs[0]->texture)->gpu;
    original = opengpu_resource(texture)->gpu;
    row = (uint64_t)ctx->width * 4u;
    src_pitch = pipe_opengpu_resource_pitch(original);
    dst_pitch = pipe_opengpu_resource_pitch(color);
    if (!src_pitch)
        src_pitch = (uint64_t)texture->width0 * 4u;
    if (!dst_pitch)
        dst_pitch = row;
    src_size = pipe_opengpu_resource_size(original);
    if (src_pitch < row || dst_pitch < row || (dst_pitch & 3u) ||
        src_pitch > SIZE_MAX || dst_pitch > SIZE_MAX || row > SIZE_MAX ||
        src_size < row || (ctx->height - 1u) > (src_size - row) / src_pitch ||
        (ctx->height - 1u) > (SIZE_MAX - row) / src_pitch ||
        dst_pitch > (UINT32_MAX - 63u) / ctx->height) {
        errno = EINVAL;
        return -1;
    }
    needed = dst_pitch * ctx->height;
    allocation = (needed + 63u) & ~UINT64_C(63);
    screen = opengpu_screen_gpu(ctx->base.screen);
    temporary = pipe_opengpu_resource_create(screen, (uint32_t)allocation);
    if (!temporary)
        return -1;
    stage->original = original;
    stage->temporary = temporary;
    stage->row_bytes = (size_t)row;
    stage->original_pitch = (size_t)src_pitch;
    stage->render_pitch = (size_t)dst_pitch;
    stage->height = ctx->height;
    if (pipe_opengpu_resource_size(temporary) < allocation) {
        errno = EINVAL;
        goto fail;
    }
    if (sync_mapped_resource(ctx, original))
        goto fail;
    src = pipe_opengpu_resource_map(original);
    dst = pipe_opengpu_resource_map(temporary);
    if (!src || !dst) {
        errno = EFAULT;
        goto fail;
    }
    memset(dst, 0, (size_t)needed);
    for (y = 0; y < stage->height; y++)
        memcpy(dst + y * stage->render_pitch, src + y * stage->original_pitch,
               stage->row_bytes);
    if (sync_mapped_resource(ctx, temporary))
        goto fail;
    pipe_opengpu_set_depth(ctx->gpu, temporary, 1);
    return 0;
fail:
    {
        int saved = errno;
        pipe_opengpu_resource_destroy(screen, temporary);
        memset(stage, 0, sizeof(*stage));
        errno = saved;
        return -1;
    }
}

static int finish_depth_staging(struct opengpu_context *ctx,
                                struct depth_staging *stage, bool publish)
{
    struct pipe_opengpu_screen *screen;
    uint8_t *src, *dst;
    int status = 0, saved;
    unsigned y;

    if (!stage->temporary)
        return 0;
    screen = opengpu_screen_gpu(ctx->base.screen);
    pipe_opengpu_set_depth(ctx->gpu, stage->original, 1);
    if (publish) {
        status = sync_mapped_resource(ctx, stage->temporary);
        if (!status) {
            src = pipe_opengpu_resource_map(stage->temporary);
            dst = pipe_opengpu_resource_map(stage->original);
            if (!src || !dst) {
                errno = EFAULT;
                status = -1;
            } else {
                for (y = 0; y < stage->height; y++)
                    memcpy(dst + y * stage->original_pitch,
                           src + y * stage->render_pitch, stage->row_bytes);
                status = sync_mapped_resource(ctx, stage->original);
            }
        }
    }
    saved = errno;
    /* Submitted jobs own their GEM references even if a wait timed out. */
    pipe_opengpu_resource_destroy(screen, stage->temporary);
    memset(stage, 0, sizeof(*stage));
    errno = saved;
    return status;
}

static int draw_vertex_with_depth(struct opengpu_context *ctx,
                                  const struct drm_opengpu_vertex_draw *draw,
                                  struct pipe_opengpu_fence **fence,
                                  unsigned color_mask,
                                  struct timespec *submit_end,
                                  struct timespec *wait_end)
{
    struct depth_staging stage;
    struct color_mask_staging color;
    int status, saved, color_status, color_errno;

    if (prepare_color_mask_staging(ctx, &color, color_mask)) {
        saved = errno;
        if (submit_end)
            clock_gettime(CLOCK_MONOTONIC, submit_end);
        if (wait_end)
            clock_gettime(CLOCK_MONOTONIC, wait_end);
        errno = saved;
        return -1;
    }
    if (prepare_depth_staging(ctx, &stage)) {
        saved = errno;
        finish_color_mask_staging(ctx, &color, false);
        if (submit_end)
            clock_gettime(CLOCK_MONOTONIC, submit_end);
        if (wait_end)
            clock_gettime(CLOCK_MONOTONIC, wait_end);
        errno = saved;
        return -1;
    }
    status = pipe_opengpu_draw_vertex_transient(ctx->gpu, draw, fence);
    if (submit_end)
        clock_gettime(CLOCK_MONOTONIC, submit_end);
    if (!status)
        status = pipe_opengpu_fence_finish(ctx->gpu, *fence, ctx->fence_timeout_ms);
    if (wait_end)
        clock_gettime(CLOCK_MONOTONIC, wait_end);
    if (!status) {
        status = finish_depth_staging(ctx, &stage, true);
        saved = errno;
        color_status = finish_color_mask_staging(ctx, &color, true);
        color_errno = errno;
        errno = status ? saved : color_errno;
        return status ? status : color_status;
    }
    saved = errno;
    finish_depth_staging(ctx, &stage, false);
    finish_color_mask_staging(ctx, &color, false);
    errno = saved;
    return status;
}

static uint32_t pack_color(const float c[4]);

static int draw_vertex_with_blend_plan(struct opengpu_context *ctx,
                                       const struct drm_opengpu_vertex_draw *draw,
                                       const struct opengpu_blend_plan *plan,
                                       struct pipe_opengpu_fence **fence,
                                       struct timespec *submit_end,
                                       struct timespec *wait_end)
{
    if (!plan->count || plan->count > 2) {
        errno = EINVAL;
        return -1;
    }
    for (unsigned i = 0; i < plan->count; i++) {
        struct drm_opengpu_vertex_draw pass = *draw;
        int status;

        pass.blend_config = plan->pass[i].config;
        unsigned src = (pass.blend_config >> OPENGPU_DRAW_BLEND_SRC_SHIFT) & 15u;
        unsigned dst = (pass.blend_config >> OPENGPU_DRAW_BLEND_DST_SHIFT) & 15u;
        pass.reserved0[4] = ((src >= OPENGPU_DRAW_BLEND_CONSTANT_COLOR &&
                              src <= OPENGPU_DRAW_BLEND_INV_CONSTANT_ALPHA) ||
                             (dst >= OPENGPU_DRAW_BLEND_CONSTANT_COLOR &&
                              dst <= OPENGPU_DRAW_BLEND_INV_CONSTANT_ALPHA)) ?
                            pack_color(ctx->blend_color.color) : 0;
        if (!plan->pass[i].write_depth_stencil) {
            /* Keep the same depth/stencil comparisons, but defer all writes
             * (including stencil fail and depth-fail operations) to pass two. */
            pass.state &= ~OPENGPU_DRAW_STATE_DEPTH_WRITE;
            pass.stencil_config &= ~((7u << OPENGPU_DRAW_STENCIL_FAIL_SHIFT) |
                                     (7u << OPENGPU_DRAW_STENCIL_ZFAIL_SHIFT) |
                                     (7u << OPENGPU_DRAW_STENCIL_ZPASS_SHIFT));
            pass.stencil_ref &= ~(0xffu << OPENGPU_DRAW_STENCIL_WMASK_SHIFT);
        }
        status = draw_vertex_with_depth(ctx, &pass, fence, plan->pass[i].color_mask,
                                        submit_end, wait_end);
        if (status)
            return status;
        if (i + 1u < plan->count)
            pipe_opengpu_fence_reference(fence, NULL);
    }
    return 0;
}

static uint32_t pack_color(const float c[4])
{
    uint32_t ch[4];
    unsigned i;

    for (i = 0; i < 4; i++) {
        float v = c[i];

        if (v < 0.0f)
            v = 0.0f;
        if (v > 1.0f)
            v = 1.0f;
        ch[i] = (uint32_t)(v * 255.0f + 0.5f);
    }
    return (ch[0] << 24) | (ch[1] << 16) | (ch[2] << 8) | ch[3];
}

static int32_t q16(float x)
{
    double s = (double)x * 65536.0;

    if (s >= 2147483647.0)
        return 2147483647;
    if (s <= -2147483648.0)
        return (int32_t)(-2147483647 - 1);
    return (int32_t)(s >= 0.0 ? s + 0.5 : s - 0.5);
}

static void clear_depth_stencil(struct pipe_context *pipe,
                                struct pipe_surface *dst,
                                unsigned flags, double depth, unsigned stencil,
                                unsigned x, unsigned y,
                                unsigned width, unsigned height,
                                bool render_condition_enabled)
{
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_surface storage;
    enum pipe_format format;

    if (render_condition_enabled && conditional_render_discards(ctx))
        return;
    if (!dst || !dst->texture || !width || !height)
        return;
    if (wait_joint_draw(ctx)) {
        gpu_failed("pending joint draw before depth or stencil clear");
        return;
    }
    format = dst->texture->format;
    const bool native_only = format == dst->format &&
        (format == PIPE_FORMAT_Z16_UNORM || opengpu_fp32_depth_format(format));
    const bool stencil_only = format == PIPE_FORMAT_S8_UINT && dst->format == PIPE_FORMAT_S8_UINT;
    flags &= PIPE_CLEAR_DEPTHSTENCIL;
    if (!util_format_has_stencil(util_format_description(dst->format)) ||
        !util_format_has_stencil(util_format_description(format)))
        flags &= ~PIPE_CLEAR_STENCIL;
    if (!flags)
        return;
    if ((!native_only && !stencil_only &&
         ((format != PIPE_FORMAT_Z24_UNORM_S8_UINT && format != PIPE_FORMAT_Z24X8_UNORM) ||
          (dst->format != PIPE_FORMAT_Z24_UNORM_S8_UINT && dst->format != PIPE_FORMAT_Z24X8_UNORM))) ||
        dst->u.tex.first_layer != dst->u.tex.last_layer ||
        x > dst->width || width > dst->width - x ||
        y > dst->height || height > dst->height - y) {
        errno = EINVAL;
        gpu_failed("invalid depth/stencil clear");
        return;
    }
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    struct opengpu_resource *resource = opengpu_resource(dst->texture);
    if (resource->joint_depth) {
        if (clear_native_depth(ctx, resource, dst->u.tex.level, dst->u.tex.first_layer,
                flags, depth, stencil, x, y, width, height))
            gpu_failed("native depth/stencil clear failed");
        return;
    }
#endif
    if (native_only || dst->u.tex.level || dst->u.tex.first_layer ||
        x > dst->texture->width0 || width > dst->texture->width0 - x ||
        y > dst->texture->height0 || height > dst->texture->height0 - y) {
        errno = EINVAL;
        gpu_failed("invalid depth/stencil clear");
        return;
    }
    /* A full write can use the existing GPU fill; partial/aspect-only
     * writes must preserve the other pixels or packed component. */
    if (!x && !y && width == dst->texture->width0 &&
        height == dst->texture->height0 &&
        (flags == PIPE_CLEAR_DEPTHSTENCIL ||
         (format == PIPE_FORMAT_Z24X8_UNORM && flags == PIPE_CLEAR_DEPTH) ||
         (stencil_only && flags == PIPE_CLEAR_STENCIL))) {
        struct opengpu_resource *res = opengpu_resource(dst->texture);
        struct pipe_opengpu_fence *fence = NULL;
        uint64_t bytes = pipe_opengpu_resource_size(res->gpu);
        uint32_t pattern = stencil_only ? (uint32_t)(uint8_t)stencil * 0x01010101u :
            util_pack_z_stencil(format, depth, (uint8_t)stencil);

        if (pipe_opengpu_fill(ctx->gpu, res->gpu, 0, bytes, pattern, &fence) ||
            pipe_opengpu_fence_finish(ctx->gpu, fence, ctx->fence_timeout_ms))
            gpu_failed("depth/stencil clear failed");
        pipe_opengpu_fence_reference(&fence, NULL);
        return;
    }

    /* Use the storage format for read-modify-write: a depth-only view of
     * Z24S8 must retain the backing resource's stencil byte. */
    storage = *dst;
    storage.format = format;
    util_clear_depth_stencil(pipe, &storage, flags, depth, stencil,
                             x, y, width, height);
}

static void clear(struct pipe_context *pipe, unsigned buffers,
                  const struct pipe_scissor_state *scissor,
                  const union pipe_color_union *color, double depth,
                  unsigned stencil)
{
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_opengpu_fence *fence = NULL;
    unsigned x = 0, y = 0, maxx = ctx->width, maxy = ctx->height;

    if (conditional_render_discards(ctx))
        return;
    if (scissor) {
        x = scissor->minx;
        y = scissor->miny;
        if (maxx > scissor->maxx)
            maxx = scissor->maxx;
        if (maxy > scissor->maxy)
            maxy = scissor->maxy;
    }
    if (x >= maxx || y >= maxy)
        return;
    if (wait_joint_draw(ctx)) {
        gpu_failed("pending joint draw before clear");
        return;
    }
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->cbufs); ++i) {
        struct pipe_surface *surface = ctx->cbufs[i];
        const unsigned bit = PIPE_CLEAR_COLOR0 << i;
        if (!(buffers & bit) || !surface || !surface->texture)
            continue;
        struct opengpu_resource *resource = opengpu_resource(surface->texture);
        if (!resource->joint_color)
            continue;
        if (clear_joint_color(ctx, ctx->cbufs[i], color, x, y, maxx - x, maxy - y))
            gpu_failed("joint color clear failed");
        buffers &= ~bit;
    }
#endif
    if ((buffers & PIPE_CLEAR_COLOR0) && color && ctx->cbufs[0] &&
        ctx->cbufs[0]->texture && !x && !y &&
        ctx->cbufs[0]->format == ctx->cbufs[0]->texture->format &&
        maxx == ctx->cbufs[0]->width && maxy == ctx->cbufs[0]->height) {
        struct opengpu_resource *res = opengpu_resource(ctx->cbufs[0]->texture);
        uint64_t pitch = pipe_opengpu_resource_pitch(res->gpu);
        float rgba[4] = { color->f[0], color->f[1], color->f[2], color->f[3] };

        if (!pitch)
            pitch = (uint64_t)ctx->width * 4u;
        if ((pitch * ctx->height) & 63u) {
            /* GPU fill requires whole cache lines. Keep bytes beyond the
             * image untouched, including padding on imported resources. */
            util_clear_render_target(pipe, ctx->cbufs[0], color, 0, 0, maxx, maxy);
        } else {
            ctx->clear_pattern = pack_color(rgba);
            if (pipe_opengpu_clear(ctx->gpu, ctx->clear_pattern, &fence) ||
                pipe_opengpu_fence_finish(ctx->gpu, fence,
                                          ctx->fence_timeout_ms))
                gpu_failed("colour clear failed");
            pipe_opengpu_fence_reference(&fence, NULL);
        }
    } else if ((buffers & PIPE_CLEAR_COLOR0) && color && ctx->cbufs[0] &&
               ctx->cbufs[0]->texture) {
        util_clear_render_target(pipe, ctx->cbufs[0], color,
                                 x, y, maxx - x, maxy - y);
    }
    for (unsigned i = 1; color && i < ARRAY_SIZE(ctx->cbufs); ++i) {
        struct pipe_surface *surface = ctx->cbufs[i];
        if ((buffers & (PIPE_CLEAR_COLOR0 << i)) && surface && surface->texture)
            util_clear_render_target(pipe, surface, color, x, y, maxx - x, maxy - y);
    }
    if ((buffers & (PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL)) && ctx->zsbuf &&
        ctx->zsbuf->texture)
        clear_depth_stencil(pipe, ctx->zsbuf, buffers, depth, stencil,
                            x, y, maxx - x, maxy - y, false);
}

static const uint8_t *attrib_ptr(struct opengpu_context *ctx, unsigned index,
                                 unsigned vertex, unsigned *comps)
{
    const struct pipe_vertex_element *ve;
    const struct pipe_vertex_buffer *vb;
    const struct util_format_description *desc;
    struct pipe_resource *resource = NULL;
    const uint8_t *base;
    uint64_t off, vertex_offset, bytes, capacity;

    if (index >= ctx->nr_ve)
        return NULL;
    ve = &ctx->ve[index];
    if (ve->vertex_buffer_index >= ARRAY_SIZE(ctx->vb) || ve->instance_divisor ||
        !opengpu_vertex_format_supported(ve->src_format))
        return NULL;
    desc = util_format_description(ve->src_format);
    if (!desc || !desc->nr_channels || desc->nr_channels > 4 ||
        desc->block.width != 1 || desc->block.height != 1 ||
        !desc->block.bits || (desc->block.bits & 7u))
        return NULL;
    *comps = desc->nr_channels;
    bytes = desc->block.bits / 8u;
    vb = &ctx->vb[ve->vertex_buffer_index];
    if (vb->is_user_buffer) {
        base = vb->buffer.user;
    } else if ((resource = vb->buffer.resource) && resource->target == PIPE_BUFFER) {
        base = pipe_opengpu_resource_map(opengpu_resource(resource)->gpu);
    } else {
        return NULL;
    }
    if (!base)
        return NULL;
    off = (uint64_t)vb->buffer_offset + ve->src_offset;
    vertex_offset = (uint64_t)vertex * vb->stride;
    if (vertex_offset > UINT64_MAX - off)
        return NULL;
    off += vertex_offset;
    if (off > SIZE_MAX || bytes > SIZE_MAX - (size_t)off ||
        (uintptr_t)base > UINTPTR_MAX - (uintptr_t)off ||
        bytes > UINTPTR_MAX - ((uintptr_t)base + (uintptr_t)off))
        return NULL;
    if (resource) {
        capacity = pipe_opengpu_resource_size(opengpu_resource(resource)->gpu);
        if (off > resource->width0 || bytes > resource->width0 - off ||
            off > capacity || bytes > capacity - off)
            return NULL;
    }
    return base + (size_t)off;
}

static int load_vertex(const uint8_t *ptr, enum pipe_format format, float out[4])
{
    const struct util_format_description *desc;
    const struct util_format_unpack_description *unpack;
    union { float f[4]; uint32_t u[4]; int32_t i[4]; } value;
    _Alignas(16) uint8_t packed[16] = {0};

    if (!ptr || !opengpu_vertex_format_supported(format))
        return -1;
    desc = util_format_description(format);
    unpack = util_format_unpack_description(format);
    if (!desc || !unpack || !unpack->unpack_rgba || !desc->block.bits ||
        (desc->block.bits & 7u) || desc->block.bits > sizeof(packed) * 8u)
        return -1;
    /* The source can end at the exact resource boundary or be unaligned.
     * Decode from a padded, aligned local copy rather than letting a format
     * unpacker read beyond the element or use an unaligned typed access. */
    memcpy(packed, ptr, desc->block.bits / 8u);
    unpack->unpack_rgba(&value, packed, 1);
    if (desc->channel[0].pure_integer) {
        for (unsigned i = 0; i < 4; i++)
            out[i] = desc->channel[0].type == UTIL_FORMAT_TYPE_SIGNED ?
                     (float)value.i[i] : (float)value.u[i];
    } else {
        memcpy(out, value.f, sizeof(value.f));
        /* Mesa's image-format unpackers can return below -1 for the most
         * negative SNORM code; vertex normalization clamps that endpoint. */
        if (desc->is_snorm)
            for (unsigned i = 0; i < 4; i++)
                if (out[i] < -1.0f)
                    out[i] = -1.0f;
    }
    return 0;
}

static const struct opengpu_link *find_link(const struct opengpu_shader *vs,
                                            int semantic, int index)
{
    int i;

    for (i = 0; i < vs->nlink; i++) {
        if (vs->link[i].semantic == semantic && vs->link[i].index == index)
            return &vs->link[i];
    }
    return NULL;
}

/* The hardware sampler consumes packed rows. Imported window images can
 * retain scanout padding, so synchronize their producer before packing data.
 * Draws in this context wait for completion before reusing the upload GEM. */
static bool sampler_view_identity(const struct pipe_sampler_view *view)
{
    return view && view->swizzle_r == PIPE_SWIZZLE_X &&
           view->swizzle_g == PIPE_SWIZZLE_Y &&
           view->swizzle_b == PIPE_SWIZZLE_Z &&
           view->swizzle_a == PIPE_SWIZZLE_W;
}

static int sampler_texture_format(const struct pipe_sampler_view *view)
{
    int format = view ? opengpu_format(view->format) : -1;

    if (format < 0 || sampler_view_identity(view))
        return format;
    return OPENGPU_FORMAT_RGBA8;
}

static struct pipe_opengpu_resource *prepare_sample_texture(
    struct opengpu_context *ctx, struct pipe_opengpu_resource *source,
    uint32_t width, uint32_t height, const struct pipe_sampler_view *view)
{
    struct pipe_opengpu_screen *screen = opengpu_screen_gpu(ctx->base.screen);
    struct pipe_opengpu_fence *fence = NULL;
    uint32_t pitch;
    uint64_t row = (uint64_t)width * 4u;
    uint64_t source_bytes;
    int format = view ? opengpu_format(view->format) : -1;
    bool identity = sampler_view_identity(view);
    void *destination;
    int status;

    if (!source) {
        errno = EINVAL;
        return NULL;
    }
    pitch = pipe_opengpu_resource_pitch(source);
    source_bytes = pipe_opengpu_resource_size(source);
    if (!width || !height || format < 0 || row > pitch || source_bytes > SIZE_MAX ||
        view->swizzle_r > PIPE_SWIZZLE_1 || view->swizzle_g > PIPE_SWIZZLE_1 ||
        view->swizzle_b > PIPE_SWIZZLE_1 || view->swizzle_a > PIPE_SWIZZLE_1 ||
        (uint64_t)(height - 1u) * pitch + row > source_bytes) {
        errno = EINVAL;
        return NULL;
    }
    if (row == pitch && identity)
        return source;
    if (!ctx->sample_upload ||
        pipe_opengpu_resource_width(ctx->sample_upload) != width ||
        pipe_opengpu_resource_height(ctx->sample_upload) != height) {
        if (ctx->sample_upload)
            pipe_opengpu_resource_destroy(screen, ctx->sample_upload);
        ctx->sample_upload = pipe_opengpu_resource_create_linear(screen, width, height);
        if (!ctx->sample_upload)
            return NULL;
    }
    /* The invalidate job waits for prior GPU writers and makes their rows
     * visible to this CPU upload; copying before that fence would race them. */
    status = pipe_opengpu_invalidate(ctx->gpu, source, 0, source_bytes, &fence);
    if (!status)
        status = pipe_opengpu_fence_finish(ctx->gpu, fence, ctx->fence_timeout_ms);
    pipe_opengpu_fence_reference(&fence, NULL);
    if (status)
        return NULL;
    if (pipe_opengpu_resource_size(ctx->sample_upload) > SIZE_MAX) {
        errno = EINVAL;
        return NULL;
    }
    destination = pipe_opengpu_resource_map(ctx->sample_upload);
    if (identity) {
        status = opengpu_texture_pack_rows(destination,
            pipe_opengpu_resource_size(ctx->sample_upload),
            pipe_opengpu_resource_map(source), source_bytes, width, height, pitch);
    } else {
        const uint8_t swizzle[4] = { view->swizzle_r, view->swizzle_g,
                                     view->swizzle_b, view->swizzle_a };
        _Static_assert(PIPE_SWIZZLE_X == 0 && PIPE_SWIZZLE_Y == 1 &&
                       PIPE_SWIZZLE_Z == 2 && PIPE_SWIZZLE_W == 3 &&
                       PIPE_SWIZZLE_0 == 4 && PIPE_SWIZZLE_1 == 5,
                       "texture swizzle selectors");
        status = opengpu_texture_swizzle_rows(destination,
            pipe_opengpu_resource_size(ctx->sample_upload),
            pipe_opengpu_resource_map(source), source_bytes, width, height, pitch,
            format == OPENGPU_FORMAT_BGRA8 || format == OPENGPU_FORMAT_BGRX8,
            format == OPENGPU_FORMAT_RGBX8 || format == OPENGPU_FORMAT_BGRX8,
            swizzle);
    }
    if (status) {
        errno = EINVAL;
        return NULL;
    }
    /* This private upload is always sampled through an uncached binding.
     * Order coherent DMA stores before publishing that binding to the GPU. */
    __sync_synchronize();
    return ctx->sample_upload;
}

static int pack_one(struct opengpu_context *ctx, unsigned vertex,
                    const struct opengpu_shader *vs,
                    const struct opengpu_shader *fs, struct hw_vertex *out)
{
    const struct pipe_vertex_element *ve;
    const struct opengpu_link *link = NULL;
    const uint8_t *ptr;
    unsigned comps = 0;
    float p[4] = { 0, 0, 0, 1 };
    float c[4] = { 1, 1, 1, 1 };
    float uv[2] = { 0, 0 };

    if (vs->const_position) {
        if (opengpu_stage_const_position(ctx->vs_block, ctx->vs_block_n, p))
            return -1;
    } else {
        ptr = attrib_ptr(ctx, (unsigned)vs->pos_src, vertex, &comps);
        if (!ptr)
            return -1;
        ve = &ctx->ve[vs->pos_src];
        if (load_vertex(ptr, ve->src_format, p))
            return -1;
    }
    if (fs->samples)
        link = find_link(vs, fs->sample_sem, fs->sample_sem_index);
    else if (!fs->color_imm && fs->color_sem >= 0)
        link = find_link(vs, fs->color_sem, fs->color_sem_index);
    if (fs->color_imm)
        memcpy(c, fs->color, sizeof(c));
    else if (link && link->imm)
        memcpy(c, link->value, sizeof(c));
    else if (!fs->samples && link && link->src >= 0) {
        unsigned cc = 0;
        const uint8_t *cp = attrib_ptr(ctx, (unsigned)link->src, vertex, &cc);

        if (!cp || load_vertex(cp, ctx->ve[link->src].src_format, c))
            return -1;
    } else if (!fs->samples && !fs->color_imm && !fs->color_const && !fs->alu) {
        return -1;
    }
    if (fs->color_const && !fs->modulate) {
        if (!ctx->fs_const_set)
            return -1;
        if (fs->color_const_chan >= 0) {
            float s = ctx->fs_const[fs->color_const_chan];

            c[0] = c[1] = c[2] = c[3] = s;
        } else {
            memcpy(c, ctx->fs_const, sizeof(c));
        }
    }
    if (fs->samples) {
        unsigned uc = 0;
        const uint8_t *up;

        if (!link || link->src < 0 || link->imm)
            return -1;
        up = attrib_ptr(ctx, (unsigned)link->src, vertex, &uc);
        float coords[4];

        if (!up || uc < 2 || load_vertex(up, ctx->ve[link->src].src_format, coords))
            return -1;
        /* The legacy input format is signed Q16.16. Avoid undefined float to
         * integer conversion and silent saturation before repeat normalization. */
        if (!isfinite(coords[0]) || !isfinite(coords[1]) ||
            coords[0] < -32768.0f || coords[0] >= 32768.0f ||
            coords[1] < -32768.0f || coords[1] >= 32768.0f)
            return -1;
        uv[0] = coords[0];
        uv[1] = coords[1];
    }
    if (fs->modulate) {
        if (fs->color_const) {
            if (!ctx->fs_const_set)
                return -1;
            if (fs->color_const_chan >= 0) {
                float s = ctx->fs_const[fs->color_const_chan];

                c[0] = c[1] = c[2] = c[3] = s;
            } else {
                memcpy(c, ctx->fs_const, sizeof(c));
            }
        } else {
            const struct opengpu_link *clink =
                find_link(vs, fs->color_sem, fs->color_sem_index);
            unsigned cc = 0;
            const uint8_t *cp;

            if (!clink || clink->imm || clink->src < 0)
                return -1;
            cp = attrib_ptr(ctx, (unsigned)clink->src, vertex, &cc);
            if (!cp || load_vertex(cp, ctx->ve[clink->src].src_format, c))
                return -1;
        }
    }
    if (vs->mvp) {
        /* The vertex core multiplies these floats. Q16.16 is its output. */
        memcpy(&out->x, &p[0], sizeof(out->x));
        memcpy(&out->y, &p[1], sizeof(out->y));
        memcpy(&out->z, &p[2], sizeof(out->z));
        memcpy(&out->w, &p[3], sizeof(out->w));
    } else {
        out->x = q16(p[0]);
        out->y = q16(p[1]);
        out->z = q16(p[2]);
        out->w = q16(p[3]);
    }
    out->color = pack_color(c);
    out->depth = 0x10;
    out->u = (uint32_t)q16(uv[0]);
    /* Mesa's transfer path and the sampler both address the first texture
     * row at V=0. Framebuffer presentation must not reverse texture data. */
    out->v = (uint32_t)q16(uv[1]);
    return 0;
}

struct opengpu_viewport {
    int16_t x, y;
    uint16_t width, height;
    bool flip_y;
};

/* A zero-area viewport is a no-op. Return 1 for that case, 0 for a usable
 * viewport and -1 for an unsupported transform or an older host. */
static int prepare_viewport(const struct opengpu_context *ctx, bool supported,
                            struct opengpu_viewport *out, bool *enabled)
{
    const struct pipe_viewport_state *v = &ctx->viewport;
    double width, height, x, y;
    struct opengpu_viewport next;

    *enabled = false;
    if (!ctx->viewport_set)
        return 0;
    width = (double)v->scale[0] * 2.0;
    height = fabs((double)v->scale[1]) * 2.0;
    x = (double)v->translate[0] - v->scale[0];
    y = (double)v->translate[1] - fabs((double)v->scale[1]);
    if (!isfinite(width) || !isfinite(height) || width < 0) {
        errno = EOPNOTSUPP;
        return -1;
    }
    if (!width || !height)
        return 1;
    if (!isfinite(x) || !isfinite(y) || width > UINT16_MAX || height > UINT16_MAX ||
        x < INT16_MIN || x > INT16_MAX || y < INT16_MIN || y > INT16_MAX ||
        trunc(width) != width || trunc(height) != height || trunc(x) != x || trunc(y) != y) {
        errno = EOPNOTSUPP;
        return -1;
    }
    next.x = (int16_t)x; next.y = (int16_t)y;
    next.width = (uint16_t)width; next.height = (uint16_t)height;
    next.flip_y = v->scale[1] < 0;
    if (!supported && (next.x || next.y || next.width != ctx->width ||
                       next.height != ctx->height)) {
        errno = EOPNOTSUPP;
        return -1;
    }
    *out = next;
    *enabled = supported;
    return 0;
}

static void emit_viewport(struct drm_opengpu_vertex_draw *draw,
                          const struct opengpu_viewport *viewport, bool enabled)
{
    if (!enabled)
        return;
    draw->state |= OPENGPU_DRAW_STATE_VIEWPORT;
    if (viewport->flip_y)
        draw->state |= OPENGPU_DRAW_STATE_VIEWPORT_FLIP_Y;
    draw->reserved0[0] = (uint16_t)viewport->x | ((uint32_t)(uint16_t)viewport->y << 16);
    draw->reserved0[1] = viewport->width | ((uint32_t)viewport->height << 16);
}

struct opengpu_depth_range {
    uint32_t near, far;
};

/* Mesa supplies scale/translation rather than the original GL endpoints.
 * Permit one float-rounding margin at the clamped [0, 1] boundaries. */
static int prepare_depth_range(const struct opengpu_context *ctx, bool supported,
                               struct opengpu_depth_range *out, bool *enabled)
{
    double near, far;
    *enabled = false;
    if (!ctx->viewport_set || ctx->depth_range_supported)
        return 0;
    near = (double)ctx->viewport.translate[2] - ctx->viewport.scale[2];
    far = (double)ctx->viewport.translate[2] + ctx->viewport.scale[2];
    if (!supported || !isfinite(near) || !isfinite(far) ||
        near < -2.0 * FLT_EPSILON || near > 1.0 + 2.0 * FLT_EPSILON ||
        far < -2.0 * FLT_EPSILON || far > 1.0 + 2.0 * FLT_EPSILON) {
        errno = EOPNOTSUPP;
        return -1;
    }
    if (near < 0) near = 0; else if (near > 1) near = 1;
    if (far < 0) far = 0; else if (far > 1) far = 1;
    out->near = (uint32_t)(near * 16777215.0 + 0.5);
    out->far = (uint32_t)(far * 16777215.0 + 0.5);
    *enabled = true;
    return 0;
}

static void emit_depth_range(struct drm_opengpu_vertex_draw *draw,
                             const struct opengpu_depth_range *range, bool enabled)
{
    if (!enabled) return;
    draw->state |= OPENGPU_DRAW_STATE_DEPTH_RANGE;
    draw->reserved0[2] = range->near;
    draw->reserved0[3] = range->far;
}

static int hw_cull(const struct pipe_rasterizer_state *rast,
                   bool viewport_y_positive, uint32_t *cull)
{
    unsigned face = rast->cull_face;

    /* Mesa flips front_ccw for bottom-origin FBOs, expecting the Gallium
     * viewport transform to apply the corresponding orientation. The legacy
     * host instead maps clip coordinates directly to a bottom-origin target. */
    if ((!rast->front_ccw) != viewport_y_positive) {
        if (face == PIPE_FACE_FRONT)
            face = PIPE_FACE_BACK;
        else if (face == PIPE_FACE_BACK)
            face = PIPE_FACE_FRONT;
    }
    if (face == PIPE_FACE_NONE) {
        *cull = GPU_CULL_NONE;
        return 0;
    }
    if (face == PIPE_FACE_BACK) {
        *cull = GPU_CULL_BACK;
        return 0;
    }
    if (face == PIPE_FACE_FRONT) {
        *cull = GPU_CULL_FRONT;
        return 0;
    }
    if (face == PIPE_FACE_FRONT_AND_BACK) {
        *cull = GPU_CULL_FRONT_AND_BACK;
        return 0;
    }
    return -1;
}

/* Mesa compares use GL enum order. The render and stencil comparator uses
 * the different order documented in HOST_INTERFACE.md and gpu_abi.h. */
static int hw_compare(unsigned pipe_func, unsigned *func)
{
    switch (pipe_func) {
    case PIPE_FUNC_NEVER:    *func = GPU_DEPTH_FUNC_NEVER; break;
    case PIPE_FUNC_LESS:     *func = GPU_DEPTH_FUNC_LESS; break;
    case PIPE_FUNC_EQUAL:    *func = GPU_DEPTH_FUNC_EQUAL; break;
    case PIPE_FUNC_LEQUAL:   *func = GPU_DEPTH_FUNC_LEQUAL; break;
    case PIPE_FUNC_GREATER:  *func = GPU_DEPTH_FUNC_GREATER; break;
    case PIPE_FUNC_NOTEQUAL: *func = GPU_DEPTH_FUNC_NOTEQUAL; break;
    case PIPE_FUNC_GEQUAL:   *func = GPU_DEPTH_FUNC_GEQUAL; break;
    case PIPE_FUNC_ALWAYS:   *func = GPU_DEPTH_FUNC_ALWAYS; break;
    default: return -1;
    }
    return 0;
}

static int hw_depth(const struct pipe_depth_stencil_alpha_state *dsa,
                    uint32_t *bits)
{
    unsigned func;
    *bits = 0;
    if (!dsa->depth_enabled)
        return 0;
    if (hw_compare(dsa->depth_func, &func))
        return -1;
    *bits = OPENGPU_DRAW_STATE_DEPTH_TEST |
            (func << OPENGPU_DRAW_STATE_DEPTH_FUNC_SHIFT);
    if (dsa->depth_writemask)
        *bits |= OPENGPU_DRAW_STATE_DEPTH_WRITE;
    return 0;
}

static int hw_stencil_op(unsigned pipe_op, unsigned *op)
{
    switch (pipe_op) {
    case PIPE_STENCIL_OP_KEEP:      *op = GPU_STENCIL_OP_KEEP; break;
    case PIPE_STENCIL_OP_ZERO:      *op = GPU_STENCIL_OP_ZERO; break;
    case PIPE_STENCIL_OP_REPLACE:   *op = GPU_STENCIL_OP_REPLACE; break;
    case PIPE_STENCIL_OP_INCR:      *op = GPU_STENCIL_OP_INCR; break;
    case PIPE_STENCIL_OP_DECR:      *op = GPU_STENCIL_OP_DECR; break;
    case PIPE_STENCIL_OP_INCR_WRAP: *op = GPU_STENCIL_OP_INCRWRAP; break;
    case PIPE_STENCIL_OP_DECR_WRAP: *op = GPU_STENCIL_OP_DECRWRAP; break;
    case PIPE_STENCIL_OP_INVERT:    *op = GPU_STENCIL_OP_INVERT; break;
    default: return -1;
    }
    return 0;
}

static int hw_stencil(const struct pipe_depth_stencil_alpha_state *dsa,
                      const struct pipe_stencil_ref *ref,
                      uint32_t *config, uint32_t *reference, uint32_t *state)
{
    unsigned func, fail, zfail, zpass;

    *config = *reference = *state = 0;
    if (!dsa->stencil[0].enabled)
        return 0;
    if (hw_compare(dsa->stencil[0].func, &func) ||
        hw_stencil_op(dsa->stencil[0].fail_op, &fail) ||
        hw_stencil_op(dsa->stencil[0].zfail_op, &zfail) ||
        hw_stencil_op(dsa->stencil[0].zpass_op, &zpass))
        return -1;
    *config = func |
              (fail << OPENGPU_DRAW_STENCIL_FAIL_SHIFT) |
              (zfail << OPENGPU_DRAW_STENCIL_ZFAIL_SHIFT) |
              (zpass << OPENGPU_DRAW_STENCIL_ZPASS_SHIFT);
    *reference = ref->ref_value[0] |
        ((uint32_t)dsa->stencil[0].valuemask << OPENGPU_DRAW_STENCIL_RMASK_SHIFT) |
        ((uint32_t)dsa->stencil[0].writemask << OPENGPU_DRAW_STENCIL_WMASK_SHIFT);
    *state = OPENGPU_DRAW_STATE_STENCIL_TEST;
    return 0;
}

struct vertex_bind_request {
    struct pipe_opengpu_context *gpu;
    struct pipe_opengpu_resource *buffer;
    uint32_t stride, bytes;
};

static int bind_uploaded_vertices(void *data)
{
    struct vertex_bind_request *request = data;
    return pipe_opengpu_set_vertex_buffer(request->gpu, request->buffer,
                                          request->stride, request->bytes);
}

struct opengpu_index_source {
    const uint8_t *data;
    uint64_t bytes;
    bool bounded;
};

static int index_source_init(struct pipe_context *pipe,
                             const struct pipe_draw_info *info,
                             struct opengpu_index_source *source)
{
    *source = (struct opengpu_index_source){0};
    if (info->has_user_indices) {
        source->data = info->index.user;
    } else if (info->index.resource) {
        struct pipe_resource *resource = info->index.resource;
        struct pipe_opengpu_resource *gpu;
        uint64_t capacity;

        if (resource->screen != pipe->screen || resource->target != PIPE_BUFFER)
            return -1;
        gpu = opengpu_resource(resource)->gpu;
        capacity = pipe_opengpu_resource_size(gpu);
        source->data = pipe_opengpu_resource_map(gpu);
        source->bytes = capacity < resource->width0 ? capacity : resource->width0;
        source->bounded = true;
    }
    return source->data ? 0 : -1;
}

/* Decode through memcpy: user and mapped index buffers need not be naturally
 * aligned. Bounds apply even when the logical buffer has zero bytes. */
static int index_source_read(const struct opengpu_index_source *source,
                             unsigned size, uint64_t index, int bias,
                             unsigned *vertex)
{
    uint64_t offset;
    uintptr_t address;
    uint32_t raw;
    int64_t biased;

    if (!source->data || (size != 1 && size != 2 && size != 4) ||
        index > UINT64_MAX / size)
        return -1;
    offset = index * size;
    if ((source->bounded && (offset > source->bytes || size > source->bytes - offset)) ||
        offset > SIZE_MAX || (uintptr_t)source->data > UINTPTR_MAX - offset ||
        (uintptr_t)source->data + offset > UINTPTR_MAX - size)
        return -1;
    address = (uintptr_t)source->data + (uintptr_t)offset;
    if (size == 1) {
        uint8_t value;
        memcpy(&value, (const void *)address, sizeof(value));
        raw = value;
    } else if (size == 2) {
        uint16_t value;
        memcpy(&value, (const void *)address, sizeof(value));
        raw = value;
    } else {
        memcpy(&raw, (const void *)address, sizeof(raw));
    }
    biased = (int64_t)raw + bias;
    if (biased < 0 || biased > UINT32_MAX)
        return -2;
    *vertex = (unsigned)biased;
    return 0;
}

/* Return the source vertex or index element for a triangle-list upload.
 * Strip parity is relative to the beginning of this draw, not its start
 * offset, and is preserved across staging batches. */
static uint64_t triangle_source_offset(enum pipe_prim_type mode,
                                       unsigned triangle, unsigned corner)
{
    if (mode == PIPE_PRIM_TRIANGLES)
        return (uint64_t)triangle * 3u + corner;
    if (mode == PIPE_PRIM_TRIANGLE_STRIP)
        return (uint64_t)triangle +
               ((triangle & 1u) && corner < 2u ? 1u - corner : corner);
    return corner ? (uint64_t)triangle + corner : 0;
}

/* A single per-draw mode is exact only when minification and magnification
 * select the same in-level filter. Older hosts must not silently sample a
 * nearest request as bilinear. */
static int fragment_sampler_mode(const struct opengpu_context *ctx,
                                 bool nearest_supported, bool axis_supported, bool mirror_supported,
                                 bool *nearest, bool *clamp_s, bool *clamp_t,
                                 bool *mirror_s, bool *mirror_t)
{
    *nearest = false;
    *clamp_s = *clamp_t = true;
    *mirror_s = *mirror_t = false;
    if (!ctx->fs_sampler_bound)
        return 0;
    if (ctx->fs_sampler.unnormalized_coords ||
        (ctx->fs_sampler.wrap_s != PIPE_TEX_WRAP_REPEAT &&
         ctx->fs_sampler.wrap_s != PIPE_TEX_WRAP_CLAMP_TO_EDGE &&
         ctx->fs_sampler.wrap_s != PIPE_TEX_WRAP_MIRROR_REPEAT) ||
        (ctx->fs_sampler.wrap_t != PIPE_TEX_WRAP_REPEAT &&
         ctx->fs_sampler.wrap_t != PIPE_TEX_WRAP_CLAMP_TO_EDGE &&
         ctx->fs_sampler.wrap_t != PIPE_TEX_WRAP_MIRROR_REPEAT) ||
        (!mirror_supported && (ctx->fs_sampler.wrap_s == PIPE_TEX_WRAP_MIRROR_REPEAT ||
                               ctx->fs_sampler.wrap_t == PIPE_TEX_WRAP_MIRROR_REPEAT)) ||
        (ctx->fs_sampler.wrap_s != ctx->fs_sampler.wrap_t && !axis_supported)) {
        errno = EOPNOTSUPP;
        return -1;
    }
    *mirror_s = ctx->fs_sampler.wrap_s == PIPE_TEX_WRAP_MIRROR_REPEAT;
    *mirror_t = ctx->fs_sampler.wrap_t == PIPE_TEX_WRAP_MIRROR_REPEAT;
    /* Reflected coordinates use the clamp backend for their edge taps. */
    *clamp_s = ctx->fs_sampler.wrap_s != PIPE_TEX_WRAP_REPEAT;
    *clamp_t = ctx->fs_sampler.wrap_t != PIPE_TEX_WRAP_REPEAT;
    if (ctx->fs_sampler.min_img_filter != ctx->fs_sampler.mag_img_filter) {
        errno = EOPNOTSUPP;
        return -1;
    }
    *nearest = ctx->fs_sampler.min_img_filter == PIPE_TEX_FILTER_NEAREST;
    if (*nearest && !nearest_supported) {
        errno = EOPNOTSUPP;
        return -1;
    }
    return 0;
}

/* Repeating texture coordinates may be translated by the same whole number of
 * periods for every vertex of a triangle. This keeps the legacy interpolator's
 * unsigned Q16.16 inputs nonnegative without wrapping vertices independently. */
static int prepare_sampler_coordinates(struct hw_vertex *verts, unsigned count,
                                       bool clamp_s, bool clamp_t, bool mirror_s, bool mirror_t,
                                       bool biased_clamp,
                                       uint32_t *sampler_bias)
{
    unsigned tri, axis, v;
    if (count % 3u || ((biased_clamp || mirror_s || mirror_t) && !sampler_bias) ||
        (mirror_s && !clamp_s) || (mirror_t && !clamp_t))
        return -1;
    if (sampler_bias)
        *sampler_bias = 0;
    for (tri = 0; tri < count; tri += 3) {
        for (axis = 0; axis < 2; axis++) {
            int64_t value[3], minimum, maximum, shift = 0;
            for (v = 0; v < 3; v++) {
                uint32_t raw = axis ? verts[tri + v].v : verts[tri + v].u;
                value[v] = raw < 0x80000000u ? raw : (int64_t)raw - 0x100000000ll;
            }
            bool mirror = axis ? mirror_t : mirror_s;
            if (mirror || (biased_clamp && (axis ? clamp_t : clamp_s))) {
                *sampler_bias |= mirror ? (axis ? OPENGPU_DRAW_SAMPLER_MIRROR_V :
                                                   OPENGPU_DRAW_SAMPLER_MIRROR_U) :
                                          (axis ? OPENGPU_DRAW_SAMPLER_BIASED_CLAMP_V :
                                                   OPENGPU_DRAW_SAMPLER_BIASED_CLAMP_U);
                for (v = 0; v < 3; v++) {
                    uint32_t encoded = (uint32_t)(value[v] + 0x80000000ll);
                    if (axis)
                        verts[tri + v].v = encoded;
                    else
                        verts[tri + v].u = encoded;
                }
                continue;
            }
            minimum = MIN2(value[0], MIN2(value[1], value[2]));
            maximum = MAX2(value[0], MAX2(value[1], value[2]));
            if (minimum < 0) {
                if (axis ? clamp_t : clamp_s) {
                    /* All interpolated coordinates are at or below the edge.
                     * They therefore sample exactly the zero edge, including
                     * under perspective interpolation. Clamping only some
                     * vertices would alter a triangle that crosses the edge. */
                    if (maximum > 0)
                        return -1;
                    value[0] = value[1] = value[2] = 0;
                } else {
                    shift = ((-minimum + 65535) / 65536) * 65536;
                }
            }
            for (v = 0; v < 3; v++) {
                int64_t translated = value[v] + shift;
                if (translated < 0 || translated > UINT32_MAX)
                    return -1;
                if (axis)
                    verts[tri + v].v = (uint32_t)translated;
                else
                    verts[tri + v].u = (uint32_t)translated;
            }
        }
    }
    return 0;
}

static void draw_vbo_impl(struct pipe_context *pipe,
                          const struct pipe_draw_info *info,
                          unsigned drawid_offset,
                          const struct pipe_draw_indirect_info *indirect,
                          const struct pipe_draw_start_count_bias *draws,
                          unsigned num_draws)
{
    struct opengpu_context *ctx = octx(pipe);
    struct opengpu_index_source index_source = {0};
    struct opengpu_viewport viewport = {0};
    struct opengpu_depth_range depth_range = {0};
    struct opengpu_blend_plan blend_plan;
    unsigned index_size = info->index_size;
    unsigned draw_i;
    bool viewport_enabled = false;
    bool depth_range_enabled = false;
    bool sample_nearest = false, sample_clamp_s = true, sample_clamp_t = true;
    bool sample_mirror_s = false, sample_mirror_t = false;
    unsigned batch_capacity = opengpu_shader_resource_batch(
        pipe_opengpu_screen_shader_config(opengpu_screen_gpu(pipe->screen)));

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (ctx->zsbuf && opengpu_resource(ctx->zsbuf->texture)->joint_depth) {
        reject("joint depth attachments require a native draw");
        return;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->cbufs); ++i) {
        struct pipe_surface *surface = ctx->cbufs[i];
        if (surface && surface->texture && opengpu_resource(surface->texture)->joint_color) {
            reject("joint color attachments require a native draw");
            return;
        }
    }
#endif
    /* Match the vertex stage's whole-triangle staging capacity. The
     * descriptor follows the runtime lane/warp configuration, including
     * the historical zero-descriptor ABI. */
    batch_capacity -= batch_capacity % 3u;
    if (make_blend_plan(&ctx->blend, &blend_plan,
            pipe_opengpu_screen_constant_blend(opengpu_screen_gpu(pipe->screen)))) {
        reject("blend state does not map onto the GPU");
        return;
    }
    batch_capacity = blend_plan_batch_capacity(&ctx->blend, &blend_plan, batch_capacity);
    if (!batch_capacity) {
        reject("vertex staging capacity is smaller than one triangle");
        return;
    }

    (void)drawid_offset;
    fprintf(stderr, "opengpu: draw\n");
    if (!ctx->vs || !ctx->fs || !ctx->cbufs[0]) {
        reject("draw without a lowered shader or a colour target");
        return;
    }
    int viewport_result = prepare_viewport(ctx,
        pipe_opengpu_screen_viewport(opengpu_screen_gpu(pipe->screen)),
        &viewport, &viewport_enabled);
    if (viewport_result < 0) {
        reject("viewport needs supported bounded viewport hardware");
        return;
    }
    if (viewport_result > 0)
        return;
    if (!pipe_opengpu_screen_pixel_center(opengpu_screen_gpu(pipe->screen))) {
        reject("draw requires pixel-center rasterization hardware");
        return;
    }
    if (ctx->fs->samples && fragment_sampler_mode(ctx,
            pipe_opengpu_screen_sampler_nearest(opengpu_screen_gpu(pipe->screen)),
            pipe_opengpu_screen_sampler_axis_wrap(opengpu_screen_gpu(pipe->screen)),
            pipe_opengpu_screen_mirrored_repeat(opengpu_screen_gpu(pipe->screen)),
            &sample_nearest, &sample_clamp_s, &sample_clamp_t,
            &sample_mirror_s, &sample_mirror_t)) {
        reject("texture sampler needs supported matching filter and wrap modes");
        return;
    }
    if (ctx->dsa.depth_enabled &&
        (!pipe_opengpu_screen_clip_depth(opengpu_screen_gpu(pipe->screen)) ||
         prepare_depth_range(ctx, pipe_opengpu_screen_depth_range(opengpu_screen_gpu(pipe->screen)),
                             &depth_range, &depth_range_enabled))) {
        reject("depth testing requires clip-depth hardware and a supported depth range");
        return;
    }
    if (indirect || info->primitive_restart ||
        (info->mode != PIPE_PRIM_TRIANGLES &&
         info->mode != PIPE_PRIM_TRIANGLE_STRIP &&
         info->mode != PIPE_PRIM_TRIANGLE_FAN) ||
        (info->instance_count > 1)) {
        reject("draw needs a triangle topology without restart or instancing");
        return;
    }
    /* The hardware command is a triangle list, but does not need an index
     * buffer of its own. Expand indexed Gallium draws on the CPU while
     * packing whole triangles into the upload buffer. */
    if (index_size) {
        if (index_size != 1 && index_size != 2 && index_size != 4) {
            reject("indexed draw has an unsupported index size");
            return;
        }
        if (index_source_init(pipe, info, &index_source)) {
            reject("indexed draw has no readable index buffer");
            return;
        }
    }
    if (ctx->dsa.alpha_enabled) {
        reject("alpha test is not lowered onto the GPU yet");
        return;
    }
    for (draw_i = 0; draw_i < num_draws; draw_i++) {
        unsigned start = draws[draw_i].start;
        unsigned count = draws[draw_i].count;
        unsigned triangles = info->mode == PIPE_PRIM_TRIANGLES ? count / 3u :
                             count >= 3u ? count - 2u : 0u;
        unsigned tri;
        int sample_src_format = sampler_texture_format(ctx->fs_view);
        int sample_dst_format = opengpu_format(ctx->cbufs[0]->format);
        bool sample_swap = opengpu_apply_sample_rb_swap(
            sample_src_format, sample_dst_format,
            ctx->fs->sample_swizzle && ctx->fs_const_set &&
                ctx->fs_const[0] >= 0.5f);
        struct opengpu_sample_plan sample_plan = opengpu_lower_sample_swap(
            sample_src_format, sample_swap,
            !ctx->fs->alu && !ctx->fs->modulate && !ctx->fs->scale_const &&
                !ctx->fs->sample_alpha_one);

        /* Incomplete primitives do not discard preceding complete ones. */
        if (!triangles)
            continue;
        /* A previous sampling draw can leave the same resource bound in the
         * private pipe even when the current fragment program does not use
         * it. Keeping that slot on the submission falsely aliases a render
         * target and makes the kernel reject an otherwise valid draw. */
        if (!ctx->fs->samples && pipe_opengpu_unbind_texture(ctx->gpu)) {
            reject("unused texture unbind failed");
            return;
        }
        if (ctx->vs->mvp2) {
            if (!ctx->mvp_set || !ctx->mvp_b_set ||
                pipe_opengpu_write_vs_matrices(ctx->gpu, ctx->mvp,
                                               ctx->mvp_b)) {
                reject("vertex matrices did not reach the vertex core");
                return;
            }
            fprintf(stderr,
                    "opengpu: mvp m00=%g m03=%g m33=%g b00=%g b03=%g\n",
                    ctx->mvp[0], ctx->mvp[12], ctx->mvp[15],
                    ctx->mvp_b[0], ctx->mvp_b[12]);
        } else if (ctx->vs->mvp) {
            float staged[4];

            if (!ctx->mvp_set ||
                pipe_opengpu_write_vs_matrix(ctx->gpu, ctx->mvp)) {
                reject("vertex matrix did not reach the vertex core");
                return;
            }
            if (ctx->vs->const_position &&
                opengpu_stage_const_position(ctx->vs_block, ctx->vs_block_n,
                                             staged)) {
                reject("vertex position constant did not reach the vertex core");
                return;
            }
            fprintf(stderr, "opengpu: mvp m00=%g m03=%g m33=%g\n",
                    ctx->mvp[0], ctx->mvp[12], ctx->mvp[15]);
            if (ctx->vs->const_position)
                fprintf(stderr, "opengpu: const position %g %g %g %g\n",
                        staged[0], staged[1], staged[2], staged[3]);
        } else if (ctx->vs->alu) {
            float matrix[16];

            if (!ctx->vs_alu_set) {
                reject("vertex constant did not reach the vertex core");
                return;
            }
            memset(matrix, 0, sizeof(matrix));
            memcpy(matrix, &ctx->vs_alu_word, sizeof(ctx->vs_alu_word));
            if (pipe_opengpu_write_vs_matrix(ctx->gpu, matrix)) {
                reject("vertex constant did not reach the vertex core");
                return;
            }
        }
        if (ctx->vs->vs_opacity) {
            float s;
            uint32_t byte, word;
            unsigned chan;

            if (!ctx->vs_opacity_set) {
                reject("vertex opacity did not reach the fragment core");
                return;
            }
            s = ctx->vs_opacity;
            if (s < 0.0f)
                s = 0.0f;
            if (s > 1.0f)
                s = 1.0f;
            byte = (uint32_t)(s * 255.0f + 0.5f);
            word = 0;
            for (chan = 0; chan < 4; chan++)
                word |= byte << (8 * (3 - chan));
            if (pipe_opengpu_write_fs_uniform(ctx->gpu, word)) {
                reject("vertex opacity did not reach the fragment core");
                return;
            }
            fprintf(stderr, "opengpu: vertex opacity 0x%08x\n", word);
        }
        if (ctx->fs->sample_swizzle) {
            if (!ctx->fs_const_set) {
                reject("texture swizzle uniform did not reach the fragment core");
                return;
            }
            /* The recognized pure channel permutation can use the sampler's
             * existing native byte-order decoder. Otherwise retain the GPU
             * shader. This changes neither the texture bytes nor vector ABI. */
            if (sample_plan.shader_swizzle) {
                if (bind_shader_program(ctx, false, opengpu_fragment_swizzle,
                                         OPENGPU_FRAGMENT_SWIZZLE_BYTES))
                    reject("fragment swizzle shader bind failed");
            } else if (bind_sample_program(ctx, opengpu_fragment_sample,
                                           OPENGPU_FRAGMENT_SAMPLE_BYTES)) {
                reject("fragment sampler shader bind failed");
            }
        }
        if (ctx->fs->scale_const) {
            float s;
            uint32_t byte, word;
            unsigned chan;

            if (!ctx->fs_const_set || ctx->fs->scale_const_chan > 0) {
                reject("fragment opacity did not reach the fragment core");
                return;
            }
            word = 0;
            for (chan = 0; chan < 4; chan++) {
                if (ctx->fs->scale_const_chan == 0)
                    s = ctx->fs_const[0];
                else
                    s = ctx->fs_const[chan];
                if (s < 0.0f)
                    s = 0.0f;
                if (s > 1.0f)
                    s = 1.0f;
                byte = (uint32_t)(s * 255.0f + 0.5f);
                word |= byte << (8 * (3 - chan));
            }
            if (pipe_opengpu_write_fs_uniform(ctx->gpu, word)) {
                reject("fragment opacity did not reach the fragment core");
                return;
            }
            fprintf(stderr, "opengpu: shade 0x%08x\n", word);
        }
        if (ctx->fs->color_const && !ctx->fs->modulate &&
            !ctx->fs->scale_const) {
            uint32_t word = 0;
            unsigned chan;

            if (!ctx->fs_const_set) {
                reject("fragment colour did not reach the fragment core");
                return;
            }
            else {
                for (chan = 0; chan < 4; chan++) {
                    float s = ctx->fs->color_const_chan >= 0 ?
                        ctx->fs_const[ctx->fs->color_const_chan] :
                        ctx->fs_const[chan];
                    uint32_t byte;

                    if (s < 0.0f) s = 0.0f;
                    if (s > 1.0f) s = 1.0f;
                    byte = (uint32_t)(s * 255.0f + 0.5f);
                    /* Match vertex colours and framebuffer words: R:G:B:A. */
                    word |= byte << (8 * (3 - chan));
                }
                if (pipe_opengpu_write_fs_uniform(ctx->gpu, word)) {
                    reject("fragment colour did not reach the fragment core");
                    return;
                }
            }
        }
        if (ctx->fs->alu) {
            float block[40];
            unsigned nconst = ctx->fs->alu_nconst * 4u;
            unsigned n = nconst + ctx->fs->alu_nimm;
            unsigned upload = n > 8u ? 8u : n;
            unsigned p;

            if (nconst > ctx->fs_block_n || (n > 8u && !ctx->fs->alu_patch_n)) {
                reject("fragment constants did not reach the fragment core");
                return;
            }
            for (p = 0; p < ctx->fs->alu_patch_n; p++) {
                unsigned src = ctx->fs->alu_patch_src[p];
                float val = src < ctx->fs_block_n ? ctx->fs_block[src] : 0.f;

                opengpu_fs_patch_immediate(ctx->fs->alu_code,
                                           ctx->fs->alu_patch_at[p], val);
            }
            if (ctx->fs->alu_patch_n &&
                bind_shader_program(ctx, false, ctx->fs->alu_code,
                                    ctx->fs->alu_words * sizeof(uint32_t))) {
                reject("fragment shader bind failed");
                return;
            }
            memcpy(block, ctx->fs_block, upload * sizeof(float));
            if (ctx->fs->alu_nimm && upload > nconst)
                memcpy(block + nconst, ctx->fs->alu_imm,
                       (upload - nconst) * sizeof(float));
            if (upload && pipe_opengpu_write_fs_block(ctx->gpu, block, upload)) {
                reject("fragment constants did not reach the fragment core");
                return;
            }
        }
        for (tri = 0; tri < triangles;) {
            unsigned batch_triangles = MIN2(triangles - tri, batch_capacity / 3u);
            unsigned vertex_count = batch_triangles * 3u;
            unsigned vertex_bytes = vertex_count * sizeof(struct hw_vertex);
            struct hw_vertex *verts;
            struct drm_opengpu_vertex_draw vdraw;
            struct pipe_opengpu_fence *fence = NULL;
            uint32_t cull = 0, depth_bits = 0, blend_config = 0;
            uint32_t sampler_bias = 0;
            unsigned v;
            struct timespec prepare_start = {0}, draw_start = {0};
            struct timespec submit_end = {0}, wait_end = {0}, draw_end;
            int draw_status;

            if (ctx->trace_draws)
                clock_gettime(CLOCK_MONOTONIC, &prepare_start);
            /* Each preceding chunk has completed before this mapping is
             * reused. Pack directly into the bounded GEM upload buffer. */
            if (!ctx->packed || ctx->packed_bytes < vertex_bytes) {
                if (ctx->packed)
                    pipe_opengpu_resource_destroy(
                        opengpu_screen_gpu(ctx->base.screen), ctx->packed);
                ctx->packed_bytes = (vertex_bytes + 63u) & ~63u;
                ctx->packed = pipe_opengpu_resource_create(
                    opengpu_screen_gpu(ctx->base.screen), ctx->packed_bytes);
                if (!ctx->packed) {
                    reject("vertex buffer allocation failed");
                    return;
                }
            }
            verts = pipe_opengpu_resource_map(ctx->packed);
            if (!verts) {
                reject("vertex buffer map failed");
                return;
            }
            for (v = 0; v < vertex_count; v++) {
                uint64_t source_vertex = (uint64_t)start +
                    triangle_source_offset(info->mode, tri + v / 3u, v % 3u);
                unsigned vertex;

                if (source_vertex > UINT32_MAX) {
                    reject("vertex range overflows the GPU index format");
                    return;
                }
                vertex = (unsigned)source_vertex;
                if (index_size) {
                    int status = index_source_read(&index_source, index_size,
                                                   vertex, draws[draw_i].index_bias,
                                                   &vertex);
                    if (status == -1) {
                        reject("indexed draw exceeds the index buffer");
                        return;
                    }
                    if (status == -2) {
                        reject("indexed draw has an invalid index bias");
                        return;
                    }
                }
                if (pack_one(ctx, vertex, ctx->vs, ctx->fs, &verts[v])) {
                    reject("vertex attribute did not pack into the GPU format");
                    return;
                }
            }
            if (ctx->fs->samples &&
                prepare_sampler_coordinates(verts, vertex_count, sample_clamp_s, sample_clamp_t,
                    sample_mirror_s, sample_mirror_t,
                    pipe_opengpu_screen_biased_clamp(opengpu_screen_gpu(pipe->screen)),
                    &sampler_bias)) {
                reject("texture coordinates exceed the supported wrap range");
                return;
            }
            /* Specialize the known packed-byte modulation only after all
             * staged colours are known. Rebind the ordinary program on the
             * next non-white batch, including draws using the same FS state.
             * Keep alpha-forcing in bind_sample_program for either choice. */
            if (ctx->fs->samples && ctx->fs->modulate && !ctx->fs->scale_const &&
                !ctx->fs->alu && !ctx->fs->sample_swizzle) {
                bool all_white = vertex_count != 0;
                for (v = 0; v < vertex_count; v++)
                    all_white &= verts[v].color == UINT32_MAX;
                if (bind_sample_program(ctx,
                        all_white ? opengpu_fragment_modulate_white :
                                    opengpu_fragment_modulate,
                        all_white ? OPENGPU_FRAGMENT_MODULATE_WHITE_BYTES :
                                    OPENGPU_FRAGMENT_MODULATE_BYTES)) {
                    reject("fragment modulation shader bind failed");
                    return;
                }
                if (ctx->trace_draws)
                    fprintf(stderr, "opengpu: white modulation folded=%d vertices=%u\n",
                            all_white, vertex_count);
            }
            {
                /* Q16 vertex positions are already in the target's clip
                 * space. Scaling them by the physical mode moves every
                 * small logical surface below the viewport (for example a
                 * 60x32 GtkGLArea in the 64x64 fast mode). */
                if (pipe_opengpu_invalidate(ctx->gpu, ctx->packed, 0, ctx->packed_bytes,
                                            &fence) ||
                    pipe_opengpu_fence_finish(ctx->gpu, fence,
                                              ctx->fence_timeout_ms)) {
                    pipe_opengpu_fence_reference(&fence, NULL);
                    gpu_failed("vertex buffer invalidate failed");
                    return;
                }
                pipe_opengpu_fence_reference(&fence, NULL);
                struct vertex_bind_request request = {
                    ctx->gpu, ctx->packed, sizeof(verts[0]), vertex_bytes
                };
                /* Another client can acquire the command slot after our
                 * invalidate fence and before the bind-time invalidate. */
                if (opengpu_retry_busy(bind_uploaded_vertices, &request,
                                       ctx->fence_timeout_ms)) {
                    gpu_failed("vertex buffer bind failed");
                    return;
                }
            }
            /* A v7 viewport applies Y orientation in geometry, so the
             * legacy software-only orientation correction is unnecessary. */
            if (hw_cull(&ctx->rast, viewport_enabled ? true : ctx->viewport_y_positive, &cull) ||
                hw_depth(&ctx->dsa, &depth_bits)) {
                reject("cull or depth state does not map onto the GPU");
                return;
            }
            blend_config = blend_plan.pass[0].config;
            uint32_t stencil_config = 0, stencil_ref = 0, stencil_state = 0;
            if (hw_stencil(&ctx->dsa, &ctx->stencil_ref, &stencil_config,
                           &stencil_ref, &stencil_state)) {
                reject("stencil state does not map onto the GPU");
                return;
            }
            fprintf(stderr, "opengpu: blend 0x%x color 0x%08x\n",
                    blend_config, verts[0].color);
            if (ctx->rast.scissor) {
                /* Mesa's scissor coordinates are already uint16_t. */
                if (!ctx->scissor_set) {
                    reject("scissor does not map onto the GPU");
                    return;
                }
            }
            memset(&vdraw, 0, sizeof(vdraw));
            vdraw.sampler = OPENGPU_DRAW_RASTER_PIXEL_CENTER | sampler_bias;
            vdraw.vertex_count = vertex_count;
            vdraw.vertex_stride = sizeof(verts[0]);
            if (ctx->dsa.depth_enabled)
                vdraw.vertex_format = OPENGPU_VERTEX_FORMAT_CLIP_DEPTH;
            vdraw.fragment_kernarg_bank_stride =
                pipe_opengpu_screen_fs_bank_stride(opengpu_screen_gpu(ctx->base.screen));
            vdraw.blend_config = blend_config;
            vdraw.stencil_config = stencil_config;
            vdraw.stencil_ref = stencil_ref;
            vdraw.state = OPENGPU_DRAW_STATE_OVERRIDE | depth_bits | stencil_state |
                          (cull << OPENGPU_DRAW_STATE_CULL_SHIFT);
            emit_viewport(&vdraw, &viewport, viewport_enabled);
            emit_depth_range(&vdraw, &depth_range, depth_range_enabled);
            if (ctx->rast.scissor) {
                vdraw.state |= OPENGPU_DRAW_STATE_SCISSOR;
                vdraw.scissor_min = ctx->scissor.minx |
                                    (ctx->scissor.miny << 16);
                vdraw.scissor_max = ctx->scissor.maxx |
                                    (ctx->scissor.maxy << 16);
                fprintf(stderr, "opengpu: scissor [%u,%u) [%u,%u)\n",
                        ctx->scissor.minx, ctx->scissor.maxx,
                        ctx->scissor.miny, ctx->scissor.maxy);
            }
            if (ctx->fs->samples) {
                struct pipe_resource *tex;
                struct opengpu_resource *gpu;
                struct pipe_opengpu_resource *sample;
                uint32_t tw, th;

                if (!ctx->fs_view || !ctx->fs_view->texture) {
                    reject("texture sample without a bound texture");
                    return;
                }
                tex = ctx->fs_view->texture;
                gpu = opengpu_resource(tex);
                tw = tex->width0;
                th = tex->height0;
                if (ctx->trace_draws)
                    fprintf(stderr, "opengpu: sampler texture %ux%u pitch=%u bind=0x%x resource_format=%u view_format=%u swizzle=%u,%u,%u,%u uniform0=%g swap=%d target_format=%u sampler_format=%d folded_swap=%d\n",
                            tw, th, gpu ? pipe_opengpu_resource_pitch(gpu->gpu) : 0,
                            tex->bind, tex->format, ctx->fs_view->format,
                            ctx->fs_view->swizzle_r, ctx->fs_view->swizzle_g,
                            ctx->fs_view->swizzle_b, ctx->fs_view->swizzle_a,
                            ctx->fs_const[0], ctx->fs->sample_swizzle,
                            ctx->cbufs[0]->format, sample_plan.texture_format,
                            sample_swap && !sample_plan.shader_swizzle);
                sample = gpu ? prepare_sample_texture(ctx, gpu->gpu, tw, th,
                                                       ctx->fs_view) : NULL;
                if (!sample || !tw || !th ||
                    pipe_opengpu_bind_texture(
                        ctx->gpu, sample, tw, th, tw * th * 4u,
                        OPENGPU_RESOURCE_TEXTURE_CLAMP |
                            ((uint32_t)sample_plan.texture_format <<
                             OPENGPU_RESOURCE_TEXTURE_FORMAT_SHIFT) |
                            OPENGPU_RESOURCE_UNCACHED)) {
                    reject("texture bind failed");
                    return;
                }
                /* Base level only; the per-axis bit selects a differing V mode. */
                vdraw.state |= OPENGPU_DRAW_STATE_TEX_ENABLE;
                if (sample_clamp_s)
                    vdraw.state |= OPENGPU_DRAW_STATE_TEX_CLAMP;
                if (sample_clamp_s != sample_clamp_t)
                    vdraw.sampler |= OPENGPU_DRAW_SAMPLER_WRAP_V_FLIP;
                if (sample_nearest)
                    vdraw.sampler |= OPENGPU_DRAW_SAMPLER_NEAREST;
            }
            if (ctx->trace_draws) {
                fprintf(stderr, "opengpu: submit draw=%llu target=%ux%u timeout_ms=%lld texture=%d position=%s vertices=%u\n",
                        ++ctx->draw_sequence, ctx->width, ctx->height,
                        (long long)ctx->fence_timeout_ms, ctx->fs->samples,
                        ctx->vs->mvp ? "float" : "q16", vertex_count);
                for (v = 0; v < vertex_count; v++)
                    fprintf(stderr, "opengpu: vertex[%u]=%08x,%08x,%08x,%08x\n",
                            v, (uint32_t)verts[v].x, (uint32_t)verts[v].y,
                            (uint32_t)verts[v].z, (uint32_t)verts[v].w);
                clock_gettime(CLOCK_MONOTONIC, &draw_start);
            }
            draw_status = draw_vertex_with_blend_plan(ctx, &vdraw, &blend_plan, &fence,
                            ctx->trace_draws ? &submit_end : NULL,
                            ctx->trace_draws ? &wait_end : NULL);
            if (ctx->trace_draws) {
                int saved_errno = errno;
                clock_gettime(CLOCK_MONOTONIC, &draw_end);
                fprintf(stderr, "opengpu: complete draw=%llu status=%d elapsed_ms=%.3f\n",
                        ctx->draw_sequence, draw_status,
                        (draw_end.tv_sec - draw_start.tv_sec) * 1000.0 +
                        (draw_end.tv_nsec - draw_start.tv_nsec) / 1000000.0);
                if (blend_plan.count == 1)
                    fprintf(stderr, "opengpu: timing pid=%ld draw=%llu target=%ux%u texture=%d position=%s status=%d prepare_ms=%.3f submit_ms=%.3f wait_ms=%.3f copy_ms=%.3f\n",
                            (long)getpid(), ctx->draw_sequence, ctx->width, ctx->height,
                            ctx->fs->samples, ctx->vs->mvp ? "float" : "q16", draw_status,
                            (draw_start.tv_sec - prepare_start.tv_sec) * 1000.0 +
                            (draw_start.tv_nsec - prepare_start.tv_nsec) / 1000000.0,
                            (submit_end.tv_sec - draw_start.tv_sec) * 1000.0 +
                            (submit_end.tv_nsec - draw_start.tv_nsec) / 1000000.0,
                            (wait_end.tv_sec - submit_end.tv_sec) * 1000.0 +
                            (wait_end.tv_nsec - submit_end.tv_nsec) / 1000000.0,
                            (draw_end.tv_sec - wait_end.tv_sec) * 1000.0 +
                            (draw_end.tv_nsec - wait_end.tv_nsec) / 1000000.0);
                else
                    fprintf(stderr, "opengpu: timing pid=%ld draw=%llu passes=%u status=%d total_ms=%.3f\n",
                            (long)getpid(), ctx->draw_sequence, blend_plan.count, draw_status,
                            (draw_end.tv_sec - prepare_start.tv_sec) * 1000.0 +
                            (draw_end.tv_nsec - prepare_start.tv_nsec) / 1000000.0);
                errno = saved_errno;
            }
            if (draw_status)
                GPU_CONTEXT_FAILED(pipe, "GPU draw failed");
            else if (ctx->vs->mvp)
                pipe_opengpu_log_vs_kernarg(ctx->gpu);
            pipe_opengpu_fence_reference(&fence, NULL);
            if (draw_status)
                return;
            tri += batch_triangles;
        }
    }
}

typedef void (*opengpu_draw_body)(struct pipe_context *, const struct pipe_draw_info *,
                                  unsigned, const struct pipe_draw_indirect_info *,
                                  const struct pipe_draw_start_count_bias *, unsigned);

/* The vertex upload already expands triangle lists, strips and fans. Split
 * restart-delimited runs first so every run gets a fresh strip parity and fan
 * origin. The caller retains any transferred index-buffer reference until all
 * runs finish. Restart is compared to the raw index, before index_bias. */
static void draw_with_primitive_restart(struct pipe_context *pipe,
                                        const struct pipe_draw_info *info,
                                        unsigned drawid_offset,
                                        const struct pipe_draw_indirect_info *indirect,
                                        const struct pipe_draw_start_count_bias *draws,
                                        unsigned num_draws, opengpu_draw_body body)
{
    struct pipe_draw_info direct = *info;
    struct opengpu_index_source source;
    unsigned draw_i, raw;

    if (!info->primitive_restart || indirect) {
        body(pipe, info, drawid_offset, indirect, draws, num_draws);
        return;
    }
    direct.primitive_restart = false;
    direct.take_index_buffer_ownership = false;
    if (!info->index_size) {
        /* Gallium defines restart only for indexed draws. */
        body(pipe, &direct, drawid_offset, NULL, draws, num_draws);
        return;
    }
    if ((info->index_size != 1 && info->index_size != 2 && info->index_size != 4) ||
        index_source_init(pipe, info, &source)) {
        reject("restart draw has no readable index buffer");
        return;
    }
    /* Validate all ranges before submitting any segment, including an end at
     * UINT32_MAX + 1. index_source_read also checks unaligned pointer math. */
    for (draw_i = 0; draw_i < num_draws; draw_i++) {
        uint64_t end = (uint64_t)draws[draw_i].start + draws[draw_i].count;
        if (end > (uint64_t)UINT32_MAX + 1u ||
            (draws[draw_i].count && index_source_read(&source, info->index_size,
                                                       end - 1, 0, &raw))) {
            reject("restart draw exceeds the index buffer");
            return;
        }
    }
    direct.index_bounds_valid = false;
    for (draw_i = 0; draw_i < num_draws; draw_i++) {
        const struct pipe_draw_start_count_bias *draw = &draws[draw_i];
        uint64_t pos, segment_start = draw->start;
        uint64_t end = (uint64_t)draw->start + draw->count;
        unsigned id = drawid_offset + (info->increment_draw_id ? draw_i : 0);

        for (pos = draw->start; pos < end; pos++) {
            struct pipe_draw_start_count_bias segment = *draw;
            if (index_source_read(&source, info->index_size, pos, 0, &raw)) {
                reject("restart index became unreadable");
                return;
            }
            if (raw != info->restart_index)
                continue;
            if (pos > segment_start) {
                segment.start = (unsigned)segment_start;
                segment.count = (unsigned)(pos - segment_start);
                body(pipe, &direct, id, NULL, &segment, 1);
            }
            segment_start = pos + 1;
        }
        if (segment_start < end) {
            struct pipe_draw_start_count_bias segment = *draw;
            segment.start = (unsigned)segment_start;
            segment.count = (unsigned)(end - segment_start);
            body(pipe, &direct, id, NULL, &segment, 1);
        }
    }
}

static void draw_restart_impl(struct pipe_context *pipe,
                              const struct pipe_draw_info *info,
                              unsigned drawid_offset,
                              const struct pipe_draw_indirect_info *indirect,
                              const struct pipe_draw_start_count_bias *draws,
                              unsigned num_draws)
{
    draw_with_primitive_restart(pipe, info, drawid_offset, indirect, draws,
                                num_draws, draw_vbo_impl);
}

static void draw_with_index_ownership(struct pipe_context *pipe,
                                      const struct pipe_draw_info *info,
                                      unsigned drawid_offset,
                                      const struct pipe_draw_indirect_info *indirect,
                                      const struct pipe_draw_start_count_bias *draws,
                                      unsigned num_draws, opengpu_draw_body body)
{
    /* Direct draws with no instances are empty. Indirect draws get their
     * instance count from the indirect command, not this field. */
    if (body && (indirect || info->instance_count))
        body(pipe, info, drawid_offset, indirect, draws, num_draws);
    /* Gallium transfers this reference for the entire call, including any
     * rejection or early return from the implementation. */
    if (info->index_size && !info->has_user_indices &&
        info->take_index_buffer_ownership && info->index.resource) {
        struct pipe_resource *owned = info->index.resource;
        pipe_resource_reference(&owned, NULL);
    }
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static int capture_joint_raster(const struct opengpu_context *ctx,
    struct opengpu_native_joint_raster *raster, bool feedback, bool sample_planes,
    bool vertex_point_size, bool *discard)
{
    const struct pipe_rasterizer_state *state = &ctx->rast;
    struct opengpu_viewport viewport = {.width = ctx->width, .height = ctx->height};
    bool viewport_enabled;
    if (feedback && state->rasterizer_discard)
        goto discard_raster;
    int result = prepare_viewport(ctx, true, &viewport, &viewport_enabled);
    if (feedback && result > 0)
        goto discard_raster;
    if (result)
        return result;
    if (viewport.flip_y || state->rasterizer_discard ||
        state->fill_front != PIPE_POLYGON_MODE_FILL || state->fill_back != PIPE_POLYGON_MODE_FILL ||
        state->clip_halfz || state->depth_clamp || state->clip_plane_enable ||
        state->flatshade_first || state->conservative_raster_mode ||
        state->offset_point || state->offset_line ||
        (state->offset_tri && (state->offset_clamp || state->offset_units_unscaled ||
         !isfinite(state->offset_scale) || !isfinite(state->offset_units))) ||
        (state->point_size_per_vertex && !vertex_point_size) || state->point_smooth || state->line_smooth ||
        state->line_stipple_enable || state->poly_stipple_enable || state->poly_smooth ||
        (!sample_planes && state->force_persample_interp) || state->no_ms_sample_mask_out || state->sprite_coord_enable) {
        errno = ENOTSUP;
        return -1;
    }
    float near_depth = 0.0f, far_depth = 1.0f;
    if (ctx->viewport_set) {
        near_depth = ctx->viewport.translate[2] - ctx->viewport.scale[2];
        far_depth = ctx->viewport.translate[2] + ctx->viewport.scale[2];
    }
    if (!isfinite(near_depth) || near_depth < 0 || near_depth > 1 ||
        !isfinite(far_depth) || far_depth < 0 || far_depth > 1 ||
        !isfinite(state->point_size) || state->point_size < 0 ||
        !isfinite(state->line_width) || state->line_width < 0) {
        errno = ENOTSUP;
        return -1;
    }
    *raster = (struct opengpu_native_joint_raster){
        .valid = true, .front_ccw = state->front_ccw, .cull = state->cull_face,
        .width = viewport.width, .height = viewport.height, .x = viewport.x, .y = viewport.y,
        .near_depth = near_depth, .far_depth = far_depth,
        .line_width = state->line_width ? state->line_width : 1,
        .point_size = state->point_size ? state->point_size : 1,
        .polygon_offset = state->offset_tri,
        .polygon_offset_factor = state->offset_tri ? state->offset_scale : 0,
        .polygon_offset_units = state->offset_tri ? state->offset_units : 0,
    };
    if (state->scissor) {
        raster->scissor = true;
        if (ctx->scissor_set) {
            raster->min_x = MIN2(ctx->scissor.minx, ctx->width);
            raster->min_y = MIN2(ctx->scissor.miny, ctx->height);
            raster->max_x = MIN2(ctx->scissor.maxx, ctx->width);
            raster->max_y = MIN2(ctx->scissor.maxy, ctx->height);
        } else {
            /* Mesa's null/empty scissor matches its zero-initialized cache and is not
             * sent through set_scissor_states. Encode a zero-area scissor descriptor;
             * the rasterizer treats min == max as empty without rejecting the draw. */
            raster->min_x = raster->min_y = raster->max_x = raster->max_y = 0;
        }
    }
    return 0;
discard_raster:
    *discard = true;
    *raster = (struct opengpu_native_joint_raster){
        .valid = true, .front_ccw = true,
        .width = ctx->width, .height = ctx->height, .far_depth = 1,
        .line_width = 1, .point_size = 1,
    };
    return 0;
}

#define NATIVE_BLEND_SHIFT(field) OPENGPU_TYPED_FRAGMENT_STATE_BLEND_BUFFER_##field##_SHIFT
static int capture_native_blend(const struct pipe_rt_blend_state *rt, unsigned advanced, uint32_t *packed)
{
    *packed = (uint32_t)rt->colormask << NATIVE_BLEND_SHIFT(CHANNEL_MASK);
    if (advanced) {
        *packed |= 1u << NATIVE_BLEND_SHIFT(ENABLE) |
            1u << OPENGPU_NATIVE_ADVANCED_BLEND_BUFFER_ADVANCED_SHIFT |
            (advanced - BLEND_MULTIPLY) << OPENGPU_NATIVE_ADVANCED_BLEND_BUFFER_EQUATION_SHIFT;
        return 0;
    }
    if (!rt->blend_enable)
        return 0;
    unsigned src_rgb, dst_rgb, src_alpha, dst_alpha;
    if (rt->rgb_func > PIPE_BLEND_MAX || rt->alpha_func > PIPE_BLEND_MAX ||
        hw_blend_factor(rt->rgb_src_factor, &src_rgb) ||
        hw_blend_factor(rt->rgb_dst_factor, &dst_rgb) ||
        hw_blend_factor(rt->alpha_src_factor, &src_alpha) ||
        hw_blend_factor(rt->alpha_dst_factor, &dst_alpha)) {
        errno = ENOTSUP;
        return -1;
    }
    *packed |= 1u << NATIVE_BLEND_SHIFT(ENABLE) |
        src_rgb << NATIVE_BLEND_SHIFT(SRC_RGB) | dst_rgb << NATIVE_BLEND_SHIFT(DST_RGB) |
        src_alpha << NATIVE_BLEND_SHIFT(SRC_ALPHA) | dst_alpha << NATIVE_BLEND_SHIFT(DST_ALPHA) |
        (uint32_t)rt->rgb_func << NATIVE_BLEND_SHIFT(EQUATION_RGB) |
        (uint32_t)rt->alpha_func << NATIVE_BLEND_SHIFT(EQUATION_ALPHA);
    return 0;
}
#undef NATIVE_BLEND_SHIFT

static unsigned attachmentless_frame_samples(const struct opengpu_context *ctx, unsigned max_layers)
{
    const unsigned samples = ctx->attachmentless_samples;
    if (ctx->attachmentless_layers > max_layers || (samples != 1 && samples != 2 && samples != 4))
        return 0;
    return samples;
}

static int capture_joint_frame(const struct opengpu_context *ctx,
    const struct opengpu_native_five_description *shader,
    const struct opengpu_native_frame_limits *limits, struct opengpu_native_joint_frame *frame,
    struct opengpu_native_joint_blend *blend_state, struct opengpu_native_tile_layout *tile)
{
    const struct opengpu_native_fragment_metadata_v2 *fragment = &shader->fragment.metadata;
    const unsigned attachmentless_samples = attachmentless_frame_samples(ctx, 1);
    if (!ctx->width || !ctx->height ||
        (!attachmentless_samples && ((ctx->dsa.depth_enabled && !ctx->zsbuf) ||
            ctx->dsa.stencil[0].enabled || ctx->dsa.stencil[1].enabled)) ||
        ctx->dsa.alpha_enabled || ctx->dsa.depth_bounds_test || ctx->blend.logicop_enable ||
        ctx->blend.alpha_to_one) {
        errno = ENOTSUP;
        return -1;
    }
    const unsigned advanced = attachmentless_samples ? 0 : ctx->blend.advanced_blend_func;
    if (advanced) {
        if (advanced < BLEND_MULTIPLY || advanced > BLEND_HSL_LUMINOSITY ||
            !opengpu_screen_joint_advanced_blend(ctx->base.screen) ||
            !(shader->advanced_blend_modes & (1u << advanced))) {
            errno = ENOTSUP;
            return -1;
        }
        blend_state->mode = OPENGPU_NATIVE_JOINT_BLEND_ADVANCED;
    }
    struct opengpu_native_tile_request request = {.width = ctx->width, .height = ctx->height};
    frame->width = ctx->width;
    frame->height = ctx->height;
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->cbufs); ++i) {
        struct pipe_surface *surface = ctx->cbufs[i];
        if (!surface)
            continue;
        struct opengpu_resource *resource = surface->texture ? opengpu_resource(surface->texture) : NULL;
        const struct pipe_rt_blend_state *blend = &ctx->blend.rt[ctx->blend.independent_blend_enable ? i : 0];
        unsigned samples = resource && resource->base.nr_samples ? resource->base.nr_samples : 1;
        const int format = opengpu_native_color_format(surface->format);
        if (format < 0) {
            errno = ENOTSUP;
            return -1;
        }
        const unsigned kind = opengpu_compute_texture_formats[format].kind;
        if (!resource || !resource->joint_color || resource->base.screen != ctx->base.screen ||
            ctx->width > surface->width || ctx->height > surface->height ||
            (request.samples && request.samples != samples) ||
            (advanced && (i != 0 || kind != 0)) ||
            ((fragment->output_color_mask & (1u << i)) && fragment->color_types[i] != kind)) {
            errno = ENOTSUP;
            return -1;
        }
        if (capture_native_blend(blend, advanced, &blend_state->buffers[i]))
            return -1;
        if (!advanced && blend->blend_enable)
            blend_state->mode = OPENGPU_NATIVE_JOINT_BLEND_INDEXED;
        const struct opengpu_image_level *level = &resource->image.level[surface->u.tex.level];
        const uint64_t offset = opengpu_gallium_image_plane_offset(level, surface->u.tex.first_layer);
        request.samples = samples;
        request.color_mask |= 1u << i;
        request.color_format[i] = format;
        frame->attachments[i] = (struct opengpu_native_joint_attachment){
            .format = format, .channel_mask = blend->colormask,
            .image = {
                .view = {surface->texture, offset, level->plane_pitch},
                .row_pitch = level->row_pitch, .store = 1,
            },
        };
    }
    if (attachmentless_samples)
        request.samples = attachmentless_samples;
    if ((!request.color_mask && !attachmentless_samples) ||
        (ctx->joint_sample_mask & BITFIELD_MASK(request.samples)) != BITFIELD_MASK(request.samples)) {
        errno = ENOTSUP;
        return -1;
    }
    if (ctx->zsbuf) {
        struct pipe_surface *surface = ctx->zsbuf;
        struct pipe_resource *texture = surface->texture;
        unsigned samples = texture && texture->nr_samples ? texture->nr_samples : 1;
        if (!texture || texture->screen != ctx->base.screen ||
            ctx->width > surface->width || ctx->height > surface->height ||
            samples != request.samples ||
            opengpu_native_joint_depth_attachment(texture, surface->u.tex.level, surface->u.tex.first_layer,
                &frame->attachments[4])) {
            errno = ENOTSUP;
            return -1;
        }
        request.depth_format = frame->attachments[4].format;
        if (ctx->dsa.depth_enabled) {
            if (hw_compare(ctx->dsa.depth_func, &frame->depth_test.function)) {
                errno = EINVAL;
                return -1;
            }
            frame->depth_test.enabled = true;
            frame->depth_test.write = ctx->dsa.depth_writemask;
        }
    }
    int error = opengpu_native_tile_plan_joint(&request, limits, tile);
    if (error) {
        errno = -error;
        return -1;
    }
    frame->samples = request.samples;
    frame->color_mask = request.color_mask;
    frame->tile_log2 = tile->tile_log2;
    memcpy(blend_state->constant, ctx->blend_color.color, sizeof(blend_state->constant));
    return 0;
}

static int allocate_joint_view(struct pipe_screen *screen, uint64_t bytes,
    struct opengpu_native_joint_view *view)
{
    if (!bytes || bytes > INT32_MAX) {
        errno = E2BIG;
        return -1;
    }
    const struct pipe_resource templ = {
        .target = PIPE_BUFFER, .format = PIPE_FORMAT_R8_UNORM,
        .width0 = bytes, .height0 = 1, .depth0 = 1, .array_size = 1,
    };
    struct pipe_resource *resource = screen->resource_create(screen, &templ);
    if (!resource)
        return -1;
    *view = (struct opengpu_native_joint_view){resource, 0, bytes};
    return 0;
}

static int joint_sampler_wrap(unsigned wrap)
{
    switch (wrap) {
    case PIPE_TEX_WRAP_REPEAT: return OPENGPU_TEXTURE_SAMPLER_WRAP_REPEAT;
    case PIPE_TEX_WRAP_CLAMP_TO_EDGE: return OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_EDGE;
    case PIPE_TEX_WRAP_MIRROR_REPEAT: return OPENGPU_TEXTURE_SAMPLER_WRAP_MIRRORED_REPEAT;
    case PIPE_TEX_WRAP_CLAMP_TO_BORDER: return OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER;
    default: return -1;
    }
}

static bool joint_sampler_swizzle(const struct pipe_sampler_view *view)
{
    return view->swizzle_r <= PIPE_SWIZZLE_1 && view->swizzle_g <= PIPE_SWIZZLE_1 &&
        view->swizzle_b <= PIPE_SWIZZLE_1 && view->swizzle_a <= PIPE_SWIZZLE_1;
}

_Static_assert(PIPE_FUNC_NEVER == OPENGPU_TEXTURE_SAMPLER_COMPARE_NEVER &&
    PIPE_FUNC_LESS == OPENGPU_TEXTURE_SAMPLER_COMPARE_LESS &&
    PIPE_FUNC_EQUAL == OPENGPU_TEXTURE_SAMPLER_COMPARE_EQUAL &&
    PIPE_FUNC_LEQUAL == OPENGPU_TEXTURE_SAMPLER_COMPARE_LEQUAL &&
    PIPE_FUNC_GREATER == OPENGPU_TEXTURE_SAMPLER_COMPARE_GREATER &&
    PIPE_FUNC_NOTEQUAL == OPENGPU_TEXTURE_SAMPLER_COMPARE_NOTEQUAL &&
    PIPE_FUNC_GEQUAL == OPENGPU_TEXTURE_SAMPLER_COMPARE_GEQUAL &&
    PIPE_FUNC_ALWAYS == OPENGPU_TEXTURE_SAMPLER_COMPARE_ALWAYS,
    "Gallium and GXS comparison functions use the same encoding");

static bool capture_joint_sampler(const struct pipe_sampler_state *state, bool shadow, bool single_row,
    bool fixed_depth_filtering, bool fp32_filtering, struct opengpu_native_joint_texture_binding *binding)
{
    const unsigned format = binding->view.format;
    if (format >= OPENGPU_TEXTURE_FORMAT_COUNT)
        return false;
    const bool integer = opengpu_compute_texture_formats[format].kind != 0;
    const bool cube = binding->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE ||
        binding->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY;
    const bool depth = opengpu_compute_texture_formats[format].depth;
    const bool volume = binding->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_3D;
    const bool fp32 = format == OPENGPU_TEXTURE_FORMAT_R32F || format == OPENGPU_TEXTURE_FORMAT_RG32F ||
        format == OPENGPU_TEXTURE_FORMAT_RGB32F || format == OPENGPU_TEXTURE_FORMAT_RGBA32F ||
        format == OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT32F || format == OPENGPU_TEXTURE_FORMAT_DEPTH32F_STENCIL8;
    const bool nearest_only = integer || (!shadow && (fp32 ? !fp32_filtering : depth && !fixed_depth_filtering));
    const bool linear_image = state->min_img_filter == PIPE_TEX_FILTER_LINEAR ||
        state->mag_img_filter == PIPE_TEX_FILTER_LINEAR;
    if (state->unnormalized_coords || state->max_anisotropy > 1 || state->lod_bias ||
        state->reduction_mode != PIPE_TEX_REDUCTION_WEIGHTED_AVERAGE ||
        state->compare_mode != (shadow ? PIPE_TEX_COMPARE_R_TO_TEXTURE : PIPE_TEX_COMPARE_NONE) ||
        (shadow && !depth) || state->min_mip_filter > PIPE_TEX_MIPFILTER_NONE ||
        (cube && linear_image && !state->seamless_cube_map) ||
        (nearest_only && (state->min_img_filter != PIPE_TEX_FILTER_NEAREST ||
            state->mag_img_filter != PIPE_TEX_FILTER_NEAREST || state->min_mip_filter == PIPE_TEX_MIPFILTER_LINEAR)))
        return false;
    const int wrap_s = joint_sampler_wrap(state->wrap_s);
    const int wrap_t = single_row ? OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_EDGE : joint_sampler_wrap(state->wrap_t);
    const int wrap_r = volume ? joint_sampler_wrap(state->wrap_r) : 0;
    if (wrap_s < 0 || wrap_t < 0 || wrap_r < 0)
        return false;
    const unsigned mip_filter = state->min_mip_filter == PIPE_TEX_MIPFILTER_NONE ? 0 :
        state->min_mip_filter == PIPE_TEX_MIPFILTER_NEAREST ? 2 : 4;
    binding->view.min_filter = mip_filter + state->min_img_filter;
    binding->view.mag_filter = state->mag_img_filter;
    binding->view.wrap_s = wrap_s;
    binding->view.wrap_t = wrap_t;
    binding->view.wrap_r = wrap_r;
    binding->view.compare_enable = shadow;
    binding->view.compare_function = shadow ? state->compare_func : OPENGPU_TEXTURE_SAMPLER_COMPARE_NEVER;
    memcpy(&binding->view.min_lod_bits, &state->min_lod, sizeof(state->min_lod));
    memcpy(&binding->view.max_lod_bits, &state->max_lod, sizeof(state->max_lod));
    binding->has_border_color = wrap_s == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER ||
        wrap_t == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER || wrap_r == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER;
    if (binding->has_border_color) {
        if (state->border_color_is_integer != integer)
            return false;
        if (integer)
            memcpy(binding->border_int, state->border_color.ui, sizeof(binding->border_int));
        else
            memcpy(binding->border_float, state->border_color.f, sizeof(binding->border_float));
    }
    return true;
}

static bool joint_multisample_view(struct pipe_resource *texture, const struct pipe_sampler_view *view)
{
    const struct opengpu_resource *resource = opengpu_resource(texture);
    const bool attachment = (resource->joint_color || resource->joint_depth) &&
        resource->image.target == opengpu_gallium_multisample_target(texture->target);
    return view && view->target == texture->target && view->format == texture->format &&
        (attachment || opengpu_gallium_sampled_multisample_format(texture->format, texture->target,
            texture->nr_samples, texture->nr_storage_samples, texture->bind)) &&
        !view->u.tex.first_level && !view->u.tex.last_level &&
        view->u.tex.first_layer <= view->u.tex.last_layer && view->u.tex.last_layer < texture->array_size &&
        joint_sampler_swizzle(view);
}

static int joint_mip_view_format(struct pipe_resource *texture, const struct pipe_sampler_view *view)
{
    const struct opengpu_image_layout *image = &opengpu_resource(texture)->image;
    const unsigned group = (texture->target == PIPE_TEXTURE_CUBE || texture->target == PIPE_TEXTURE_CUBE_ARRAY) ? 6 : 1;
    if (!view || view->target != texture->target ||
        !opengpu_gallium_sampled_mip_format(texture->format, texture->target, texture->nr_samples,
            texture->nr_storage_samples, texture->bind) ||
        view->u.tex.first_level > view->u.tex.last_level || view->u.tex.last_level >= image->levels ||
        view->u.tex.first_layer > view->u.tex.last_layer || view->u.tex.last_layer >= texture->array_size ||
        view->u.tex.first_layer % group || (view->u.tex.last_layer + 1u) % group ||
        !joint_sampler_swizzle(view))
        return -1;
    if (view->format == texture->format)
        return image->format;
    /* Mesa implements SKIP_DECODE_EXT with the linear view of the same storage. */
    if (util_format_is_srgb(texture->format) && view->format == util_format_linear(texture->format))
        return opengpu_gallium_mip_sampler_format(view->format);
    if ((view->target == PIPE_TEXTURE_2D || view->target == PIPE_TEXTURE_2D_ARRAY) &&
        pipe_opengpu_screen_native_packed_stencil(opengpu_screen_gpu(texture->screen))) {
        if (texture->format == PIPE_FORMAT_Z24_UNORM_S8_UINT && view->format == PIPE_FORMAT_X24S8_UINT)
            return OPENGPU_TEXTURE_FORMAT_X24_STENCIL8;
        if (texture->format == PIPE_FORMAT_Z32_FLOAT_S8X24_UINT && view->format == PIPE_FORMAT_X32_S8X24_UINT)
            return OPENGPU_TEXTURE_FORMAT_X32_STENCIL8_X24;
    }
    return -1;
}

static bool capture_joint_mips(const struct pipe_sampler_view *view, unsigned target,
    struct opengpu_native_joint_texture_binding *binding)
{
    struct pipe_resource *texture = view->texture;
    const struct opengpu_image_layout *image = &opengpu_resource(texture)->image;
    const int format = joint_mip_view_format(texture, view);
    if (format < 0 || image->target != target)
        return false;
    const unsigned first_level = view->u.tex.first_level, last_level = view->u.tex.last_level;
    const unsigned first_layer = view->u.tex.first_layer, last_layer = view->u.tex.last_layer;
    const unsigned planes = last_layer - first_layer + 1u;
    const bool cube = target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE ||
        target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY;
    const bool volume = target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_3D;
    const unsigned layers = cube ? planes / 6u : planes;
    const struct opengpu_image_level *first = &image->level[first_level], *last = &image->level[last_level];
    const uint64_t offset = first->offset + (uint64_t)first_layer * first->plane_pitch;
    const unsigned rows = opengpu_gallium_block_count(last->height, image->block_height);
    const unsigned columns = opengpu_gallium_block_count(last->width, image->block_width);
    const unsigned last_plane = volume ? last->depth - 1u : last_layer;
    const uint64_t end = last->offset + (uint64_t)last_plane * last->plane_pitch +
        (uint64_t)(rows - 1) * last->row_pitch + (uint64_t)columns * image->block_bytes;
    binding->texels = (struct opengpu_native_joint_view){texture, offset, end - offset};
    binding->view = (struct drm_opengpu_compute_texture_view){
        .target = target, .format = format, .width = texture->width0, .height = texture->height0,
        .depth = texture->depth0, .layers = layers, .base_level = first_level, .max_level = last_level,
        .swizzle_version = 1, .swizzle = {view->swizzle_r, view->swizzle_g, view->swizzle_b, view->swizzle_a},
        .level_count = last_level - first_level + 1,
    };
    for (unsigned i = first_level; i <= last_level; ++i) {
        const struct opengpu_image_level *level = &image->level[i];
        binding->view.levels[i - first_level] = (struct drm_opengpu_compute_texture_level){
            .offset = level->offset + (uint64_t)first_layer * level->plane_pitch - offset,
            .level = i, .width = level->width, .height = level->height, .depth = level->depth, .layers = layers,
            .row_pitch = level->row_pitch, .block_bytes = image->block_bytes,
            .slice_pitch = volume ? level->plane_pitch : 0,
            .layer_pitch = volume || target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D ? 0 : level->plane_pitch,
            .flags = image->block_4x4 ? OPENGPU_COMPUTE_TEXTURE_LEVEL_BLOCK_4X4 : 0,
        };
    }
    return true;
}

static bool capture_joint_simple_2d(const struct pipe_sampler_view *view,
    struct opengpu_native_joint_texture_binding *binding)
{
    struct pipe_resource *texture = view->texture;
    if (view->target != PIPE_TEXTURE_2D || texture->nr_samples > 1 ||
        opengpu_format(view->format) < 0 || texture->format != view->format || !joint_sampler_swizzle(view))
        return false;
    const unsigned width = texture->width0, height = texture->height0;
    const unsigned pitch = pipe_opengpu_resource_pitch(opengpu_resource(texture)->gpu);
    const unsigned texel_bytes = OPENGPU_TEXTURE_FORMAT_RGBA8_BYTES;
    if (!width || !height || (uint64_t)width * texel_bytes > pitch)
        return false;
    const uint64_t extent = (uint64_t)(height - 1) * pitch + (uint64_t)width * texel_bytes;
    binding->texels = (struct opengpu_native_joint_view){texture, 0, extent};
    binding->view = (struct drm_opengpu_compute_texture_view){
        .target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D, .format = OPENGPU_TEXTURE_FORMAT_RGBA8,
        .width = width, .height = height, .depth = 1, .layers = 1, .swizzle_version = 1,
        .swizzle = {opengpu_packed_sampler_channel(view->format, view->swizzle_r),
                    opengpu_packed_sampler_channel(view->format, view->swizzle_g),
                    opengpu_packed_sampler_channel(view->format, view->swizzle_b),
                    opengpu_packed_sampler_channel(view->format, view->swizzle_a)}, .level_count = 1,
        .levels = {{.width = width, .height = height, .depth = 1, .layers = 1,
            .row_pitch = pitch, .block_bytes = texel_bytes}},
    };
    return true;
}

static bool capture_compute_mips(const struct opengpu_context *ctx, unsigned slot,
    const struct pipe_sampler_view *view, struct pipe_opengpu_buffer_texture *texture)
{
    static const enum pipe_texture_target targets[] = {
        [OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D] = PIPE_TEXTURE_2D,
        [OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY] = PIPE_TEXTURE_2D_ARRAY,
        [OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE] = PIPE_TEXTURE_CUBE,
        [OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY] = PIPE_TEXTURE_CUBE_ARRAY,
    };
    const struct opengpu_cs_texture_info *info = &ctx->cs->textures;
    const unsigned target = info->targets[slot];
    const struct opengpu_resource *resource = opengpu_resource(view->texture);
    const struct pipe_opengpu_screen *screen = opengpu_screen_gpu(ctx->base.screen);
    const uint32_t bit = UINT32_C(1) << slot;
    struct opengpu_native_joint_texture_binding source = {0};
    if (!pipe_opengpu_screen_compute_gather(screen) || !(ctx->joint_sampler_masks[PIPE_SHADER_COMPUTE] & bit) ||
        target >= ARRAY_SIZE(targets) || view->target != targets[target] ||
        !capture_joint_mips(view, target, &source) ||
        !capture_joint_sampler(&ctx->joint_samplers[PIPE_SHADER_COMPUTE][slot], (info->shadows & bit) != 0,
            false, pipe_opengpu_screen_native_fixed_depth_filtering(screen),
            pipe_opengpu_screen_native_fp32_filtering(screen), &source) ||
        (source.has_border_color && !pipe_opengpu_screen_compute_texture_border(screen)) ||
        opengpu_compute_texture_formats[source.view.format].kind != ctx->cs->program.texture_kind[slot])
        return false;
    /* Compute texture slots bind the original allocation. Level offsets in
     * the copied view are relative to that binding. */
    for (unsigned i = 0; i < source.view.level_count; ++i)
        source.view.levels[i].offset += source.texels.offset;
    source.view.slot = 3 + slot;
    *texture = (struct pipe_opengpu_buffer_texture){
        .resource = resource->gpu, .binding_bytes = resource->image.bytes, .view = source.view,
    };
    if (source.has_border_color) {
        texture->border.flags = OPENGPU_COMPUTE_TEXTURE_HAS_BORDER_COLOR;
        memcpy(texture->border.color_float, source.border_float, sizeof(texture->border.color_float));
        memcpy(texture->border.color_int, source.border_int, sizeof(texture->border.color_int));
    }
    return true;
}

static bool capture_joint_multisample(const struct pipe_sampler_view *view, unsigned target,
    struct opengpu_native_joint_texture_binding *binding)
{
    struct pipe_resource *texture = view->texture;
    const struct opengpu_resource *resource = opengpu_resource(texture);
    const struct opengpu_image_layout *image = &resource->image;
    if (!joint_multisample_view(texture, view) || image->levels != 1 || image->target != target)
        return false;
    const struct opengpu_image_level *level = &image->level[0];
    const unsigned samples = texture->nr_samples;
    const unsigned layers = view->u.tex.last_layer - view->u.tex.first_layer + 1;
    const bool attachment = resource->joint_color || resource->joint_depth;
    const unsigned sample_pitch = attachment ? 0 : level->plane_pitch / samples;
    const uint64_t offset = (uint64_t)view->u.tex.first_layer * level->plane_pitch;
    const uint64_t extent = (uint64_t)(layers - 1) * level->plane_pitch +
        (uint64_t)(samples - 1) * sample_pitch + (uint64_t)(level->height - 1) * level->row_pitch +
        (uint64_t)level->width * image->block_bytes;
    binding->texels = (struct opengpu_native_joint_view){texture, offset, extent};
    binding->view = (struct drm_opengpu_compute_texture_view){
        .target = target, .format = image->format, .width = level->width, .height = level->height,
        .depth = 1, .layers = layers, .swizzle_version = 1,
        .swizzle = {view->swizzle_r, view->swizzle_g, view->swizzle_b, view->swizzle_a}, .level_count = 1,
        .levels = {{.width = level->width, .height = level->height, .depth = 1, .layers = layers,
            .row_pitch = level->row_pitch, .sample_pitch = sample_pitch, .samples = samples,
            .layer_pitch = target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY ? level->plane_pitch : 0,
            .block_bytes = util_format_get_blocksize(view->format)}},
    };
    return true;
}

static bool capture_compute_multisample(const struct opengpu_context *ctx, unsigned slot,
    const struct pipe_sampler_view *view, struct pipe_opengpu_buffer_texture *texture)
{
    const struct opengpu_resource *resource = opengpu_resource(view->texture);
    const struct pipe_opengpu_screen *screen = opengpu_screen_gpu(ctx->base.screen);
    struct opengpu_native_joint_texture_binding source = {0};
    if (!capture_joint_multisample(view, ctx->cs->textures.targets[slot], &source) ||
        (!source.view.levels[0].sample_pitch && !pipe_opengpu_screen_native_interleaved_multisample(screen)) ||
        opengpu_compute_texture_formats[source.view.format].kind != ctx->cs->program.texture_kind[slot])
        return false;
    source.view.levels[0].offset = source.texels.offset;
    source.view.slot = 3 + slot;
    *texture = (struct pipe_opengpu_buffer_texture){
        .resource = resource->gpu, .binding_bytes = resource->image.bytes, .view = source.view,
    };
    return true;
}

static bool joint_texture_binding(const struct opengpu_context *ctx, unsigned stage, unsigned slot,
    unsigned unit, unsigned target, bool shadow, struct opengpu_native_joint_texture_binding *out)
{
    static const unsigned stages[] = {
        [PIPE_SHADER_VERTEX] = OPENGPU_SIX_STAGE_TEXTURE_STAGE_VERTEX,
        [PIPE_SHADER_FRAGMENT] = OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT,
        [PIPE_SHADER_GEOMETRY] = OPENGPU_SIX_STAGE_TEXTURE_STAGE_GEOMETRY,
        [PIPE_SHADER_TESS_CTRL] = OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS,
        [PIPE_SHADER_TESS_EVAL] = OPENGPU_SIX_STAGE_TEXTURE_STAGE_TES,
    };
    const struct pipe_sampler_view *view = ctx->joint_views[stage][slot];
    if (!view)
        return false;
    struct pipe_resource *texture = view->texture;
    struct opengpu_native_joint_texture_binding binding = {.stage = stages[stage], .unit = unit};
    if (target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_BUFFER) {
        if (!opengpu_gallium_buffer_sampler_init(&binding.view, 1, texture, view))
            return false;
        binding.view.slot = 0;
        binding.view.levels[0].offset = 0;
        binding.texels = (struct opengpu_native_joint_view){texture, view->u.buf.offset, view->u.buf.size};
        *out = binding;
        return true;
    }
    if (target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS || target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY) {
        if (!capture_joint_multisample(view, target, &binding))
            return false;
        *out = binding;
        return true;
    }

    if (!(ctx->joint_sampler_masks[stage] & (UINT32_C(1) << slot)))
        return false;
    const bool valid = opengpu_resource(texture)->image.levels ? capture_joint_mips(view, target, &binding) :
        target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D && capture_joint_simple_2d(view, &binding);
    const bool fixed_depth_filtering =
        pipe_opengpu_screen_native_fixed_depth_filtering(opengpu_screen_gpu(ctx->base.screen));
    const bool fp32_filtering = pipe_opengpu_screen_native_fp32_filtering(opengpu_screen_gpu(ctx->base.screen));
    const bool single_row = view->target == PIPE_TEXTURE_1D || view->target == PIPE_TEXTURE_1D_ARRAY;
    if (!valid || !capture_joint_sampler(&ctx->joint_samplers[stage][slot], shadow,
            single_row, fixed_depth_filtering, fp32_filtering, &binding))
        return false;
    *out = binding;
    return true;
}

static int capture_sample_textures(const struct opengpu_context *ctx, const struct opengpu_native_graphics_sources *sources,
    struct drm_opengpu_joint_texture_bindings *list)
{
    const enum pipe_shader_type stages[] = {PIPE_SHADER_VERTEX, PIPE_SHADER_FRAGMENT};
    const unsigned count = util_bitcount(sources->samplers[0].used) + util_bitcount(sources->samplers[1].used);
    if (!count)
        return 0;
    const unsigned version = OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION;
    struct drm_opengpu_joint_texture_binding_v2 *entries = calloc(count, sizeof(*entries));
    if (!entries)
        return -1;
    unsigned entry = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(stages); ++i) {
        const enum pipe_shader_type stage = stages[i];
        const struct opengpu_native_sampler_bindings *samplers = &sources->samplers[i];
        for (unsigned slot = 0; slot < OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE; ++slot) {
            const uint32_t bit = UINT32_C(1) << slot;
            if (!(samplers->used & bit))
                continue;
            struct opengpu_native_joint_texture_binding binding;
            const struct pipe_sampler_view *view = ctx->joint_views[stage][slot];
            if (!view && !(samplers->required & bit))
                continue;
            const enum pipe_texture_target expected = samplers->targets[slot];
            unsigned target = opengpu_gallium_sampled_mip_target(expected);
            if (expected == PIPE_BUFFER)
                target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_BUFFER;
            else if (samplers->multisample & bit)
                target = opengpu_gallium_multisample_target(expected);
            if (!view || view->target != expected || !joint_texture_binding(ctx, stage, slot, slot,
                    target, samplers->shadows & bit, &binding)) {
                free(entries);
                errno = ENOTSUP;
                return -1;
            }
            /* The bound sampler view holds the original GEM through ioctl
             * capture. The kernel retains it through device completion. */
            if (opengpu_native_texture_source_binding(ctx->base.screen, &binding, version, &entries[entry++])) {
                free(entries);
                return -1;
            }
        }
    }
    if (!entry) {
        free(entries);
        errno = ENOTSUP;
        return -1;
    }
    *list = (struct drm_opengpu_joint_texture_bindings){
        .bindings = (uintptr_t)entries, .count = entry, .version = version,
    };
    return 0;
}

static int capture_joint_textures(const struct opengpu_context *ctx,
    struct opengpu_native_joint_texture_binding **textures, unsigned *count)
{
    unsigned total = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->joint_stages); ++i)
        total += util_bitcount(ctx->joint_stages[i]->textures.samplers);
    if (!total) {
        *textures = NULL;
        *count = 0;
        return 0;
    }
    if (!ctx->joint_textures || total > OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS) {
        errno = ENOTSUP;
        return -1;
    }
    struct opengpu_native_joint_texture_binding *bindings = calloc(total, sizeof(*bindings));
    if (!bindings)
        return -1;
    unsigned entry = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->joint_stages); ++i) {
        const struct opengpu_native_five_stage *stage = ctx->joint_stages[i];
        uint32_t slots = stage->textures.samplers;
        while (slots) {
            const unsigned slot = u_bit_scan(&slots);
            if (!joint_texture_binding(ctx, i, slot, stage->textures.units[slot],
                    stage->texture_targets[slot], (stage->shadow_samplers & (UINT32_C(1) << slot)) != 0,
                    &bindings[entry])) {
                free(bindings);
                errno = EINVAL;
                return -1;
            }
            ++entry;
        }
    }
    *textures = bindings;
    *count = total;
    return 0;
}

static struct pipe_opengpu_uniform_view native_source_view(const struct opengpu_native_joint_view *view)
{
    return (struct pipe_opengpu_uniform_view){
        view->resource ? opengpu_resource(view->resource)->gpu : NULL, view->offset, view->bytes,
    };
}

static struct opengpu_native_frame_gem native_frame_view(const struct opengpu_native_joint_view *view)
{
    return (struct opengpu_native_frame_gem){
        pipe_opengpu_resource_handle(opengpu_resource(view->resource)->gpu), view->offset, view->bytes,
    };
}

static int capture_sample_image(struct pipe_resource *texture, unsigned mip, unsigned layer, bool depth, unsigned samples,
    struct opengpu_native_frame_image *image)
{
    const struct opengpu_resource *resource = opengpu_resource(texture);
    const unsigned storage = texture->nr_storage_samples ? texture->nr_storage_samples : 1;
    if (samples != storage || !texture->width0 || !texture->height0 || mip > texture->last_level ||
        (samples != 1 && samples != 2 && samples != 4))
        goto unsupported;

    const unsigned width = u_minify(texture->width0, mip), height = u_minify(texture->height0, mip);
    const uint64_t row_bytes = (uint64_t)width * samples * util_format_get_blocksize(texture->format);
    struct opengpu_native_joint_view view = {texture, 0, 0};
    unsigned pitch;
    if ((depth && resource->joint_depth) || (!depth && resource->joint_color)) {
        if (mip >= resource->image.levels || layer >= resource->image.level[mip].planes)
            goto unsupported;
        const struct opengpu_image_level *level = &resource->image.level[mip];
        view.offset = opengpu_gallium_image_plane_offset(level, layer);
        view.bytes = level->plane_pitch;
        pitch = level->row_pitch;
    } else {
        if (samples != 1 || mip || layer)
            goto unsupported;
        pitch = pipe_opengpu_resource_pitch(resource->gpu);
        if (!pitch && row_bytes <= UINT32_MAX)
            pitch = row_bytes;
        view.bytes = (uint64_t)pitch * height;
    }
    const uint64_t allocation = pipe_opengpu_resource_size(resource->gpu);
    if (!row_bytes || row_bytes > pitch || view.offset > allocation ||
        view.bytes > allocation - view.offset ||
        (uint64_t)(height - 1) * pitch + row_bytes > view.bytes)
        goto unsupported;
    *image = (struct opengpu_native_frame_image){native_frame_view(&view), pitch, 1};
    return 0;

unsupported:
    errno = ENOTSUP;
    return -1;
}

static int capture_sample_attachment(const struct opengpu_context *ctx, struct pipe_surface *surface,
    bool depth, unsigned *frame_samples, struct opengpu_native_frame_attachment *attachment)
{
    struct pipe_resource *texture = surface->texture;
    const int format = depth ? opengpu_native_depth_format(surface->format) :
                       surface->format == PIPE_FORMAT_R8G8B8X8_UNORM ? OPENGPU_TEXTURE_FORMAT_RGBA8 :
                       opengpu_native_color_format(surface->format);
    if (!texture || texture->screen != ctx->base.screen || format < 0 ||
        ctx->width > surface->width || ctx->height > surface->height) {
        errno = ENOTSUP;
        return -1;
    }
    const unsigned samples = texture->nr_samples ? texture->nr_samples : 1;
    if (*frame_samples && *frame_samples != samples) {
        errno = ENOTSUP;
        return -1;
    }
    if (capture_sample_image(texture, surface->u.tex.level, surface->u.tex.first_layer,
            depth, samples, &attachment->image))
        return -1;
    /* The framebuffer is the intersection of its attachments. Preserve the
     * original row pitch and stop the view at the last pixel of that area. */
    const uint64_t row = (uint64_t)ctx->width * samples * util_format_get_blocksize(surface->format);
    const uint64_t span = (uint64_t)(ctx->height - 1) * attachment->image.row_pitch + row;
    if (row > attachment->image.row_pitch || span > attachment->image.gem.bytes) {
        errno = ENOTSUP;
        return -1;
    }
    attachment->image.gem.bytes = span;
    attachment->format = format;
    *frame_samples = samples;
    return 0;
}

static int plan_sample_frame(struct opengpu_native_frame_request *frame, struct opengpu_native_tile_layout *tile)
{
    struct opengpu_native_tile_request plan = {
        .width = frame->width, .height = frame->height, .samples = frame->samples,
        .color_mask = frame->color_mask, .depth_format = frame->attachments[4].format,
        .stencil_format = frame->attachments[5].format,
    };
    for (unsigned i = 0; i < ARRAY_SIZE(plan.color_format); ++i)
        plan.color_format[i] = frame->attachments[i].format;
    struct opengpu_native_frame_limits limits;
    int error = opengpu_native_frame_limits_gnc5(frame->caps, &limits);
    if (!error)
        error = opengpu_native_tile_plan_joint(&plan, &limits, tile);
    if (error) {
        errno = -error;
        return -1;
    }
    frame->tile_log2 = tile->tile_log2;
    return 0;
}

/* Mesa stores RGB8 renderbuffers in four bytes. The sample owner can write
 * the RGB lanes of RGBA8, but the padding byte is never destination alpha. */
static unsigned rgbx_blend_factor(unsigned factor)
{
    switch (factor) {
    case PIPE_BLENDFACTOR_DST_ALPHA: return PIPE_BLENDFACTOR_ONE;
    case PIPE_BLENDFACTOR_INV_DST_ALPHA:
    case PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE: return PIPE_BLENDFACTOR_ZERO;
    default: return factor;
    }
}

static int capture_sample_frame(const struct opengpu_context *ctx, const struct opengpu_native_sample_runtime *runtime,
    struct opengpu_native_sample_frame_request *request, struct opengpu_native_joint_blend *blend_state,
    struct opengpu_native_tile_layout *tile)
{
    struct opengpu_native_frame_request *frame = &request->frame;
    const unsigned advanced = ctx->blend.advanced_blend_func;
    if (!ctx->width || !ctx->height ||
        ctx->dsa.alpha_enabled || ctx->dsa.depth_bounds_test || ctx->blend.logicop_enable ||
        ctx->blend.alpha_to_one ||
        (advanced && (advanced < BLEND_MULTIPLY || advanced > BLEND_HSL_LUMINOSITY ||
                      !opengpu_screen_joint_advanced_blend(ctx->base.screen))))
        goto unsupported;
    frame->width = ctx->width;
    frame->height = ctx->height;
    frame->caps = &runtime->limits.frame;
    const bool indexed_blend = pipe_opengpu_screen_native_indexed_blend(opengpu_screen_gpu(ctx->base.screen));
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->cbufs); ++i) {
        struct pipe_surface *surface = ctx->cbufs[i];
        if (!surface)
            continue;
        if (advanced && i)
            goto unsupported;
        struct pipe_rt_blend_state blend = ctx->blend.rt[ctx->blend.independent_blend_enable ? i : 0];
        if (surface->format == PIPE_FORMAT_R8G8B8X8_UNORM) {
            if (advanced)
                goto unsupported;
            blend.colormask &= PIPE_MASK_R | PIPE_MASK_G | PIPE_MASK_B;
            blend.rgb_src_factor = rgbx_blend_factor(blend.rgb_src_factor);
            blend.rgb_dst_factor = rgbx_blend_factor(blend.rgb_dst_factor);
        }
        const bool bypass = util_format_is_pure_integer(surface->format) || !blend.colormask;
        if (bypass)
            blend.blend_enable = 0;
        if (blend.blend_enable && !indexed_blend)
            goto unsupported;
        const unsigned equation = bypass ? 0 : advanced;
        if (capture_native_blend(&blend, equation, &blend_state->buffers[i]) ||
            capture_sample_attachment(ctx, surface, false, &frame->samples, &frame->attachments[i]))
            return -1;
        if (equation)
            blend_state->mode = OPENGPU_NATIVE_JOINT_BLEND_ADVANCED;
        else if (blend.blend_enable)
            blend_state->mode = OPENGPU_NATIVE_JOINT_BLEND_INDEXED;
        frame->attachments[i].channel_mask = blend.colormask;
        request->source_pitch[i] = frame->attachments[i].image.gem.bytes;
        frame->color_mask |= 1u << i;
    }
    if (ctx->zsbuf) {
        const unsigned slot = ctx->zsbuf->format == PIPE_FORMAT_S8_UINT ? 5 : 4;
        if (capture_sample_attachment(ctx, ctx->zsbuf, true, &frame->samples, &frame->attachments[slot]))
            return -1;
        request->source_pitch[slot] = frame->attachments[slot].image.gem.bytes;
    }
    if (!frame->samples) {
        frame->samples = attachmentless_frame_samples(ctx, OPENGPU_GALLIUM_TEXTURE_ARRAY_LAYERS);
        if (!frame->samples)
            goto unsupported;
        request->attachmentless_layers = ctx->attachmentless_layers;
    }
    const bool center_coverage = frame->samples > 1 && !ctx->rast.multisample;
    if ((center_coverage && !opengpu_native_sample_center_coverage(&runtime->limits)) ||
        (!center_coverage && (ctx->joint_sample_mask & BITFIELD_MASK(frame->samples)) != BITFIELD_MASK(frame->samples) &&
         !opengpu_native_sample_raster_mask(&runtime->limits)))
        goto unsupported;
    memcpy(blend_state->constant, ctx->blend_color.color, sizeof(blend_state->constant));
    return plan_sample_frame(frame, tile);

unsupported:
    errno = ENOTSUP;
    return -1;
}

static uint32_t native_float_word(float value)
{
    uint32_t word;
    memcpy(&word, &value, sizeof(word));
    return word;
}

static int encode_sample_stencil(const struct opengpu_context *ctx, uint32_t *state)
{
#define FACE_WORD(face, field) OPENGPU_TYPED_FRAGMENT_STATE_TESTS_##face##_##field##_WORD
#define FACE_WORDS(face) { FACE_WORD(face, FUNCTION), FACE_WORD(face, FAIL), \
    FACE_WORD(face, DEPTHFAIL), FACE_WORD(face, DEPTHPASS), FACE_WORD(face, READMASK), \
    FACE_WORD(face, WRITEMASK), FACE_WORD(face, REFERENCE) }
    static const struct {
        unsigned function, fail, depth_fail, depth_pass, read_mask, write_mask, reference;
    } words[] = {FACE_WORDS(FRONT), FACE_WORDS(BACK)};
#undef FACE_WORDS
#undef FACE_WORD

    for (unsigned face = 0; face < ARRAY_SIZE(words); ++face) {
        /* Gallium supplies a separate back state only in two-sided mode. */
        const unsigned source = ctx->dsa.stencil[1].enabled ? face : 0;
        const struct pipe_stencil_state *stencil = &ctx->dsa.stencil[source];
        unsigned func, fail, zfail, zpass;
        if (hw_compare(stencil->func, &func) || hw_stencil_op(stencil->fail_op, &fail) ||
            hw_stencil_op(stencil->zfail_op, &zfail) || hw_stencil_op(stencil->zpass_op, &zpass)) {
            errno = EINVAL;
            return -1;
        }
        state[words[face].function] = func;
        state[words[face].fail] = fail;
        state[words[face].depth_fail] = zfail;
        state[words[face].depth_pass] = zpass;
        state[words[face].read_mask] = stencil->valuemask;
        state[words[face].write_mask] = stencil->writemask;
        state[words[face].reference] = ctx->stencil_ref.ref_value[source];
    }
    state[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_STENCILENABLE_WORD] = 1;
    return 0;
}

static int encode_sample_draw_state(const struct opengpu_context *ctx,
    const struct opengpu_native_joint_raster *raster, unsigned samples, const struct opengpu_native_joint_blend *blend,
    struct opengpu_native_draw_encoding *encoding)
{
    uint32_t *draw = encoding->draw.words;
    uint32_t *state = encoding->state.words;
#define DRAW(name) draw[OPENGPU_NATIVE_BINNED_DRAW_DRAW_##name##_WORD]
#define STATE(name) state[OPENGPU_TYPED_FRAGMENT_STATE_##name##_WORD]
    /* Gallium and the native rasterizer use opposite signed-area conventions. */
    DRAW(RASTER_FRONTFACECCW) = !raster->front_ccw;
    DRAW(RASTER_CULLMODE) = raster->cull == PIPE_FACE_BACK ? GPU_CULL_BACK :
        raster->cull == PIPE_FACE_FRONT ? GPU_CULL_FRONT :
        raster->cull == PIPE_FACE_FRONT_AND_BACK ? GPU_CULL_FRONT_AND_BACK : GPU_CULL_NONE;
    DRAW(RASTER_LINEWIDTH) = native_float_word(raster->line_width);
    DRAW(RASTER_POINTSIZE) = native_float_word(raster->point_size);
    DRAW(RASTER_SCISSORENABLE) = raster->scissor;
    DRAW(RASTER_SCISSORMINX) = raster->min_x;
    DRAW(RASTER_SCISSORMINY) = raster->min_y;
    DRAW(RASTER_SCISSORMAXX) = raster->max_x;
    DRAW(RASTER_SCISSORMAXY) = raster->max_y;
    DRAW(VERTEX_VIEWPORT_EXTENTX) = raster->width;
    DRAW(VERTEX_VIEWPORT_EXTENTY) = raster->height;
    DRAW(VERTEX_VIEWPORT_X) = (uint32_t)raster->x;
    DRAW(VERTEX_VIEWPORT_Y) = (uint32_t)raster->y;
    DRAW(VERTEX_VIEWPORT_NEARDEPTH) = native_float_word(raster->near_depth);
    DRAW(VERTEX_VIEWPORT_FARDEPTH) = native_float_word(raster->far_depth);
    if (raster->polygon_offset) {
        /* Version 2 admits the signed offset state consumed by the rasterizer. */
        DRAW(RASTER_VERSION) = 2u;
        DRAW(RASTER_POLYGONOFFSETENABLE) = 1u;
        DRAW(RASTER_POLYGONOFFSETFACTOR) = native_float_word(raster->polygon_offset_factor);
        DRAW(RASTER_POLYGONOFFSETUNITS) = native_float_word(raster->polygon_offset_units);
    }
    const unsigned full_coverage = BITFIELD_MASK(samples);
    const unsigned sample_mask = ctx->joint_sample_mask & full_coverage;
    if (!STATE(RASTERMASK) && sample_mask != full_coverage)
        STATE(RASTERMASK) = 16u | sample_mask;
    if (blend->mode != OPENGPU_NATIVE_JOINT_BLEND_OFF) {
        const bool advanced = blend->mode == OPENGPU_NATIVE_JOINT_BLEND_ADVANCED;
        STATE(VERSION) = advanced ? OPENGPU_NATIVE_ADVANCED_BLEND_FRAGMENT_STATE_PAYLOAD_VERSION :
            OPENGPU_TYPED_FRAGMENT_STATE_BLEND_DRAW_VERSION_INDEXED;
        STATE(BLEND_VERSION) = advanced ? OPENGPU_NATIVE_ADVANCED_BLEND_BLEND_STATE_VERSION :
            OPENGPU_TYPED_FRAGMENT_STATE_BLEND_VERSION_INDEXED;
        memcpy(&STATE(BLEND_BUFFERS0), blend->buffers, sizeof(blend->buffers));
        for (unsigned i = 0; i < ARRAY_SIZE(blend->constant); ++i)
            state[OPENGPU_TYPED_FRAGMENT_STATE_BLEND_CONSTANT0_WORD + i] = native_float_word(blend->constant[i]);
    }
    if (ctx->zsbuf && ctx->dsa.depth_enabled) {
        unsigned function;
        if (hw_compare(ctx->dsa.depth_func, &function)) {
            errno = EINVAL;
            return -1;
        }
        STATE(TESTS_DEPTHENABLE) = 1;
        STATE(TESTS_DEPTHFUNCTION) = function;
        STATE(TESTS_DEPTHWRITE) = ctx->dsa.depth_writemask;
    }
    if (ctx->zsbuf && util_format_has_stencil(util_format_description(ctx->zsbuf->format)) &&
        ctx->dsa.stencil[0].enabled && encode_sample_stencil(ctx, state))
        return -1;
#undef STATE
#undef DRAW
    return 0;
}

static struct pipe_fence_handle *create_native_draw_fence(struct pipe_screen *screen)
{
    struct pipe_fence_handle *fence = CALLOC_STRUCT(pipe_fence_handle);
    if (!fence)
        return NULL;
    fence->fd = pipe_opengpu_screen_fd(opengpu_screen_gpu(screen));
    if (opengpu_sync_create(fence->fd, &fence->syncobj)) {
        FREE(fence);
        return NULL;
    }
    pipe_reference_init(&fence->reference, 1);
    return fence;
}

static void retain_native_draw_fence(struct opengpu_context *ctx, struct pipe_fence_handle *fence)
{
    ctx->base.screen->fence_reference(ctx->base.screen, &ctx->joint_fence, NULL);
    ctx->joint_fence = fence;
    ctx->joint_fence_complete = false;
}

static void identify_sample_frame(struct opengpu_context *ctx, struct opengpu_native_frame_request *frame)
{
    if (++ctx->joint_pass == 0)
        ++ctx->joint_pass;
    frame->context = opengpu_gallium_context_id(&ctx->base);
    frame->pass = ctx->joint_pass;
    frame->generation = ctx->joint_pass;
    frame->state_count = 1;
}

static int submit_sample_frame(struct opengpu_context *ctx, struct opengpu_native_sample_frame_request *request,
    const struct opengpu_native_tile_layout *tile, uint64_t primitives,
    const struct opengpu_native_binned_draw *draw, const struct drm_opengpu_native_layered_draw_plan *plan,
    const struct opengpu_typed_fragment_state *state, const struct drm_opengpu_joint_texture_bindings *textures,
    const struct opengpu_native_graphics_sources *resources, unsigned feedback_id, bool discard)
{
    struct pipe_screen *screen = ctx->base.screen;
    const struct opengpu_native_sample_runtime *runtime = request->runtime;
    struct opengpu_native_frame_request *frame = &request->frame;
    enum { PRIMITIVES, DIRECTORY, POOL, SCRATCH, COMPLETION = SCRATCH + 4, WORK_COUNT };
    struct opengpu_native_joint_view work[WORK_COUNT] = {0};
    const uint64_t sizes[WORK_COUNT] = {
        [PRIMITIVES] = draw ? MAX2(UINT64_C(65536), primitives * 16384) : 4096,
        [DIRECTORY] = (uint64_t)tile->tile_count * 64,
        [POOL] = draw ? MAX2(UINT64_C(16), (uint64_t)tile->tile_count + primitives) * 4096 : 4096,
        [COMPLETION] = OPENGPU_NATIVE_LAYERED_COMPLETION_BYTES,
    };
    struct pipe_fence_handle *fence = NULL;
    int status = -1;
    for (unsigned i = 0; i < ARRAY_SIZE(work); ++i)
        if (allocate_joint_view(screen, sizes[i] ? sizes[i] : frame->scratch_stride, &work[i]))
            goto done;
    frame->primitives = native_frame_view(&work[PRIMITIVES]);
    frame->directory = native_frame_view(&work[DIRECTORY]);
    frame->pool[0] = native_frame_view(&work[POOL]);
    for (unsigned i = 0; i < runtime->limits.engines; ++i)
        frame->scratch[i] = native_frame_view(&work[SCRATCH + i]);

    struct opengpu_native_frame_encoding encoded_frame;
    struct opengpu_native_sample_job_encoding job;
    const struct opengpu_native_frame_gem gem = native_frame_view(&work[COMPLETION]);
    const struct drm_opengpu_compute_uniform_view completion = {.handle = gem.handle, .bytes = gem.bytes};
    int error = opengpu_native_sample_frame_encode(request, &encoded_frame);
    if (!error)
        error = opengpu_native_sample_job_encode(runtime, frame->context, frame->pass, frame->generation,
            !!draw, &completion, &job);
    if (error) {
        errno = -error;
        goto done;
    }
    fence = create_native_draw_fence(screen);
    if (!fence)
        goto done;
    const struct opengpu_native_sample_submit_sources submission = {
        .runtime = runtime, .job = &job, .frame = &encoded_frame, .draws = draw,
        .states = state, .plans = plan, .draw_count = !!draw, .state_count = 1, .out_syncobj = fence->syncobj,
        .textures = textures, .feedback_id = feedback_id,
        .fragment_buffers = resources && !resources->fragment_images ? &resources->fragment_buffers : NULL,
        .fragment_resources = resources && resources->fragment_images ? &resources->fragment_resources : NULL,
        .feedback_flags = discard ? OPENGPU_NATIVE_LAYERED_FEEDBACK_DISCARD : 0,
    };
    uint64_t sequence;
    if (opengpu_native_sample_graphics_submit(&ctx->base, &submission, &sequence))
        goto done;
    retain_native_draw_fence(ctx, fence);
    fence = NULL;
    status = 0;

done:
    {
        int saved = errno;
        screen->fence_reference(screen, &fence, NULL);
        for (unsigned i = 0; i < ARRAY_SIZE(work); ++i)
            pipe_resource_reference(&work[i].resource, NULL);
        errno = saved;
    }
    if (!status && (wait_joint_draw(ctx) ||
        opengpu_sync_wait_success(ctx->joint_fence->fd, ctx->joint_fence->syncobj, 0)))
        status = -1;
    if (!status && draw && ctx->trace_draws)
        fprintf(stderr, "opengpu: complete native draw target=%ux%u samples=%u primitives=%llu\n",
                frame->width, frame->height, frame->samples, (unsigned long long)primitives);
    return status;
}

static int submit_sample_draw(struct opengpu_context *ctx, const struct pipe_draw_info *info,
    const struct pipe_draw_start_count_bias *draw, unsigned token)
{
    struct pipe_screen *screen = ctx->base.screen;
    const struct opengpu_native_sample_runtime *runtime = opengpu_screen_sample_runtime(screen);
    const struct opengpu_shader *vs = ctx->sample_shaders[0], *fs = ctx->sample_shaders[1];
    const bool feedback = ctx->joint_target_count != 0;
    if (!draw->count || !info->instance_count)
        return 0;
    if (!runtime || !vs || !fs || ctx->joint_stages[PIPE_SHADER_GEOMETRY] ||
        (feedback && (!vs->joint || !vs->joint->feedback.buffers)) ||
        (info->index_size && info->primitive_restart &&
         info->restart_index != BITFIELD_MASK(8u * MIN2(info->index_size, 4u)))) {
        errno = ENOTSUP;
        return -1;
    }
    const bool buffered = fs->joint && fs->joint->fragment_buffers;
    if (buffered && (feedback || !runtime->limits.fragment_buffers)) {
        errno = EOPNOTSUPP;
        return -1;
    }
    const struct tgsi_token *vs_tokens = vs->joint ? vs->joint->tokens : vs->sample_tokens;
    const struct tgsi_token *fs_tokens = fs->joint ? fs->joint->tokens : fs->sample_tokens;
    struct opengpu_native_joint_raster raster;
    bool discard = false;
    int status = capture_joint_raster(ctx, &raster, feedback, true, true, &discard);
    if (status)
        return status < 0 ? -1 : 0;
    struct opengpu_native_sample_frame_request frame_request = {.runtime = runtime};
    struct opengpu_native_frame_request *frame = &frame_request.frame;
    struct opengpu_native_tile_layout tile;
    struct opengpu_native_joint_blend blend = {0};
    if (capture_sample_frame(ctx, runtime, &frame_request, &blend, &tile))
        return -1;
    if (!ctx->sample_program) {
        const struct opengpu_native_tess_texture_link *arrays = NULL;
        if (ctx->fragment_textures && fs->joint && fs->joint->linked &&
            pipe_opengpu_screen_native_fragment_sampler_arrays(opengpu_screen_gpu(screen)))
            arrays = &fs->joint->textures;
        if (buffered)
            ctx->sample_program = opengpu_native_sample_program_create_buffers(&ctx->base, vs_tokens, fs_tokens);
        else if (ctx->fragment_textures)
            ctx->sample_program = opengpu_native_sample_program_create_textured(&ctx->base, vs_tokens, fs_tokens,
                arrays, ctx->vertex_textures);
        else
            ctx->sample_program = opengpu_native_sample_program_create(&ctx->base, vs_tokens, fs_tokens);
    }
    if (!ctx->sample_program)
        return -1;
    struct opengpu_native_graphics_sources sources;
    const bool center_coverage = frame->samples > 1 && !ctx->rast.multisample;
    if (opengpu_native_sample_program_sources(&ctx->base, ctx->sample_program,
            center_coverage ? 0 : tile.sample_mode, &sources))
        return -1;
    if (blend.mode == OPENGPU_NATIVE_JOINT_BLEND_ADVANCED &&
        !(sources.advanced_blend_modes & (1u << ctx->blend.advanced_blend_func))) {
        errno = ENOTSUP;
        return -1;
    }
    struct opengpu_native_joint_catalog_draw inputs;
    if (capture_native_draw_inputs(&ctx->base, info, draw, sources.layout[0].attributes, &inputs))
        return -1;

    identify_sample_frame(ctx, frame);
    struct opengpu_native_sample_shader_layout storage;
    if (!opengpu_native_sample_shader_layout(6, sources.layout[1].varyings, sources.layout[1].colors,
            runtime->limits.capacity, &storage)) {
        errno = ENOTSUP;
        return -1;
    }
    frame->scratch_stride = storage.prefix_bytes;
    const uint64_t primitives = (uint64_t)(info->mode == PIPE_PRIM_TRIANGLES ? draw->count / 3 : draw->count)
        * info->instance_count;
    if (primitives > UINT32_MAX) {
        errno = E2BIG;
        return -1;
    }
    struct opengpu_native_joint_view vertex_scratch = {0};
    const uint64_t vertex_bytes = opengpu_native_uniform_vertex_bytes(&sources.layout[0]);
    if (allocate_joint_view(screen, vertex_bytes, &vertex_scratch))
        return -1;
    status = -1;

    struct opengpu_native_draw_request request = {
        .context = &ctx->base, .sources = &sources, .pass = frame->pass, .generation = frame->generation,
        .state_count = 1, .token = token, .width = ctx->width, .height = ctx->height,
        .sample_mode = tile.sample_mode, .topology = info->mode, .count = inputs.count,
        .instances = inputs.instances, .first_vertex = inputs.first_vertex, .base_instance = inputs.base_instance,
        .indices = native_source_view(&inputs.indices), .index_format = inputs.index_format,
        .base_vertex = inputs.base_vertex, .primitive_restart = inputs.indexed && info->primitive_restart,
        .vertex_scratch = native_source_view(&vertex_scratch),
        .center_coverage = center_coverage,
    };
    memcpy(request.attributes, inputs.attributes, sizeof(request.attributes));
    for (unsigned i = 0; i < ARRAY_SIZE(request.bindings); ++i)
        request.bindings[i] = (struct opengpu_native_draw_binding){
            native_source_view(&inputs.bindings[i].view), inputs.bindings[i].stride, inputs.bindings[i].divisor,
        };
    if (fs->joint)
        memcpy(request.color_types, fs->joint->fragment.color_types, sizeof(request.color_types));

    struct opengpu_native_draw_encoding encoding;
    struct drm_opengpu_native_layered_draw_plan plan;
    if (opengpu_native_sample_draw_encode(&request, &encoding) ||
        encode_sample_draw_state(ctx, &raster, frame->samples, &blend, &encoding))
        goto done;
    if (ctx->blend.dither && opengpu_native_sample_ordered_dither(&runtime->limits)) {
        uint32_t *tests = &encoding.state.words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_WORD];
        if (*tests == OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_ALPHA_TO_COVERAGE)
            *tests = OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_ORDERED_DITHER_COVERAGE;
        else if (*tests == 1)
            *tests = OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_ORDERED_DITHER;
        else {
            errno = EINVAL;
            goto done;
        }
    }
    int error = opengpu_native_sample_ordinary_plan(runtime, &encoding.plan, &plan);
    if (error) {
        errno = -error;
        goto done;
    }
    struct drm_opengpu_joint_texture_bindings textures = {0};
    if (capture_sample_textures(ctx, &sources, &textures))
        goto done;
    const unsigned kind = info->mode == PIPE_PRIM_POINTS ? 0 : info->mode <= PIPE_PRIM_LINE_STRIP ? 1 : 2;
    if (feedback)
        status = prepare_joint_feedback_capture(ctx, vs->joint, &vs->joint->feedback,
            &sources.programs[PIPE_SHADER_VERTEX], kind);
    if (!feedback || !status)
        status = submit_sample_frame(ctx, &frame_request, &tile, primitives, &encoding.draw, &plan, &encoding.state,
            textures.count ? &textures : NULL, buffered ? &sources : NULL,
            feedback ? ctx->joint_capture->id : 0, discard);
    free((void *)(uintptr_t)textures.bindings);
    if (!status && feedback)
        status = joint_feedback_checkpoint(ctx, ctx->joint_capture);

done:
    {
        int saved = errno;
        pipe_resource_reference(&vertex_scratch.resource, NULL);
        errno = saved;
    }
    return status;
}

static bool uses_native_sample_draw(struct opengpu_context *ctx, const struct pipe_draw_info *info)
{
    const struct opengpu_native_sample_runtime *runtime = opengpu_screen_sample_runtime(ctx->base.screen);
    if (!ctx->native_sample_cache || !runtime)
        return false;
    if (ctx->blend.dither && opengpu_native_sample_ordered_dither(&runtime->limits))
        return true;
    /* The protected sample draw carries advanced blend state and the visibility counter identity. */
    if (ctx->blend.advanced_blend_func || ctx->active_visibility_query || ctx->attachmentless_samples)
        return true;
    if (ctx->blend.independent_blend_enable && ctx->cbufs[0] &&
        opengpu_native_color_format(ctx->cbufs[0]->format) >= 0 &&
        pipe_opengpu_screen_native_indexed_blend(opengpu_screen_gpu(ctx->base.screen)))
        return true;
    if (info->instance_count != 1 || info->start_instance)
        return true;
    for (unsigned i = 0; i < ctx->nr_ve; ++i)
        if (ctx->ve[i].instance_divisor)
            return true;
    /* The legacy render job only maps color slot zero. */
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->cbufs); ++i)
        if (ctx->cbufs[i] && (i > 0 || opengpu_resource(ctx->cbufs[i]->texture)->joint_color))
            return true;
    if (ctx->zsbuf && opengpu_resource(ctx->zsbuf->texture)->joint_depth)
        return true;
    if (ctx->vertex_textures && ctx->sample_shaders[0] && ctx->sample_shaders[0]->joint &&
        ctx->sample_shaders[0]->joint->textures.samplers)
        return true;
    if (ctx->fragment_textures && !ctx->fs_view && ctx->sample_shaders[1] && ctx->sample_shaders[1]->samples)
        return true;
    return (ctx->sample_shaders[0] && ctx->sample_shaders[0]->joint_only) ||
           (ctx->sample_shaders[1] && ctx->sample_shaders[1]->joint_only);
}

static int submit_sample_client_indices(struct opengpu_context *ctx, const struct pipe_draw_info *info,
    const struct pipe_draw_start_count_bias *draw, unsigned token)
{
    if (!draw->count || !info->instance_count)
        return 0;

    unsigned size = info->index_size;
    uint64_t start = (uint64_t)draw->start * size;
    uint64_t bytes = (uint64_t)draw->count * size;
    uintptr_t address = (uintptr_t)info->index.user;
    if ((size != 1 && size != 2 && size != 4) || !address ||
        bytes > UINT_MAX || start > UINTPTR_MAX - address ||
        bytes > UINTPTR_MAX - address - start) {
        errno = EINVAL;
        return -1;
    }

    struct pipe_resource *indices = NULL;
    unsigned offset = 0;
    u_upload_data(ctx->base.stream_uploader, 0, bytes, 4, (const void *)(address + start), &offset, &indices);
    u_upload_unmap(ctx->base.stream_uploader);
    if (!indices) {
        errno = ENOMEM;
        return -1;
    }

    struct pipe_draw_info uploaded = *info;
    struct pipe_draw_start_count_bias bound_draw = *draw;
    uploaded.has_user_indices = false;
    uploaded.take_index_buffer_ownership = false;
    uploaded.index.resource = indices;
    bound_draw.start = offset / size;
    int result = submit_sample_draw(ctx, &uploaded, &bound_draw, token);
    int saved = errno;
    pipe_resource_reference(&indices, NULL);
    errno = saved;
    return result;
}

static void draw_native_samples(struct pipe_context *pipe, const struct pipe_draw_info *info,
    unsigned drawid_offset, const struct pipe_draw_indirect_info *indirect,
    const struct pipe_draw_start_count_bias *draws, unsigned num_draws)
{
    if (indirect || !draws || info->mode > PIPE_PRIM_TRIANGLE_FAN) {
        draw_queries_failed(octx(pipe));
        reject("native sample draws require direct points, lines or triangles");
        return;
    }
    for (unsigned i = 0; i < num_draws; ++i) {
        unsigned token = drawid_offset + (info->increment_draw_id ? i : 0);
        int result = info->has_user_indices
            ? submit_sample_client_indices(octx(pipe), info, draws + i, token)
            : submit_sample_draw(octx(pipe), info, draws + i, token);
        if (result) {
            draw_queries_failed(octx(pipe));
            GPU_CONTEXT_FAILED(pipe, "native sample submission or retirement failed");
            return;
        }
    }
}

static int submit_joint_draw(struct opengpu_context *ctx, const struct pipe_draw_info *info,
    const struct pipe_draw_start_count_bias *draw, unsigned token,
    struct opengpu_native_five_source *source, const struct opengpu_native_five_description *shader,
    const struct opengpu_native_joint_texture_binding *textures, unsigned texture_count)
{
    struct pipe_screen *screen = ctx->base.screen;
    const struct opengpu_native_frame_limits *limits = opengpu_screen_joint_frame_limits(screen);
    const unsigned patch_vertices = shader->tess[0].layout.input_vertices;
    const unsigned patches = draw->count / patch_vertices;
    const uint64_t total = (uint64_t)patches * info->instance_count;
    struct opengpu_native_joint_catalog_draw catalog;
    struct opengpu_native_joint_build_source *owner = NULL;
    struct pipe_fence_handle *fence = NULL;
    const bool feedback = ctx->joint_target_count != 0;
    bool discard = false;
    if (!total)
        return 0;
    if (total > UINT32_MAX) {
        errno = E2BIG;
        return -1;
    }
    if (opengpu_native_joint_capture_draw(&ctx->base, info, draw, shader->vertex_layout.attributes, &catalog))
        return -1;
    int status = capture_joint_raster(ctx, &catalog.raster, feedback, shader->fragment.metadata.requires_sample_owner,
        false, &discard);
    if (status)
        return status < 0 ? status : 0;
    if (++ctx->joint_pass == 0)
        ++ctx->joint_pass;
    const unsigned pass = ctx->joint_pass;
    catalog.token = token;
    const struct opengpu_native_joint_invocation invocation = {pass, 0, patch_vertices};
    const struct opengpu_native_joint_range_request range = {
        .flags = 3, .patch_count = total, .patches_per_instance = patches,
        .instances = info->instance_count,
    };
    const struct opengpu_native_sample_runtime *sample = opengpu_screen_sample_runtime(screen);
    struct opengpu_native_joint_build_request request = {
        .context = &ctx->base, .pass = pass, .generation = pass, .state_count = 1,
        .ordered_dither = ctx->blend.dither && sample && opengpu_native_sample_ordered_dither(&sample->limits),
        .draws = &catalog, .draw_count = 1, .invocations = &invocation, .invocation_count = 1,
        .ranges = &range, .range_count = 1,
        .textures = textures, .texture_count = texture_count,
    };
    struct opengpu_native_joint_frame *frame = &request.frame;
    struct opengpu_native_tile_layout tile;
    if (capture_joint_frame(ctx, shader, limits, frame, &request.blend, &tile))
        return -1;
    if (ctx->blend.alpha_to_coverage && ctx->rast.multisample && frame->samples > 1) {
        if (!sample || !opengpu_native_sample_alpha_to_coverage(&sample->limits)) {
            errno = ENOTSUP;
            return -1;
        }
        request.alpha_to_coverage = true;
    }

    const uint64_t vertex_bytes = (7 + 4 * shader->vertex_layout.attributes +
        4 * shader->vertex_layout.varyings) * 512u;
    /* Reserve independent writable space for the primitive arena and tile
     * pages. Exhaustion remains a hardware completion failure. */
    const uint64_t primitives = MAX2(UINT64_C(65536), total * 16384);
    const uint64_t pool = MAX2(UINT64_C(16), (uint64_t)tile.tile_count + total) * 4096;
    struct opengpu_native_joint_view *work[] = {
        &catalog.scratch, &frame->primitives, &frame->directory, &frame->pool[0],
        &frame->scratch[0], &frame->scratch[1], &frame->scratch[2], &frame->scratch[3],
    };
    const uint64_t bytes[] = {
        vertex_bytes, primitives, (uint64_t)tile.tile_count * 64, pool,
        shader->fragment.metadata.prefix_bytes, shader->fragment.metadata.prefix_bytes,
        shader->fragment.metadata.prefix_bytes, shader->fragment.metadata.prefix_bytes,
    };
    status = -1;
    for (unsigned i = 0; i < ARRAY_SIZE(work); ++i)
        if (allocate_joint_view(screen, bytes[i], work[i]))
            goto done;
    if (feedback) {
        if (prepare_joint_feedback_capture(ctx, ctx->joint_stages[PIPE_SHADER_GEOMETRY], &shader->feedback,
                &shader->code[PIPE_SHADER_GEOMETRY], shader->geometry.layout.output_topology))
            goto done;
        request.feedback_id = ctx->joint_capture->id;
        request.feedback_discard = discard;
    }
    owner = opengpu_native_joint_geometry_build_source_create_driver(&request, source);
    if (!owner)
        goto done;
    fence = create_native_draw_fence(screen);
    if (!fence)
        goto done;
    uint64_t sequence;
    if (opengpu_native_joint_build_source_submit(owner, 0, fence->syncobj, &sequence))
        goto done;

    /* The accepted DRM owner holds its own GEMs and fence before userspace
     * releases the source bundle. Keep an unresolved fence for later waits. */
    retain_native_draw_fence(ctx, fence);
    fence = NULL;
    status = 0;
done:
    {
        int saved = errno;
        screen->fence_reference(screen, &fence, NULL);
        opengpu_native_joint_build_source_destroy(owner);
        for (unsigned i = 0; i < ARRAY_SIZE(work); ++i)
            pipe_resource_reference(&work[i]->resource, NULL);
        errno = saved;
    }
    if (!status) {
        const struct pipe_fence_handle *accepted = ctx->joint_fence;
        if (wait_joint_draw(ctx) || opengpu_sync_wait_success(accepted->fd, accepted->syncobj, 0))
            status = -1;
        else if (feedback)
            status = joint_feedback_checkpoint(ctx, ctx->joint_capture);
    }
    return status;
}

static void draw_joint_patches(struct pipe_context *pipe, const struct pipe_draw_info *info,
    unsigned drawid_offset, const struct pipe_draw_indirect_info *indirect,
    const struct pipe_draw_start_count_bias *draws, unsigned num_draws)
{
    if (!num_draws)
        return;
    if (octx(pipe)->joint_feedback_error) {
        draw_queries_failed(octx(pipe));
        errno = octx(pipe)->joint_feedback_error;
        gpu_failed("joint feedback state");
        return;
    }
    if (!opengpu_screen_joint_frame_limits(pipe->screen) || !draws || indirect) {
        draw_queries_failed(octx(pipe));
        reject("joint PATCHES require a verified profile and direct draws");
        return;
    }
    struct opengpu_native_five_source *source = opengpu_native_five_context_source(pipe);
    if (!source) {
        draw_queries_failed(octx(pipe));
        gpu_failed("joint PATCHES shader or uniform state");
        return;
    }
    struct opengpu_native_five_description shader;
    struct opengpu_native_joint_texture_binding *textures = NULL;
    unsigned texture_count = 0;
    if (opengpu_native_five_source_describe(source, &shader)) {
        draw_queries_failed(octx(pipe));
        gpu_failed("joint PATCHES shader description");
    } else if (capture_joint_textures(octx(pipe), &textures, &texture_count)) {
        draw_queries_failed(octx(pipe));
        gpu_failed("joint PATCHES texture bindings");
    } else {
        for (unsigned i = 0; i < num_draws; ++i) {
            unsigned token = drawid_offset + (info->increment_draw_id ? i : 0);
            if (submit_joint_draw(octx(pipe), info, draws + i, token, source, &shader, textures, texture_count)) {
                draw_queries_failed(octx(pipe));
                GPU_CONTEXT_FAILED(pipe, "joint PATCHES submission or retirement failed");
                break;
            }
        }
    }
    free(textures);
    opengpu_native_five_source_destroy(source);
}
#endif

static int read_indirect_draw(struct pipe_context *pipe, const struct pipe_draw_indirect_info *indirect,
                              struct pipe_draw_info *info, struct pipe_draw_start_count_bias *draw)
{
    struct pipe_resource *buffer = indirect->buffer;
    const unsigned bytes = (info->index_size ? 5u : 4u) * sizeof(uint32_t);
    /* Mesa's ES entry supplies one command at a time when the multi-draw
     * and stream-output count capabilities are absent. */
    if (!buffer || buffer->screen != pipe->screen || buffer->target != PIPE_BUFFER ||
        indirect->count_from_stream_output || indirect->indirect_draw_count || indirect->draw_count != 1 ||
        ((indirect->offset | indirect->stride) & 3u) || indirect->offset > buffer->width0 ||
        bytes > buffer->width0 - indirect->offset) {
        errno = EINVAL;
        return -1;
    }

    /* The graphics fence has already retired. Publish accepted compute
     * writes before the CPU consumes a command from a compute output buffer. */
    struct opengpu_context *ctx = octx(pipe);
    if (ctx->cs_gpu && pipe_opengpu_compute_barrier(ctx->cs_gpu, ctx->fence_timeout_ms))
        return -1;
    struct pipe_transfer *transfer = NULL;
    const void *mapping = pipe_buffer_map_range(pipe, buffer, indirect->offset, bytes, PIPE_MAP_READ, &transfer);
    if (!mapping)
        return -1;
    uint32_t command[5];
    memcpy(command, mapping, bytes);
    pipe_buffer_unmap(pipe, transfer);

    *draw = (struct pipe_draw_start_count_bias){.count = command[0], .start = command[2]};
    info->instance_count = command[1];
    info->start_instance = command[info->index_size ? 4 : 3];
    info->index_bounds_valid = false;
    if (info->index_size) {
        int32_t base_vertex;
        memcpy(&base_vertex, &command[3], sizeof(base_vertex));
        draw->index_bias = base_vertex;
    }
    return 0;
}

static void draw_vbo(struct pipe_context *pipe,
                     const struct pipe_draw_info *info,
                     unsigned drawid_offset,
                     const struct pipe_draw_indirect_info *indirect,
                     const struct pipe_draw_start_count_bias *draws,
                     unsigned num_draws)
{
    opengpu_draw_body body = draw_restart_impl;
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_draw_info direct_info;
    struct pipe_draw_start_count_bias direct_draw;

    if (conditional_render_discards(ctx)) {
        draw_with_index_ownership(pipe, info, drawid_offset, indirect, draws, num_draws, NULL);
        return;
    }
    if (wait_joint_draw(ctx)) {
        gpu_failed("pending joint draw before draw");
        goto fail;
    }
    if (indirect) {
        direct_info = *info;
        if (read_indirect_draw(pipe, indirect, &direct_info, &direct_draw)) {
            gpu_failed("indirect draw command read failed");
            goto fail;
        }
        info = &direct_info;
        indirect = NULL;
        draws = &direct_draw;
        num_draws = 1;
        if (!direct_draw.count || !direct_info.instance_count) {
            draw_with_index_ownership(pipe, info, drawid_offset, NULL, draws, num_draws, NULL);
            return;
        }
    }
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (info->mode == PIPE_PRIM_PATCHES) {
        body = draw_joint_patches;
    } else if (ctx->joint_stages[PIPE_SHADER_GEOMETRY] &&
               ctx->joint_stages[PIPE_SHADER_TESS_CTRL] &&
               ctx->joint_stages[PIPE_SHADER_TESS_EVAL]) {
        /* Ordinary draws with a bound geometry stage (and passthrough
         * tessellation) go through the joint five-stage submission
         * instead of the sample path, which rejects GS-bound contexts. */
        body = draw_joint_patches;
    } else if (ctx->joint_feedback_error || (ctx->joint_target_count &&
        !opengpu_screen_vertex_feedback(pipe->screen))) {
        reject("ordinary stream output requires protected vertex feedback");
        goto fail;
    } else if (ctx->joint_target_count || uses_native_sample_draw(ctx, info)) {
        body = draw_native_samples;
    }
#endif
    draw_with_index_ownership(pipe, info, drawid_offset, indirect, draws, num_draws, body);
    return;

fail:
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    draw_queries_failed(ctx);
#endif
    draw_with_index_ownership(pipe, info, drawid_offset, indirect, draws, num_draws, NULL);
}

static void *buffer_map(struct pipe_context *pipe, struct pipe_resource *resource,
                        unsigned level, unsigned usage, const struct pipe_box *box,
                        struct pipe_transfer **out)
{
    struct opengpu_resource *res;
    struct pipe_transfer *xfer;
    uint8_t *map;
    uint64_t bytes, offset, end;
    uint32_t stride = 0;

    if (out)
        *out = NULL;
    if (!resource || !box || !out || box->x < 0 ||
        box->y < 0 || box->z < 0 || box->width <= 0 || box->height <= 0 || box->depth <= 0) {
        errno = EINVAL;
        return NULL;
    }
    if (wait_joint_draw(octx(pipe)))
        return NULL;
    res = opengpu_resource(resource);
    bytes = pipe_opengpu_resource_size(res->gpu);
    if (resource->nr_samples > 1) {
        errno = ENOTSUP;
        return NULL;
    }
    if (res->image.levels) {
        if (level >= res->image.levels) { errno = EINVAL; return NULL; }
        const struct opengpu_image_level *m = &res->image.level[level];
        stride = m->row_pitch;
        if (!opengpu_gallium_image_region(&res->image, m, box, &offset, &end)) {
            errno = EINVAL;
            return NULL;
        }
    } else if (level || box->z || box->depth != 1) {
        errno = EINVAL; return NULL;
    } else if (resource->target == PIPE_BUFFER) {
        if (box->y || box->height != 1 ||
            (uint64_t)box->x > resource->width0 ||
            (uint64_t)box->width > resource->width0 - (uint64_t)box->x) {
            errno = EINVAL;
            return NULL;
        }
        offset = (uint64_t)box->x;
        end = offset + (uint64_t)box->width;
    } else {
        if ((resource->target != PIPE_TEXTURE_2D &&
             resource->target != PIPE_TEXTURE_RECT) ||
            (uint64_t)box->x > resource->width0 ||
            (uint64_t)box->width > resource->width0 - (uint64_t)box->x ||
            (uint64_t)box->y > resource->height0 ||
            (uint64_t)box->height > resource->height0 - (uint64_t)box->y ||
            (uint64_t)resource->width0 * 4u > UINT32_MAX) {
            errno = EINVAL;
            return NULL;
        }
        stride = pipe_opengpu_resource_pitch(res->gpu);
        /* Generic depth GEMs are tightly packed and carry no pitch metadata. */
        if (!stride)
            stride = resource->width0 * 4u;
        if ((uint64_t)stride < (uint64_t)resource->width0 * 4u) {
            errno = EINVAL;
            return NULL;
        }
        offset = (uint64_t)box->y * stride + (uint64_t)box->x * 4u;
        end = offset + (uint64_t)(box->height - 1) * stride +
              (uint64_t)box->width * 4u;
    }
    if (offset > bytes || end > bytes || end > SIZE_MAX) {
        errno = EINVAL;
        return NULL;
    }
    /* Imported images may end partway through a cache line. Reject a write
     * before handing out the mapping if its covering line is outside the
     * allocation and therefore cannot be published to the GPU. */
    if ((usage & PIPE_MAP_WRITE) && (bytes & 63u) &&
        (end > UINT64_MAX - 63u || ((end + 63u) & ~UINT64_C(63)) > bytes)) {
        errno = EINVAL;
        return NULL;
    }
    map = pipe_opengpu_resource_map(res->gpu);
    if (!map)
        return NULL;
    xfer = CALLOC_STRUCT(pipe_transfer);
    if (!xfer)
        return NULL;
    /* The transfer can outlive the caller's resource reference. */
    pipe_resource_reference(&xfer->resource, resource);
    xfer->level = level;
    xfer->usage = usage;
    xfer->box = *box;
    xfer->stride = stride;
    xfer->layer_stride = res->image.levels ? res->image.level[level].plane_pitch : 0;
    *out = xfer;
    return map + (size_t)offset;
}

static void buffer_unmap(struct pipe_context *pipe, struct pipe_transfer *xfer)
{
    struct opengpu_context *ctx = octx(pipe);
    struct opengpu_resource *res = opengpu_resource(xfer->resource);
    struct pipe_opengpu_fence *fence = NULL;
    int saved_errno = 0;

    if (xfer->usage & PIPE_MAP_WRITE) {
        uint64_t offset = 0;
        uint64_t bytes = pipe_opengpu_resource_size(res->gpu);

        if (xfer->resource->target == PIPE_BUFFER) {
            uint64_t end = (uint64_t)xfer->box.x + xfer->box.width;

            offset = (uint64_t)xfer->box.x & ~UINT64_C(63);
            bytes = ((end + 63u) & ~UINT64_C(63)) - offset;
        } else if (bytes & 63u) {
            uint64_t start = (uint64_t)xfer->box.y * xfer->stride +
                             (uint64_t)xfer->box.x * 4u;
            uint64_t end = start + (uint64_t)(xfer->box.height - 1) * xfer->stride +
                           (uint64_t)xfer->box.width * 4u;

            /* buffer_map proved this complete cache-line span fits. */
            offset = start & ~UINT64_C(63);
            bytes = ((end + 63u) & ~UINT64_C(63)) - offset;
        }
        if (pipe_opengpu_invalidate(ctx->gpu, res->gpu, offset, bytes, &fence) ||
            pipe_opengpu_fence_finish(ctx->gpu, fence, ctx->fence_timeout_ms)) {
            saved_errno = errno;
            gpu_failed("buffer invalidate failed");
        }
        pipe_opengpu_fence_reference(&fence, NULL);
    }
    pipe_resource_reference(&xfer->resource, NULL);
    FREE(xfer);
    if (saved_errno)
        errno = saved_errno;
}

static bool blit_depth_format(enum pipe_format format)
{
    return format == PIPE_FORMAT_Z24_UNORM_S8_UINT ||
           format == PIPE_FORMAT_Z24X8_UNORM;
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static unsigned clip_sample_resolve_axis(int source, int destination, int size, unsigned source_limit,
    int64_t clip_min, int64_t clip_max, unsigned *source_start, unsigned *destination_start)
{
    const int64_t first = MAX3(INT64_C(0), -(int64_t)source, clip_min - destination);
    const int64_t last = MIN3((int64_t)size, (int64_t)source_limit - source, clip_max - destination);
    if (last <= first)
        return 0;
    *source_start = source + first;
    *destination_start = destination + first;
    return last - first;
}

static int sample_resolve_subview(struct opengpu_native_frame_image *image, unsigned x, unsigned y,
    unsigned width, unsigned height, unsigned pixel_bytes)
{
    const uint64_t row = (uint64_t)y * image->row_pitch;
    const uint64_t offset = row + (uint64_t)x * pixel_bytes;
    const uint64_t bytes = (uint64_t)(height - 1) * image->row_pitch + (uint64_t)width * pixel_bytes;
    if (offset < row || offset > image->gem.bytes || bytes > image->gem.bytes - offset ||
        image->gem.offset > UINT64_MAX - offset) {
        errno = EINVAL;
        return -1;
    }
    image->gem.offset += offset;
    image->gem.bytes = bytes;
    return 0;
}

/* The native resolver stores a complete sample. For a packed aspect,
 * merge sample zero into the original destination after validating both
 * clipped subviews. In particular D32FS8 has three padding bytes. */
static int resolve_packed_aspect(struct opengpu_context *ctx, const struct pipe_blit_info *info,
    const struct opengpu_native_frame_attachment *view, unsigned width, unsigned height)
{
    struct pipe_opengpu_resource *src = opengpu_resource(info->src.resource)->gpu;
    struct pipe_opengpu_resource *dst = opengpu_resource(info->dst.resource)->gpu;
    const unsigned bytes = util_format_get_blocksize(info->src.format);
    const unsigned samples = info->src.resource->nr_samples;
    const uint64_t bits = depth_stencil_mask(info->src.format, info->mask & PIPE_MASK_Z, info->mask & PIPE_MASK_S);
    if (view->image.gem.handle == view->resolve.gem.handle || !bits || bytes > sizeof(bits)) {
        errno = EINVAL;
        return -1;
    }
    if (sync_mapped_resource(ctx, src) || sync_mapped_resource(ctx, dst))
        return -1;
    const uint8_t *from = pipe_opengpu_resource_map(src);
    uint8_t *to = pipe_opengpu_resource_map(dst);
    if (!from || !to)
        return -1;
    for (unsigned y = 0; y < height; ++y) {
        const uint8_t *p = from + view->image.gem.offset + (size_t)y * view->image.row_pitch;
        uint8_t *q = to + view->resolve.gem.offset + (size_t)y * view->resolve.row_pitch;
        for (unsigned x = 0; x < width; ++x) {
            uint64_t sample = 0, old = 0;
            memcpy(&sample, p + (size_t)x * samples * bytes, bytes);
            memcpy(&old, q + (size_t)x * bytes, bytes);
            const uint64_t merged = (old & ~bits) | (sample & bits);
            memcpy(q + (size_t)x * bytes, &merged, bytes);
        }
    }
    return sync_mapped_resource(ctx, dst);
}

static int blit_sample_resolve(struct pipe_context *pipe, const struct pipe_blit_info *info)
{
    struct pipe_resource *src = info->src.resource, *dst = info->dst.resource;
    const struct opengpu_native_sample_runtime *runtime = opengpu_screen_sample_runtime(pipe->screen);
    if (!runtime || !src || !dst || src->screen != pipe->screen || dst->screen != pipe->screen ||
        src->target != PIPE_TEXTURE_2D || dst->target != PIPE_TEXTURE_2D ||
        info->src.level || info->dst.level > dst->last_level || info->src.box.z || info->dst.box.z ||
        info->src.box.depth != 1 || info->dst.box.depth != 1 ||
        info->src.box.width < 0 || info->src.box.height < 0 ||
        info->src.box.width != info->dst.box.width || info->src.box.height != info->dst.box.height ||
        (info->filter != PIPE_TEX_FILTER_NEAREST && info->filter != PIPE_TEX_FILTER_LINEAR) ||
        info->num_window_rectangles || info->alpha_blend || info->render_condition_enable || info->dst_sample ||
        info->src.format != src->format || info->dst.format != dst->format || src->format != dst->format)
        goto unsupported;
    if (!info->mask || !info->src.box.width || !info->src.box.height)
        return 0;
    const bool depth = opengpu_native_depth_format(src->format) >= 0;
    const bool stencil_only = src->format == PIPE_FORMAT_S8_UINT;
    const unsigned mask = stencil_only ? PIPE_MASK_S : depth ?
        (util_format_has_stencil(util_format_description(src->format)) ? PIPE_MASK_ZS : PIPE_MASK_Z) : PIPE_MASK_RGBA;
    int format = depth ? opengpu_native_depth_format(src->format) : opengpu_native_color_format(src->format);
    const bool aspect = depth && mask == PIPE_MASK_ZS && (info->mask == PIPE_MASK_Z || info->mask == PIPE_MASK_S);
    if (format < 0 || (!aspect && info->mask != mask) || (depth && info->filter != PIPE_TEX_FILTER_NEAREST))
        goto unsupported;
    /* No 3-, 6- or 12-byte integer color attachment exists. A single
     * column at 1x preserves the native RGB bits, including float NaNs,
     * and uses the original row pitch to step between sample-zero texels. */
    const bool columns = info->sample0_only && !depth && (format == OPENGPU_TEXTURE_FORMAT_RGB8 ||
        format == OPENGPU_TEXTURE_FORMAT_RGB16F || format == OPENGPU_TEXTURE_FORMAT_RGB32F);
    if (info->sample0_only && !depth && !columns) {
        format = opengpu_gallium_sample_zero_format(format);
        if (format < 0)
            goto unsupported;
    }

    unsigned sx, sy, dx, dy;
    const unsigned dst_width = u_minify(dst->width0, info->dst.level);
    const unsigned dst_height = u_minify(dst->height0, info->dst.level);
    const unsigned width = clip_sample_resolve_axis(info->src.box.x, info->dst.box.x, info->src.box.width,
        src->width0, info->scissor_enable ? MAX2(info->scissor.minx, 0) : 0,
        info->scissor_enable ? MIN2((int64_t)info->scissor.maxx, dst_width) : dst_width, &sx, &dx);
    const unsigned height = clip_sample_resolve_axis(info->src.box.y, info->dst.box.y, info->src.box.height,
        src->height0, info->scissor_enable ? MAX2(info->scissor.miny, 0) : 0,
        info->scissor_enable ? MIN2((int64_t)info->scissor.maxy, dst_height) : dst_height, &sy, &dy);
    if (!width || !height)
        return 0;

    const unsigned samples = src->nr_samples;
    const unsigned attachment = stencil_only ? 5 : depth ? 4 : 0;
    struct opengpu_native_sample_frame_request request = {.runtime = runtime, .frame = {
        .caps = &runtime->limits.frame, .width = width, .height = height, .samples = samples,
        .color_mask = depth ? 0 : 1, .scratch_stride = 64,
    }};
    struct opengpu_native_frame_attachment *view = &request.frame.attachments[attachment];
    view->format = format;
    view->channel_mask = depth ? 0 : PIPE_MASK_RGBA;
    const unsigned pixel_bytes = util_format_get_blocksize(src->format);
    if (capture_sample_image(src, 0, 0, depth, samples, &view->image) ||
        capture_sample_image(dst, info->dst.level, 0, depth, 1, &view->resolve) ||
        sample_resolve_subview(&view->image, sx, sy, width, height, pixel_bytes * samples) ||
        sample_resolve_subview(&view->resolve, dx, dy, width, height, pixel_bytes))
        return -1;
    if (aspect)
        return resolve_packed_aspect(octx(pipe), info, view, width, height);
    view->image.store = 0;

    /* Check both full rectangles before submitting any column. Every
     * subsequent view is a subset of the corresponding checked span. */
    const uint64_t source_start = view->image.gem.offset;
    const uint64_t destination_start = view->resolve.gem.offset;
    if (columns) {
        if (view->image.gem.handle == view->resolve.gem.handle)
            goto unsupported;
        request.frame.width = 1;
        request.frame.samples = 1;
        view->image.gem.bytes = (uint64_t)(height - 1) * view->image.row_pitch + pixel_bytes;
        view->resolve.gem.bytes = (uint64_t)(height - 1) * view->resolve.row_pitch + pixel_bytes;
    }
    struct opengpu_native_tile_layout tile;
    if (plan_sample_frame(&request.frame, &tile))
        return -1;
    struct opengpu_context *ctx = octx(pipe);
    for (unsigned x = 0; x < (columns ? width : 1); ++x) {
        view->image.gem.offset = source_start + (uint64_t)x * samples * pixel_bytes;
        view->resolve.gem.offset = destination_start + (uint64_t)x * pixel_bytes;
        identify_sample_frame(ctx, &request.frame);
        struct opengpu_typed_fragment_state state;
        opengpu_native_fragment_state_init(&state, request.frame.context, request.frame.pass,
            request.frame.generation, 0, runtime->limits.engines, tile.sample_mode);
        if (submit_sample_frame(ctx, &request, &tile, 0, NULL, NULL, &state, NULL, NULL, 0, false))
            return -1;
    }
    return 0;

unsupported:
    errno = EOPNOTSUPP;
    return -1;
}
#endif

/* Convert a source pixel-centre coordinate to its lower linear tap and
 * fractional weight. The quotient was already added to `index`; keeping the
 * remainder integral avoids overflow for large signed rectangle endpoints. */
static double blit_linear_weight(uint64_t numerator, uint64_t denominator,
                                 bool reversed, int64_t *index)
{
    uint64_t remainder = numerator % denominator;
    uint64_t fraction;
    if (reversed && remainder)
        remainder = denominator - remainder;
    fraction = 2u * remainder;
    if (fraction < denominator) {
        --*index;
        fraction += denominator;
    } else {
        fraction -= denominator;
    }
    return (double)fraction / (double)(2u * denominator);
}

static int64_t blit_clamp_tap(int64_t value, int64_t lower, int64_t upper)
{
    if (value < lower) return lower;
    if (value >= upper) return upper - 1;
    return value;
}

/* Snapshot single-sample source pixels before writing so aliases and flipped rectangles have
 * well-defined input bytes. CPU writes use the ordinary transfer publication. */
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
/* Keep the packed storage until a pixel actually needs conversion. A
 * disabled channel must retain its original bits, including NaN payloads
 * and adjacent fields in RGB565, RGB5_A1, RGBA4 and RGB10_A2. */
struct typed_blit {
    enum pipe_format src, dst;
    unsigned src_bytes, dst_bytes;
    uint8_t write[16];
};

static bool typed_blit_view(struct pipe_resource *r, enum pipe_format format, unsigned level, int layer)
{
    const struct opengpu_image_layout *image = &opengpu_resource(r)->image;
    if (r->format != format || (opengpu_native_color_format(format) < 0 && opengpu_format(format) < 0))
        return false;
    if (!image->levels)
        return !level && !layer && opengpu_format(format) >= 0 &&
            (r->target == PIPE_TEXTURE_2D || r->target == PIPE_TEXTURE_RECT);
    return (r->target == PIPE_TEXTURE_1D || r->target == PIPE_TEXTURE_2D ||
            opengpu_gallium_layer_attachment_target(r->target)) &&
        level < image->levels && level < ARRAY_SIZE(image->level) &&
        layer >= 0 && (unsigned)layer < image->level[level].planes &&
        image->block_bytes == util_format_get_blocksize(format) && image->block_bytes <= 16 &&
        image->block_width <= 1 && image->block_height <= 1;
}

static bool prepare_typed_blit(const struct pipe_blit_info *info, struct typed_blit *out)
{
    const enum pipe_format src = info->src.format, dst = info->dst.format;
    if (!typed_blit_view(info->src.resource, src, info->src.level, info->src.box.z) ||
        !typed_blit_view(info->dst.resource, dst, info->dst.level, info->dst.box.z) ||
        (info->mask & ~PIPE_MASK_RGBA) ||
        util_format_is_pure_uint(src) != util_format_is_pure_uint(dst) ||
        util_format_is_pure_sint(src) != util_format_is_pure_sint(dst) ||
        (info->filter == PIPE_TEX_FILTER_LINEAR && util_format_is_pure_integer(src)))
        return false;
    const struct util_format_description *desc = util_format_description(dst);
    const struct util_format_pack_description *pack = util_format_pack_description(dst);
    const struct util_format_unpack_description *unpack = util_format_unpack_description(src);
    if (!unpack || !unpack->unpack_rgba || !pack ||
        (util_format_is_pure_uint(dst) ? !pack->pack_rgba_uint :
         util_format_is_pure_sint(dst) ? !pack->pack_rgba_sint : !pack->pack_rgba_float))
        return false;
    *out = (struct typed_blit){.src = src, .dst = dst,
        .src_bytes = util_format_get_blocksize(src), .dst_bytes = util_format_get_blocksize(dst)};
    for (unsigned c = 0; c < 4; ++c) {
        const unsigned index = desc->swizzle[c];
        if (!(info->mask & (1u << c)) || index >= 4)
            continue;
        const struct util_format_channel_description *channel = &desc->channel[index];
        if (channel->shift + channel->size > out->dst_bytes * 8)
            return false;
        for (unsigned bit = channel->shift; bit < channel->shift + channel->size; ++bit)
            out->write[bit / 8] |= 1u << (bit % 8);
    }
    return true;
}

static void store_typed_blit(const struct typed_blit *blit, uint8_t *dst, const uint8_t *src,
    const uint8_t *right, const uint8_t *below, const uint8_t *diagonal, double fx, double fy)
{
    union pipe_color_union packed;
    if (right || blit->src != blit->dst) {
        union pipe_color_union a, b, c, d;
        util_format_unpack_rgba(blit->src, &a, src, 1);
        if (right) {
            util_format_unpack_rgba(blit->src, &b, right, 1);
            util_format_unpack_rgba(blit->src, &c, below, 1);
            util_format_unpack_rgba(blit->src, &d, diagonal, 1);
            for (unsigned i = 0; i < 4; ++i) {
                const double upper = a.f[i] * (1 - fx) + b.f[i] * fx;
                const double lower = c.f[i] * (1 - fx) + d.f[i] * fx;
                a.f[i] = upper * (1 - fy) + lower * fy;
            }
        }
        util_format_pack_rgba(blit->dst, &packed, &a, 1);
        src = (const uint8_t *)&packed;
    }
    for (unsigned i = 0; i < blit->dst_bytes; ++i)
        dst[i] = (dst[i] & ~blit->write[i]) | (src[i] & blit->write[i]);
}
#endif

static int blit_image(struct pipe_context *pipe, const struct pipe_blit_info *info)
{
    struct pipe_resource *src, *dst;
    struct pipe_transfer *src_xfer = NULL, *dst_xfer = NULL;
    struct pipe_box src_box, dst_box;
    int64_t sx, sy, src_width, src_height, dst_width, dst_height;
    int64_t sx0, sy0, sx1, sy1, snapshot_width, snapshot_height;
    int64_t dx0, dy0, dx1, dy1;
    uint8_t *src_map, *dst_map, *snapshot;
    bool depth_stencil, src_bgra, dst_bgra, src_alpha, dst_alpha;
    size_t bytes;

    if (!info || !(src = info->src.resource) || !(dst = info->dst.resource) ||
        src->screen != pipe->screen || dst->screen != pipe->screen ||
        src->nr_samples > 1 || src->nr_storage_samples > 1 ||
        dst->nr_samples > 1 || dst->nr_storage_samples > 1 ||
        info->src.level > src->last_level || info->dst.level > dst->last_level ||
        info->src.box.depth != 1 || info->dst.box.depth != 1 ||
        info->dst.box.width < 0 || info->dst.box.height < 0 ||
        (info->filter != PIPE_TEX_FILTER_NEAREST && info->filter != PIPE_TEX_FILTER_LINEAR) ||
        info->num_window_rectangles || info->alpha_blend ||
        info->render_condition_enable || info->dst_sample) {
        errno = EOPNOTSUPP;
        return -1;
    }
    const bool same_format = src->format == info->src.format && dst->format == info->dst.format &&
        info->src.format == info->dst.format;
    const bool native_only_depth = same_format &&
        (src->format == PIPE_FORMAT_Z16_UNORM || opengpu_fp32_depth_format(src->format));
    const bool mip_depth = native_only_depth || (same_format && src->format == PIPE_FORMAT_Z24X8_UNORM);
    const bool mip_color = same_format && opengpu_format(src->format) >= 0 &&
        src->target == PIPE_TEXTURE_2D && dst->target == PIPE_TEXTURE_2D;
    bool typed = false;
    unsigned src_bytes = 4, dst_bytes = 4;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    struct typed_blit conversion;
    if ((opengpu_resource(src)->image.levels || opengpu_resource(dst)->image.levels) &&
        (!mip_color || info->src.box.z || info->dst.box.z) &&
        prepare_typed_blit(info, &conversion)) {
        typed = true;
        src_bytes = conversion.src_bytes;
        dst_bytes = conversion.dst_bytes;
    }
#endif
    if (!typed && (info->src.box.z || info->dst.box.z ||
        (src->target != PIPE_TEXTURE_2D && src->target != PIPE_TEXTURE_RECT &&
         !(mip_depth && src->target == PIPE_TEXTURE_1D)) ||
        (dst->target != PIPE_TEXTURE_2D && dst->target != PIPE_TEXTURE_RECT &&
         !(mip_depth && dst->target == PIPE_TEXTURE_1D)) ||
        (!mip_depth && !mip_color && (info->src.level || info->dst.level)))) {
        errno = EOPNOTSUPP;
        return -1;
    }
    depth_stencil = native_only_depth || blit_depth_format(info->src.format);
    if (native_only_depth) {
        const unsigned aspects = util_format_has_stencil(util_format_description(src->format)) ?
            PIPE_MASK_ZS : PIPE_MASK_Z;
        if (info->filter != PIPE_TEX_FILTER_NEAREST || (info->mask & ~aspects)) {
            errno = EOPNOTSUPP;
            return -1;
        }
    } else if (depth_stencil) {
        if (info->filter != PIPE_TEX_FILTER_NEAREST ||
            !blit_depth_format(src->format) || !blit_depth_format(dst->format) ||
            !blit_depth_format(info->dst.format) || (info->mask & ~PIPE_MASK_ZS) ||
            ((info->mask & PIPE_MASK_S) &&
             (src->format != PIPE_FORMAT_Z24_UNORM_S8_UINT ||
              dst->format != PIPE_FORMAT_Z24_UNORM_S8_UINT ||
              info->src.format != PIPE_FORMAT_Z24_UNORM_S8_UINT ||
              info->dst.format != PIPE_FORMAT_Z24_UNORM_S8_UINT))) {
            errno = EOPNOTSUPP;
            return -1;
        }
    } else if (!typed && (opengpu_format(src->format) < 0 || opengpu_format(dst->format) < 0 ||
               opengpu_format(info->src.format) < 0 || opengpu_format(info->dst.format) < 0 ||
               (info->mask & ~PIPE_MASK_RGBA))) {
        errno = EOPNOTSUPP;
        return -1;
    }
    src_width = info->src.box.width < 0 ? -(int64_t)info->src.box.width : info->src.box.width;
    src_height = info->src.box.height < 0 ? -(int64_t)info->src.box.height : info->src.box.height;
    dst_width = info->dst.box.width;
    dst_height = info->dst.box.height;
    if (!src_width || !src_height || !dst_width || !dst_height ||
        !info->mask)
        return 0;
    /* The GPU owns all pixel bytes in this pass. CPU work is limited to
     * immutable coordinate metadata. Select the old path only before GPU
     * admission; an accepted-job fault/timeout must never replay on the CPU. */
    struct pipe_opengpu_screen *gpu_screen=opengpu_screen_gpu(pipe->screen);
    struct pipe_opengpu_resource *gpu_src=opengpu_resource(src)->gpu;
    struct pipe_opengpu_resource *gpu_dst=opengpu_resource(dst)->gpu;
    const bool gpu_depth = blit_depth_format(info->src.format) && same_format &&
        !info->src.level && !info->dst.level &&
        src->target != PIPE_TEXTURE_1D && dst->target != PIPE_TEXTURE_1D;
    /* The flat blit descriptor has no level offset. Even level zero
     * must use the pitch of its own view in a mip chain. */
    if (!typed && (!depth_stencil || gpu_depth) &&
        !opengpu_resource(src)->image.levels && !opengpu_resource(dst)->image.levels &&
        pipe_opengpu_screen_framebuffer_blit(gpu_screen)) {
        uint32_t depth_format=info->src.format==PIPE_FORMAT_Z24_UNORM_S8_UINT ?
            OPENGPU_FRAMEBUFFER_BLIT_D24S8 : OPENGPU_FRAMEBUFFER_BLIT_D24X8;
        struct opengpu_framebuffer_blit descriptor={
            .version=OPENGPU_FRAMEBUFFER_BLIT_VERSION_3,.bytes=sizeof(descriptor),
            .flags=(info->scissor_enable ? OPENGPU_FRAMEBUFFER_BLIT_SCISSOR : 0) |
                (info->filter==PIPE_TEX_FILTER_LINEAR ? OPENGPU_FRAMEBUFFER_BLIT_LINEAR : 0),
            .mask=info->mask,.source_format=depth_stencil ? depth_format : (uint32_t)opengpu_format(info->src.format),
            .destination_format=depth_stencil ? depth_format : (uint32_t)opengpu_format(info->dst.format),
            .source_width=src->width0,.source_height=src->height0,
            .source_pitch=pipe_opengpu_resource_pitch(gpu_src),
            .destination_width=dst->width0,.destination_height=dst->height0,
            .destination_pitch=pipe_opengpu_resource_pitch(gpu_dst),
            .source_x=info->src.box.x,.source_y=info->src.box.y,
            .source_w=info->src.box.width,.source_h=info->src.box.height,
            .destination_x=info->dst.box.x,.destination_y=info->dst.box.y,
            .destination_w=info->dst.box.width,.destination_h=info->dst.box.height,
            .scissor_x0=info->scissor.minx,.scissor_y0=info->scissor.miny,
            .scissor_x1=info->scissor.maxx,.scissor_y1=info->scissor.maxy,
        };
        int gpu_result=pipe_opengpu_try_framebuffer_blit(gpu_screen,gpu_dst,gpu_src,&descriptor,
                                                       octx(pipe)->fence_timeout_ms);
        if(gpu_result<=0)return gpu_result;
    }
    sx = (int64_t)info->src.box.x + (info->src.box.width < 0 ? -src_width : 0);
    sy = (int64_t)info->src.box.y + (info->src.box.height < 0 ? -src_height : 0);
    sx0 = sx < 0 ? 0 : sx; sy0 = sy < 0 ? 0 : sy;
    sx1 = sx + src_width; sy1 = sy + src_height;
    sx1 = MIN2(sx1, u_minify(src->width0, info->src.level));
    sy1 = MIN2(sy1, u_minify(src->height0, info->src.level));
    dx0 = info->dst.box.x; dy0 = info->dst.box.y;
    dx1 = dx0 + dst_width; dy1 = dy0 + dst_height;
    if (dx0 < 0) dx0 = 0;
    if (dy0 < 0) dy0 = 0;
    dx1 = MIN2(dx1, u_minify(dst->width0, info->dst.level));
    dy1 = MIN2(dy1, u_minify(dst->height0, info->dst.level));
    if (info->scissor_enable) {
        if (dx0 < info->scissor.minx) dx0 = info->scissor.minx;
        if (dy0 < info->scissor.miny) dy0 = info->scissor.miny;
        if (dx1 > info->scissor.maxx) dx1 = info->scissor.maxx;
        if (dy1 > info->scissor.maxy) dy1 = info->scissor.maxy;
    }
    if (sx0 >= sx1 || sy0 >= sy1 || dx0 >= dx1 || dy0 >= dy1)
        return 0;
    snapshot_width = sx1-sx0; snapshot_height = sy1-sy0;
    const unsigned pixel_bytes = depth_stencil ? util_format_get_blocksize(src->format) : src_bytes;
    if (depth_stencil)
        dst_bytes = pixel_bytes;
    const uint64_t copy_mask = depth_stencil ?
        depth_stencil_mask(src->format, info->mask & PIPE_MASK_Z, info->mask & PIPE_MASK_S) : 0;
    if (sx0 > INT_MAX || sy0 > INT_MAX || dx0 > INT_MAX || dy0 > INT_MAX ||
        snapshot_width > INT_MAX || snapshot_height > INT_MAX ||
        (uint64_t)snapshot_width > SIZE_MAX / pixel_bytes ||
        (uint64_t)snapshot_height > SIZE_MAX / ((size_t)snapshot_width * pixel_bytes)) {
        errno = EINVAL;
        return -1;
    }
    bytes = (size_t)snapshot_width * (size_t)snapshot_height * pixel_bytes;
    snapshot = malloc(bytes);
    if (!snapshot)
        return -1;
    src_box = (struct pipe_box){.x=(int)sx0, .y=(int)sy0, .z=info->src.box.z,
                                .width=(int)snapshot_width, .height=(int)snapshot_height, .depth=1};
    dst_box = (struct pipe_box){.x=(int)dx0, .y=(int)dy0, .z=info->dst.box.z,
                                .width=(int)(dx1-dx0), .height=(int)(dy1-dy0), .depth=1};
    src_map = pipe->texture_map(pipe,src,info->src.level,PIPE_MAP_READ,&src_box,&src_xfer);
    if (!src_map) {
        free(snapshot);
        return -1;
    }
    src_bgra = info->src.format == PIPE_FORMAT_B8G8R8A8_UNORM ||
               info->src.format == PIPE_FORMAT_B8G8R8X8_UNORM;
    src_alpha = info->src.format == PIPE_FORMAT_R8G8B8A8_UNORM ||
                info->src.format == PIPE_FORMAT_B8G8R8A8_UNORM;
    for (size_t y=0;y<(size_t)snapshot_height;y++) for (size_t x=0;x<(size_t)snapshot_width;x++) {
        const uint8_t *p = src_map + y*src_xfer->stride + x*pixel_bytes;
        uint8_t *q = snapshot + (y*(size_t)snapshot_width+x)*pixel_bytes;
        if (depth_stencil || typed) {
            memcpy(q, p, pixel_bytes);
        } else {
            q[0]=p[src_bgra ? 2 : 0]; q[1]=p[1]; q[2]=p[src_bgra ? 0 : 2];
            q[3]=src_alpha ? p[3] : 255;
        }
    }
    pipe->texture_unmap(pipe,src_xfer);
    dst_map = pipe->texture_map(pipe,dst,info->dst.level,PIPE_MAP_READ|PIPE_MAP_WRITE,&dst_box,&dst_xfer);
    if (!dst_map) {
        free(snapshot);
        return -1;
    }
    dst_bgra = info->dst.format == PIPE_FORMAT_B8G8R8A8_UNORM ||
               info->dst.format == PIPE_FORMAT_B8G8R8X8_UNORM;
    dst_alpha = info->dst.format == PIPE_FORMAT_R8G8B8A8_UNORM ||
                info->dst.format == PIPE_FORMAT_B8G8R8A8_UNORM;
    for (size_t y=0;y<(size_t)(dy1-dy0);y++) for (size_t x=0;x<(size_t)(dx1-dx0);x++) {
        /* Sample at destination pixel centres in the original rectangle;
         * clipping must not change the source-to-destination mapping. */
        uint64_t ox = (uint64_t)(dx0-info->dst.box.x) + x;
        uint64_t oy = (uint64_t)(dy0-info->dst.box.y) + y;
        uint64_t nx = (2u*ox+1u)*(uint64_t)src_width, dx = 2u*(uint64_t)dst_width;
        uint64_t ny = (2u*oy+1u)*(uint64_t)src_height, dy = 2u*(uint64_t)dst_height;
        int64_t ix = (int64_t)(nx/dx), iy = (int64_t)(ny/dy);
        if (info->src.box.width < 0) ix = src_width-ix-(nx%dx != 0);
        if (info->src.box.height < 0) iy = src_height-iy-(ny%dy != 0);
        ix += sx; iy += sy;
        if (ix < sx0 || ix >= sx1 || iy < sy0 || iy >= sy1)
            continue;
        uint8_t *p = dst_map + y*dst_xfer->stride + x*dst_bytes;
        const uint8_t *q = snapshot + ((size_t)(iy-sy0)*(size_t)snapshot_width +
                                        (size_t)(ix-sx0))*pixel_bytes;
        if (depth_stencil) {
            uint64_t old_word = 0, new_word = 0;
            memcpy(&old_word, p, pixel_bytes);
            memcpy(&new_word, q, pixel_bytes);
            new_word = (old_word & ~copy_mask) | (new_word & copy_mask);
            memcpy(p, &new_word, pixel_bytes);
        } else if (info->filter == PIPE_TEX_FILTER_LINEAR) {
            int64_t tx=ix, ty=iy, x0, x1, y0, y1;
            double fx=blit_linear_weight(nx,dx,info->src.box.width < 0,&tx);
            double fy=blit_linear_weight(ny,dy,info->src.box.height < 0,&ty);
            const uint8_t *a, *b, *c, *d;
            uint8_t value[4];
            x0=blit_clamp_tap(tx,sx0,sx1); x1=blit_clamp_tap(tx+1,sx0,sx1);
            y0=blit_clamp_tap(ty,sy0,sy1); y1=blit_clamp_tap(ty+1,sy0,sy1);
            a=snapshot+((size_t)(y0-sy0)*(size_t)snapshot_width+(size_t)(x0-sx0))*pixel_bytes;
            b=snapshot+((size_t)(y0-sy0)*(size_t)snapshot_width+(size_t)(x1-sx0))*pixel_bytes;
            c=snapshot+((size_t)(y1-sy0)*(size_t)snapshot_width+(size_t)(x0-sx0))*pixel_bytes;
            d=snapshot+((size_t)(y1-sy0)*(size_t)snapshot_width+(size_t)(x1-sx0))*pixel_bytes;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
            if (typed) {
                store_typed_blit(&conversion, p, a, b, c, d, fx, fy);
                continue;
            }
#endif
            for (unsigned channel=0;channel<4;channel++) {
                double upper=a[channel]+(b[channel]-a[channel])*fx;
                double lower=c[channel]+(d[channel]-c[channel])*fx;
                value[channel]=(uint8_t)(upper+(lower-upper)*fy+0.5);
            }
            if (info->mask & PIPE_MASK_R) p[dst_bgra ? 2 : 0]=value[0];
            if (info->mask & PIPE_MASK_G) p[1]=value[1];
            if (info->mask & PIPE_MASK_B) p[dst_bgra ? 0 : 2]=value[2];
            if ((info->mask & PIPE_MASK_A) && dst_alpha) p[3]=value[3];
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        } else if (typed) {
            store_typed_blit(&conversion, p, q, NULL, NULL, NULL, 0, 0);
#endif
        } else {
            if (info->mask & PIPE_MASK_R) p[dst_bgra ? 2 : 0]=q[0];
            if (info->mask & PIPE_MASK_G) p[1]=q[1];
            if (info->mask & PIPE_MASK_B) p[dst_bgra ? 0 : 2]=q[2];
            if ((info->mask & PIPE_MASK_A) && dst_alpha) p[3]=q[3];
        }
    }
    free(snapshot);
    pipe->texture_unmap(pipe,dst_xfer);
    return 0;
}

static void blit(struct pipe_context *pipe, const struct pipe_blit_info *info)
{
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    struct pipe_blit_info unconditional;
    if (info && info->render_condition_enable &&
        pipe->screen->get_param(pipe->screen, PIPE_CAP_CONDITIONAL_RENDER)) {
        if (conditional_render_discards(octx(pipe)))
            return;
        unconditional = *info;
        unconditional.render_condition_enable = false;
        info = &unconditional;
    }
#endif
    if (wait_joint_draw(octx(pipe))) {
        gpu_failed("pending joint draw before blit");
        return;
    }
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (info && info->src.resource && info->dst.resource &&
        info->src.resource->nr_samples > 1 && info->dst.resource->nr_samples <= 1 &&
        opengpu_screen_sample_runtime(pipe->screen)) {
        if (blit_sample_resolve(pipe, info))
            gpu_failed("native multisample resolve failed");
        return;
    }
#endif
    if (blit_image(pipe,info))
        gpu_failed("unsupported or invalid image blit");
}

/* A raw image copy preserves every block and every sample. Renderable
 * multisample images interleave samples per pixel, while sample-only
 * textures store one plane per sample inside each array layer. */
struct image_copy_view {
    uint8_t *map;
    size_t row, layer, pixel, sample;
    unsigned bytes, samples;
};

static bool image_copy_view(struct opengpu_resource *res, unsigned mip,
    unsigned x, unsigned y, unsigned z, unsigned columns, unsigned rows, unsigned layers,
    struct image_copy_view *out)
{
    const struct opengpu_image_layout *image = &res->image;
    if (!res->gpu || mip >= image->levels || mip >= ARRAY_SIZE(image->level) ||
        !image->bytes || image->bytes > pipe_opengpu_resource_size(res->gpu))
        return false;
    const struct opengpu_image_level *level = &image->level[mip];
    const unsigned bw = MAX2(image->block_width, 1u), bh = MAX2(image->block_height, 1u);
    const unsigned samples = MAX2(res->base.nr_samples, 1u);
    const bool interleaved = res->joint_color || res->joint_depth;
    const unsigned packed = interleaved ? samples : 1;
    const unsigned planes = samples / packed;
    const unsigned bytes = image->block_bytes / packed;
    if ((samples != 1 && samples != 2 && samples != 4) ||
        samples != MAX2(res->base.nr_storage_samples, 1u) ||
        (samples > 1 && (bw != 1 || bh != 1)) ||
        !bytes || bytes > 16 || bytes * packed != image->block_bytes ||
        x % bw || y % bh || x >= level->width || y >= level->height ||
        z >= level->planes || layers > level->planes - z ||
        columns > opengpu_gallium_block_count(level->width - x, bw) ||
        rows > opengpu_gallium_block_count(level->height - y, bh) ||
        ((uint64_t)x / bw + columns) * image->block_bytes > level->row_pitch ||
        ((uint64_t)y / bh + rows) * level->row_pitch > level->plane_pitch / planes ||
        level->plane_pitch % planes || level->offset > image->bytes ||
        (uint64_t)level->planes * level->plane_pitch > image->bytes - level->offset)
        return false;
    uint8_t *map = pipe_opengpu_resource_map(res->gpu);
    if (!map)
        return false;
    *out = (struct image_copy_view){
        .map = map + opengpu_gallium_image_plane_offset(level, z) +
            (size_t)(y / bh) * level->row_pitch + (size_t)(x / bw) * image->block_bytes,
        .row = level->row_pitch, .layer = level->plane_pitch, .pixel = image->block_bytes,
        .sample = interleaved ? bytes : level->plane_pitch / planes,
        .bytes = bytes, .samples = samples,
    };
    return true;
}

static int copy_image_region(struct opengpu_context *ctx, struct opengpu_resource *dst,
    unsigned dst_level, unsigned dstx, unsigned dsty, unsigned dstz,
    struct opengpu_resource *src, unsigned src_level, const struct pipe_box *box)
{
    struct image_copy_view from, to;
    if (!box || box->width <= 0 || box->height <= 0 || box->depth <= 0 ||
        box->x < 0 || box->y < 0 || box->z < 0 ||
        src->base.screen != ctx->base.screen || dst->base.screen != ctx->base.screen ||
        src_level >= src->image.levels || src_level >= ARRAY_SIZE(src->image.level) ||
        dst_level >= dst->image.levels || dst_level >= ARRAY_SIZE(dst->image.level) ||
        dstx > INT_MAX || dsty > INT_MAX || dstz > INT_MAX)
        goto invalid;
    const unsigned bw = MAX2(src->image.block_width, 1u), bh = MAX2(src->image.block_height, 1u);
    const unsigned columns = opengpu_gallium_block_count(box->width, bw);
    const unsigned rows = opengpu_gallium_block_count(box->height, bh);
    const bool same_blocks = bw == MAX2(dst->image.block_width, 1u) && bh == MAX2(dst->image.block_height, 1u);
    const struct pipe_box target = {.x = dstx, .y = dsty, .z = dstz,
        .width = box->width, .height = box->height, .depth = box->depth};
    uint64_t offset, end;
    if (!opengpu_gallium_image_region(&src->image, &src->image.level[src_level], box, &offset, &end) ||
        (same_blocks && !opengpu_gallium_image_region(&dst->image, &dst->image.level[dst_level],
                                                     &target, &offset, &end)) ||
        !image_copy_view(src, src_level, box->x, box->y, box->z, columns, rows, box->depth, &from) ||
        !image_copy_view(dst, dst_level, dstx, dsty, dstz, columns, rows, box->depth, &to) ||
        from.samples != to.samples || from.bytes != to.bytes ||
        (pipe_opengpu_resource_size(dst->gpu) & 63u))
        goto invalid;

    /* Both validated layouts contain the full region. Stage all layers
     * before writing, including aliases of the same allocation. */
    const size_t row_bytes = (size_t)columns * from.samples * from.bytes;
    uint8_t *snapshot = malloc(row_bytes * rows * box->depth);
    if (!snapshot)
        return -1;
    for (unsigned pass = 0; pass < 2; ++pass) {
        const struct image_copy_view *v = pass ? &to : &from;
        uint8_t *cursor = snapshot;
        for (int z = 0; z < box->depth; ++z)
            for (unsigned y = 0; y < rows; ++y) {
                uint8_t *row = v->map + z * v->layer + y * v->row;
                if (v->samples == 1 || v->sample == v->bytes) {
                    if (pass) memcpy(row, cursor, row_bytes);
                    else memcpy(cursor, row, row_bytes);
                    cursor += row_bytes;
                    continue;
                }
                for (unsigned x = 0; x < columns; ++x)
                    for (unsigned s = 0; s < v->samples; ++s) {
                        uint8_t *sample = row + x * v->pixel + s * v->sample;
                        if (pass) memcpy(sample, cursor, v->bytes);
                        else memcpy(cursor, sample, v->bytes);
                        cursor += v->bytes;
                    }
            }
    }
    free(snapshot);
    return sync_mapped_resource(ctx, dst->gpu);

invalid:
    errno = EINVAL;
    return -1;
}

static void resource_copy_region(struct pipe_context *pipe,
    struct pipe_resource *dst,unsigned dst_level,unsigned dstx,unsigned dsty,unsigned dstz,
    struct pipe_resource *src,unsigned src_level,const struct pipe_box *box)
{
    if (wait_joint_draw(octx(pipe))) {
        gpu_failed("pending joint draw before resource copy");
        return;
    }
    if (src && dst && ((opengpu_resource(src)->image.levels && opengpu_resource(dst)->image.levels) ||
                       src->nr_samples > 1 || dst->nr_samples > 1)) {
        if (copy_image_region(octx(pipe), opengpu_resource(dst), dst_level, dstx, dsty, dstz,
                              opengpu_resource(src), src_level, box))
            gpu_failed("invalid image region or copy publication failure");
        return;
    }
    /* Copy-region transfers storage bytes without format conversion. In
     * particular RGBX X and D24X8 padding must copy too, unlike a semantic
     * color/depth blit. The existing byte-view shader can copy each raw word
     * through its RGBA8 interpretation without changing any of those bits.
     * Mip storage is a buffer with per-level pitches, even for level zero.
     * Use Mesa's mapped region copy below when migrating those uploads. */
    if (src && dst && box && src->screen==pipe->screen && dst->screen==pipe->screen &&
        !opengpu_resource(src)->image.levels && !opengpu_resource(dst)->image.levels &&
        src->format==dst->format && (opengpu_format(src->format)>=0 || blit_depth_format(src->format)) &&
        (src->target==PIPE_TEXTURE_2D || src->target==PIPE_TEXTURE_RECT) &&
        (dst->target==PIPE_TEXTURE_2D || dst->target==PIPE_TEXTURE_RECT) &&
        !src_level && !dst_level && !dstz && !box->z && box->depth==1 &&
        box->x>=0 && box->y>=0 && box->width>0 && box->height>0 &&
        src->nr_samples<=1 && src->nr_storage_samples<=1 && dst->nr_samples<=1 && dst->nr_storage_samples<=1 &&
        (uint64_t)box->x+(unsigned)box->width<=src->width0 &&
        (uint64_t)box->y+(unsigned)box->height<=src->height0 &&
        (uint64_t)dstx+(unsigned)box->width<=dst->width0 &&
        (uint64_t)dsty+(unsigned)box->height<=dst->height0) {
        struct pipe_opengpu_screen *screen=opengpu_screen_gpu(pipe->screen);
        if (pipe_opengpu_screen_framebuffer_blit(screen)) {
            struct pipe_opengpu_resource *source=opengpu_resource(src)->gpu,*destination=opengpu_resource(dst)->gpu;
            const struct opengpu_framebuffer_blit d={
                .version=OPENGPU_FRAMEBUFFER_BLIT_VERSION_2,.bytes=sizeof(d),.mask=PIPE_MASK_RGBA,
                .source_format=OPENGPU_FORMAT_RGBA8,.destination_format=OPENGPU_FORMAT_RGBA8,
                .source_width=src->width0,.source_height=src->height0,.source_pitch=pipe_opengpu_resource_pitch(source),
                .destination_width=dst->width0,.destination_height=dst->height0,
                .destination_pitch=pipe_opengpu_resource_pitch(destination),
                .source_x=box->x,.source_y=box->y,.source_w=box->width,.source_h=box->height,
                .destination_x=(int32_t)dstx,.destination_y=(int32_t)dsty,
                .destination_w=box->width,.destination_h=box->height};
            const int result=pipe_opengpu_try_framebuffer_blit(screen,destination,source,&d,octx(pipe)->fence_timeout_ms);
            if(result<=0) {
                if(result)gpu_failed("GPU image region copy failed");
                return;
            }
        }
    }
    util_resource_copy_region(pipe,dst,dst_level,dstx,dsty,dstz,src,src_level,box);
}

/* Mesa sets these on every draw. Viewport coordinates and the scissor are
 * already expressed in target pixels, including the window's FlipY. */
static void set_viewport_states(struct pipe_context *pipe, unsigned start,
                                unsigned num, const struct pipe_viewport_state *state)
{
    struct opengpu_context *ctx = octx(pipe);

    if (start == 0 && num && state) {
        ctx->depth_range_supported = state[0].scale[2] == 0.5f &&
                                     state[0].translate[2] == 0.5f;
        ctx->viewport_y_positive = state[0].scale[1] > 0.0f;
        ctx->viewport = state[0];
        ctx->viewport_set = true;
    }
}

static void set_scissor_states(struct pipe_context *pipe, unsigned start,
                               unsigned num, const struct pipe_scissor_state *state)
{
    struct opengpu_context *ctx = octx(pipe);

    if (start == 0 && num >= 1 && state) {
        ctx->scissor = state[0];
        ctx->scissor_set = 1;
    }
}

static void set_blend_color(struct pipe_context *pipe,
                            const struct pipe_blend_color *color)
{
    struct opengpu_context *ctx = octx(pipe);

    if (color)
        ctx->blend_color = *color;
    else
        memset(&ctx->blend_color, 0, sizeof(ctx->blend_color));
}

static void set_stencil_ref(struct pipe_context *pipe,
                            const struct pipe_stencil_ref ref)
{
    struct opengpu_context *ctx = octx(pipe);
    ctx->stencil_ref = ref;
}

static void set_sample_mask(struct pipe_context *pipe, unsigned mask)
{
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    octx(pipe)->joint_sample_mask = mask;
#else
    (void)pipe;
    (void)mask;
#endif
}

static void set_native_min_samples(struct pipe_context *pipe, unsigned min_samples)
{
    octx(pipe)->native_min_samples = min_samples;
}

static void get_native_sample_position(struct pipe_context *pipe, unsigned count, unsigned sample, float *position)
{
    (void)pipe;
    position[0] = position[1] = 0.5f;
    if (sample >= count || (count != 2 && count != 4))
        return;
    /* Match the rasterizer's sample-plane order. The two-sample pattern is
     * diagonal and the four-sample pattern visits X before Y. */
    position[0] = (sample & 1u) ? 0.75f : 0.25f;
    position[1] = (sample & (count >> 1)) ? 0.75f : 0.25f;
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static int visibility_query_control(struct opengpu_context *ctx, struct pipe_query *query, uint32_t operation)
{
    struct drm_opengpu_visibility_query request = {
        .version = OPENGPU_VISIBILITY_QUERY_VERSION,
        .operation = operation,
        .context_id = pipe_opengpu_context_id(ctx->gpu),
        .query_id = query->id,
        .target = operation == OPENGPU_VISIBILITY_QUERY_CREATE ? query->target : 0,
    };
    const int fd = pipe_opengpu_screen_fd(opengpu_screen_gpu(ctx->base.screen));
    if (opengpu_visibility_query_control(fd, &request))
        return -1;
    if (operation == OPENGPU_VISIBILITY_QUERY_CREATE) {
        query->id = request.query_id;
    } else if (operation == OPENGPU_VISIBILITY_QUERY_RESULT) {
        if (!request.available) {
            errno = EIO;
            return -1;
        }
        if (query->target == OPENGPU_VISIBILITY_QUERY_SAMPLES_PASSED)
            query->value += MIN2(request.result, UINT64_MAX - query->value);
        else
            query->value |= request.result != 0;
    }
    return 0;
}

/* Pause the hardware scope for internal rendering while keeping the logical
 * query active. Completed segments accumulate across the pause. */
static void finish_visibility_segment(struct opengpu_context *ctx, struct pipe_query *query)
{
    if (!query->recording)
        return;
    query->recording = false;
    if (visibility_query_control(ctx, query, OPENGPU_VISIBILITY_QUERY_END) ||
        (!query->failed && visibility_query_control(ctx, query, OPENGPU_VISIBILITY_QUERY_RESULT)))
        query->failed = true;
}

static struct pipe_query **active_query_slot(struct opengpu_context *ctx, const struct pipe_query *query)
{
    return query->type == PIPE_QUERY_PRIMITIVES_EMITTED ? &ctx->active_feedback_query :
                                                        &ctx->active_visibility_query;
}

/* Visibility IDs are context-local. Feedback queries have no kernel ID at
 * all, so check the creating context even for cached results and paused scopes. */
static bool query_owned_by(struct pipe_context *pipe, const struct pipe_query *query)
{
    if (query && query->owner == pipe)
        return true;
    errno = EINVAL;
    return false;
}

static bool begin_query(struct pipe_context *pipe, struct pipe_query *query)
{
    if (!query_owned_by(pipe, query))
        return false;
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_query **active = active_query_slot(ctx, query);

    if (*active || wait_joint_draw(ctx))
        return false;
    if (query->type != PIPE_QUERY_PRIMITIVES_EMITTED && !ctx->queries_paused &&
        visibility_query_control(ctx, query, OPENGPU_VISIBILITY_QUERY_BEGIN))
        return false;
    query->value = 0;
    query->ready = query->failed = false;
    query->recording = !ctx->queries_paused;
    *active = query;
    return true;
}

static bool end_query(struct pipe_context *pipe, struct pipe_query *query)
{
    if (!query_owned_by(pipe, query))
        return false;
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_query **active = active_query_slot(ctx, query);

    if (*active != query)
        return false;
    if (query->type != PIPE_QUERY_PRIMITIVES_EMITTED)
        finish_visibility_segment(ctx, query);
    query->recording = false;
    *active = NULL;
    query->ready = !query->failed;
    return query->ready;
}

static bool get_query_result(struct pipe_context *pipe, struct pipe_query *query, bool wait,
                             union pipe_query_result *result)
{
    (void)wait; /* Results are published only after the device has retired the work. */
    if (!query_owned_by(pipe, query) || !query->ready || !result)
        return false;
    if (query->type == PIPE_QUERY_OCCLUSION_COUNTER || query->type == PIPE_QUERY_PRIMITIVES_EMITTED)
        result->u64 = query->value;
    else
        result->b = query->value != 0;
    return true;
}

static void render_condition(struct pipe_context *pipe, struct pipe_query *query,
                             bool condition, enum pipe_render_cond_flag mode)
{
    struct opengpu_context *ctx = octx(pipe);

    /* The query has retired at END. All modes use its whole-frame result. */
    (void)mode;
    if (query && !query_owned_by(pipe, query))
        return;
    ctx->discard_conditional_rendering = query && query->ready && (query->value != 0) == condition;
}

static void destroy_query(struct pipe_context *pipe, struct pipe_query *query)
{
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_query **link = &ctx->queries;

    while (*link && *link != query)
        link = &(*link)->next;
    if (!*link) {
        errno = EINVAL;
        return;
    }
    struct pipe_query **active = active_query_slot(ctx, query);
    if (query->type != PIPE_QUERY_PRIMITIVES_EMITTED &&
        visibility_query_control(ctx, query, OPENGPU_VISIBILITY_QUERY_DESTROY))
        gpu_failed("visibility query destruction");
    if (*active == query)
        *active = NULL;
    *link = query->next;
    FREE(query);
}
#endif

static struct pipe_query *create_query(struct pipe_context *pipe,
                                       unsigned query_type, unsigned index)
{
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    struct opengpu_context *ctx = octx(pipe);
    uint32_t target = 0;
    const bool feedback = query_type == PIPE_QUERY_PRIMITIVES_EMITTED;

    if (index || !(feedback ? opengpu_screen_joint_feedback(pipe->screen) :
                              pipe->screen->get_param(pipe->screen, PIPE_CAP_OCCLUSION_QUERY)))
        return NULL;
    switch (query_type) {
    case PIPE_QUERY_PRIMITIVES_EMITTED:
        break;
    case PIPE_QUERY_OCCLUSION_COUNTER:
        target = OPENGPU_VISIBILITY_QUERY_SAMPLES_PASSED;
        break;
    case PIPE_QUERY_OCCLUSION_PREDICATE:
        target = OPENGPU_VISIBILITY_QUERY_PREDICATE;
        break;
    case PIPE_QUERY_OCCLUSION_PREDICATE_CONSERVATIVE:
        target = OPENGPU_VISIBILITY_QUERY_CONSERVATIVE_PREDICATE;
        break;
    default:
        return NULL;
    }
    struct pipe_query *query = CALLOC_STRUCT(pipe_query);
    if (!query)
        return NULL;
    query->owner = pipe;
    query->type = query_type;
    query->target = target;
    if (!feedback && visibility_query_control(ctx, query, OPENGPU_VISIBILITY_QUERY_CREATE)) {
        FREE(query);
        return NULL;
    }
    query->next = ctx->queries;
    ctx->queries = query;
    return query;
#else
    (void)pipe;
    (void)query_type;
    (void)index;
    return NULL;
#endif
}

static void set_active_query_state(struct pipe_context *pipe, bool enable)
{
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_query *query = ctx->active_visibility_query;

    if (ctx->queries_paused == !enable)
        return;
    ctx->queries_paused = !enable;
    if (enable && (query || ctx->active_feedback_query) && wait_joint_draw(ctx))
        fail_active_queries(ctx);
    if (ctx->active_feedback_query)
        ctx->active_feedback_query->recording = enable && !ctx->active_feedback_query->failed;
    if (!query)
        return;
    if (!enable) {
        finish_visibility_segment(ctx, query);
    } else if (!query->failed) {
        query->recording = !visibility_query_control(ctx, query, OPENGPU_VISIBILITY_QUERY_BEGIN);
        query->failed = !query->recording;
    }
#else
    (void)pipe;
    (void)enable;
#endif
}

static void set_clip_state(struct pipe_context *pipe,
                           const struct pipe_clip_state *state)
{
    (void)pipe;
    (void)state;
}

static void set_polygon_stipple(struct pipe_context *pipe,
                                const struct pipe_poly_stipple *stipple)
{
    (void)pipe;
    (void)stipple;
}

static void set_inlinable_constants(struct pipe_context *pipe,
                                    enum pipe_shader_type shader,
                                    uint num_values, uint32_t *values)
{
    (void)pipe;
    (void)shader;
    (void)num_values;
    (void)values;
}

static void set_compute_constant(struct pipe_context *pipe, unsigned slot,
    bool take_ownership, const struct pipe_constant_buffer *buf)
{
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_constant_buffer next = {0};
    struct pipe_opengpu_uniform_view view = {0};
    struct pipe_opengpu_screen *screen = opengpu_screen_gpu(pipe->screen);
    int saved = EINVAL;
    if (slot > 12) goto invalid;
    if (buf) next = *buf;
    if (next.user_buffer) {
        struct pipe_resource templ = {0};
        void *map;
        /* Mesa uploads default values as user data. A new GEM on every bind
         * preserves a previous accepted job's immutable READ source. */
        if (slot || next.buffer || next.buffer_offset || !next.buffer_size ||
            (next.buffer_size & 3) || next.buffer_size > 4096 ||
            !pipe_opengpu_screen_compute_uniforms(screen)) goto invalid;
        templ.target = PIPE_BUFFER; templ.format = PIPE_FORMAT_R8_UNORM;
        templ.bind = PIPE_BIND_CONSTANT_BUFFER; templ.usage = PIPE_USAGE_STREAM;
        templ.width0 = next.buffer_size;
        templ.height0 = templ.depth0 = templ.array_size = 1;
        next.buffer = pipe->screen->resource_create(pipe->screen, &templ);
        if (!next.buffer) { saved = errno ? errno : ENOMEM; goto invalid; }
        map = pipe_opengpu_resource_map(opengpu_resource(next.buffer)->gpu);
        if (!map) {
            saved = errno; pipe_resource_reference(&next.buffer, NULL); goto invalid;
        }
        memcpy(map, next.user_buffer, next.buffer_size);
        next.user_buffer = NULL;
    } else {
        if (next.buffer) {
            if (next.buffer->screen != pipe->screen || next.buffer->target != PIPE_BUFFER ||
                next.buffer_offset > next.buffer->width0 ||
                next.buffer_size > next.buffer->width0 - next.buffer_offset) goto invalid;
            view.resource = opengpu_resource(next.buffer)->gpu;
            view.offset = next.buffer_offset; view.bytes = next.buffer_size;
        } else if (next.buffer_offset || next.buffer_size) goto invalid;
        if (pipe_opengpu_uniform_view_validate(screen, &view, slot)) {
            saved = errno; goto invalid;
        }
        if (next.buffer && !take_ownership) {
            struct pipe_resource *resource = next.buffer;
            next.buffer = NULL; pipe_resource_reference(&next.buffer, resource);
        }
    }
    pipe_resource_reference(&ctx->cs_constants[slot].buffer, NULL);
    ctx->cs_constants[slot] = next;
    ctx->cs_constant_errors &= ~((1u << slot) | (1u << 13));
    return;
invalid:
    if (take_ownership && buf && buf->buffer) {
        struct pipe_resource *owned = buf->buffer;
        pipe_resource_reference(&owned, NULL);
    }
    ctx->cs_constant_errors |= 1u << (slot < 13 ? slot : 13);
    errno = saved;
    gpu_failed("invalid exact compute constant view");
}

/* Borrow incoming resources: set_constant_buffer's existing ownership tail
 * consumes Mesa's transferred reference exactly once. Defaults receive a new
 * GEM on every bind, before Mesa may reuse its CPU parameter array. */
static void set_native_graphics_constant(struct pipe_context *pipe, enum pipe_shader_type stage,
    unsigned slot, const struct pipe_constant_buffer *buf)
{
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_constant_buffer next = {0};
    struct pipe_opengpu_uniform_view views[2][13] = {0};
    unsigned required[2][13] = {0};
    struct pipe_opengpu_native_uniform_plan plan;
    bool created = false;
    int saved = EINVAL;
    if (slot > 12) goto invalid;
    if (buf) next = *buf;
    if (next.user_buffer) {
        struct pipe_resource templ = {0};
        uintptr_t address = (uintptr_t)next.user_buffer;
        const void *source;
        void *map;
        if (slot || next.buffer || !next.buffer_size || (next.buffer_size & 3) ||
            next.buffer_size > 4096 || address > UINTPTR_MAX - next.buffer_offset ||
            address + next.buffer_offset > UINTPTR_MAX - next.buffer_size) goto invalid;
        source = (const void *)(address + next.buffer_offset);
        templ.target = PIPE_BUFFER; templ.format = PIPE_FORMAT_R8_UNORM;
        templ.bind = PIPE_BIND_CONSTANT_BUFFER; templ.usage = PIPE_USAGE_STREAM;
        templ.width0 = next.buffer_size; templ.height0 = templ.depth0 = templ.array_size = 1;
        next.buffer = pipe->screen->resource_create(pipe->screen,&templ);
        if (!next.buffer) { saved = errno ? errno : ENOMEM; goto invalid; }
        created = true;
        map = pipe_opengpu_resource_map(opengpu_resource(next.buffer)->gpu);
        if (!map) { saved = errno; goto invalid; }
        memcpy(map,source,next.buffer_size);
        next.user_buffer = NULL; next.buffer_offset = 0;
    } else if (next.buffer) {
        if (next.buffer->screen != pipe->screen || next.buffer->target != PIPE_BUFFER ||
            !next.buffer_size || next.buffer_offset > next.buffer->width0 ||
            next.buffer_size > next.buffer->width0 - next.buffer_offset) goto invalid;
        /* BindBufferBase and BindBufferRange may name more bytes than
         * a shader block can address. Snapshot the readable word prefix. */
        if (slot)
            next.buffer_size = MIN2(next.buffer_size, OPENGPU_UNIFORM_BLOCK_BYTES) & ~3u;
        views[0][slot] = (struct pipe_opengpu_uniform_view){opengpu_resource(next.buffer)->gpu,next.buffer_offset,next.buffer_size};
        required[0][slot] = 4;
        if (pipe_opengpu_native_uniform_plan(opengpu_screen_gpu(pipe->screen),views,required,&plan)) {
            saved = errno; goto invalid;
        }
        struct pipe_resource *resource = next.buffer;
        next.buffer = NULL; pipe_resource_reference(&next.buffer,resource);
    } else if (next.buffer_offset || next.buffer_size) goto invalid;
    pipe_resource_reference(&ctx->native_constants[stage][slot].buffer,NULL);
    ctx->native_constants[stage][slot] = next;
    ctx->native_constant_errors[stage] &= ~((1u << slot) | (1u << 13));
    return;
invalid:
    if (created) pipe_resource_reference(&next.buffer,NULL);
    ctx->native_constant_errors[stage] |= 1u << (slot < 13 ? slot : 13);
    errno = saved;
    gpu_failed("invalid exact native graphics constant view");
}

/* Internal storage only. The versioned sample wrapper validates before install
 * and after every read; no public GET_PARAM or feature bit is substituted. */
int opengpu_native_sample_cache_install(struct pipe_context *pipe,const void *cache,size_t bytes,
    const struct opengpu_native_shader_layout *layout)
{
    if(!pipe || !cache || !bytes || !layout){errno=EINVAL;return -1;}
    struct opengpu_context *ctx=octx(pipe);
    if(ctx->native_layout_valid || ctx->native_sample_cache || ctx->native_joint_runtime.engines){errno=EBUSY;return -1;}
    void *copy=malloc(bytes);if(!copy)return -1;
    memcpy(copy,cache,bytes);ctx->native_sample_cache=copy;ctx->native_sample_cache_bytes=bytes;
    ctx->native_layout=*layout;
    ctx->native_min_samples=1;
    pipe->set_min_samples=set_native_min_samples;
    pipe->get_sample_position=get_native_sample_position;
    return 0;
}
int opengpu_native_sample_cache_read(struct pipe_context *pipe,void *cache,size_t bytes,unsigned *context)
{
    if(!pipe || !cache || !context){errno=EINVAL;return -1;}
    struct opengpu_context *ctx=octx(pipe);
    if(!ctx->native_sample_cache || ctx->native_sample_cache_bytes!=bytes){errno=ENOTSUP;return -1;}
    memcpy(cache,ctx->native_sample_cache,bytes);*context=pipe_opengpu_context_id(ctx->gpu);return 0;
}
bool opengpu_native_sample_alpha_to_coverage_enabled(struct pipe_context *pipe)
{
    return octx(pipe)->blend.alpha_to_coverage;
}
bool opengpu_native_sample_force_interpolation(struct pipe_context *pipe)
{
    return octx(pipe)->rast.force_persample_interp;
}
unsigned opengpu_native_sample_min_samples(struct pipe_context *pipe)
{
    const struct opengpu_context *ctx = octx(pipe);
    return ctx->rast.force_persample_interp ? MAX2(ctx->native_min_samples, 2u) : ctx->native_min_samples;
}
int opengpu_native_joint_cache_install(struct pipe_context *pipe,const struct opengpu_native_joint_runtime *runtime)
{
    if(!pipe || !runtime || !runtime->engines){errno=EINVAL;return -1;}
    struct opengpu_context *ctx=octx(pipe);
    if(ctx->native_sample_cache || ctx->native_joint_runtime.engines){errno=EBUSY;return -1;}
    ctx->native_joint_runtime=*runtime;
    return 0;
}
int opengpu_native_joint_cache_read(struct pipe_context *pipe,struct opengpu_native_joint_runtime *runtime,
    unsigned *context)
{
    if(!pipe || !runtime || !context){errno=EINVAL;return -1;}
    struct opengpu_context *ctx=octx(pipe);
    if(!ctx->native_joint_runtime.engines){errno=ENOTSUP;return -1;}
    *runtime=ctx->native_joint_runtime;
    *context=pipe_opengpu_context_id(ctx->gpu);
    return 0;
}
static int check_fragment_buffers(struct pipe_context *pipe)
{
    if (!opengpu_has_native_fragment_buffers(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen)))) {
        errno = EOPNOTSUPP;
        return -1;
    }
    return 0;
}

int opengpu_pipe_set_fragment_buffer_bounds(struct pipe_context *pipe, int enable)
{
    if (!pipe) { errno = EINVAL; return -1; }
    if (!enable && octx(pipe)->robust_access) { errno = EPERM; return -1; }
    if (enable && check_fragment_buffers(pipe)) return -1;
    octx(pipe)->fragment_buffer_bounds = !!enable;
    return 0;
}

/* Versions 5 through 8 share this control for storage and counters.
 * A one-shot request may strengthen the context policy for this draw. */
int opengpu_native_fragment_buffer_flags(struct pipe_context *pipe, bool bounded, uint32_t *flags)
{
    if (!pipe || !flags) { errno = EINVAL; return -1; }
    if (check_fragment_buffers(pipe)) return -1;
    if (bounded || octx(pipe)->fragment_buffer_bounds)
        *flags |= OPENGPU_FRAGMENT_BUFFER_BOUNDS;
    return 0;
}

static int check_graphics_uniform_bounds(struct pipe_context *pipe)
{
    if (!opengpu_has_graphics_uniform_bounds(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen)))) {
        errno = EOPNOTSUPP;
        return -1;
    }
    return 0;
}

int opengpu_pipe_set_graphics_uniform_bounds(struct pipe_context *pipe, int enable)
{
    if (!pipe) { errno = EINVAL; return -1; }
    if (!enable && octx(pipe)->robust_access) { errno = EPERM; return -1; }
    if (enable && check_graphics_uniform_bounds(pipe)) return -1;
    octx(pipe)->graphics_uniform_bounds = !!enable;
    return 0;
}

static int check_vertex_attribute_bounds(struct pipe_context *pipe)
{
    if (!opengpu_has_vertex_attribute_bounds(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen)))) {
        errno = EOPNOTSUPP;
        return -1;
    }
    return 0;
}

int opengpu_pipe_set_vertex_attribute_bounds(struct pipe_context *pipe, int enable)
{
    if (!pipe) { errno = EINVAL; return -1; }
    if (!enable && octx(pipe)->robust_access) { errno = EPERM; return -1; }
    if (enable && check_vertex_attribute_bounds(pipe)) return -1;
    octx(pipe)->vertex_attribute_bounds = !!enable;
    return 0;
}

bool opengpu_pipe_vertex_attribute_bounds(struct pipe_context *pipe)
{
    return pipe && octx(pipe)->vertex_attribute_bounds;
}

static int check_graphics_texel_fetch_bounds(struct pipe_context *pipe)
{
    if (!opengpu_has_graphics_texel_fetch_bounds(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen)))) {
        errno = EOPNOTSUPP;
        return -1;
    }
    return 0;
}

int opengpu_pipe_set_graphics_texel_fetch_bounds(struct pipe_context *pipe, int enable)
{
    if (!pipe) { errno = EINVAL; return -1; }
    if (!enable && octx(pipe)->robust_access) { errno = EPERM; return -1; }
    if (enable && check_graphics_texel_fetch_bounds(pipe)) return -1;
    octx(pipe)->graphics_texel_fetch_bounds = !!enable;
    return 0;
}

/* Recheck each policy at submission. Only the kernel may select private
 * input versions or mark the uniform and texture roots. */
int opengpu_native_graphics_flags(struct pipe_context *pipe, uint32_t *flags)
{
    if (!pipe || !flags) { errno = EINVAL; return -1; }
    bool uniform = octx(pipe)->graphics_uniform_bounds;
    bool vertex = octx(pipe)->vertex_attribute_bounds;
    bool texels = octx(pipe)->graphics_texel_fetch_bounds;
    if (uniform && check_graphics_uniform_bounds(pipe)) return -1;
    if (vertex && check_vertex_attribute_bounds(pipe)) return -1;
    if (texels && check_graphics_texel_fetch_bounds(pipe)) return -1;
    *flags = (uniform ? OPENGPU_GRAPHICS_UNIFORM_BOUNDS : 0) |
        (vertex ? OPENGPU_VERTEX_ATTRIBUTE_BOUNDS : 0) |
        (texels ? OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS : 0);
    return 0;
}

uint32_t opengpu_native_graphics_context_id(struct pipe_context *pipe)
{
    if (!pipe || !octx(pipe)->native_layout_valid) return 0;
    return opengpu_gallium_context_id(pipe);
}
uint32_t opengpu_gallium_context_id(struct pipe_context *pipe)
{
    return pipe ? pipe_opengpu_context_id(octx(pipe)->gpu) : 0;
}

int opengpu_native_joint_geometry_uniform_binding(struct pipe_context *pipe,
    enum pipe_shader_type stage, unsigned slot, struct pipe_constant_buffer *binding)
{
    if (!pipe || !binding || stage < PIPE_SHADER_VERTEX || stage >= PIPE_SHADER_COMPUTE || slot >= 13) {
        errno = EINVAL;
        return -1;
    }
    const struct opengpu_context *ctx = octx(pipe);
    if (!ctx->native_joint_geometry) { errno = ENOTSUP; return -1; }
    if ((ctx->native_constant_errors[stage] & ((1u << slot) | (1u << 13))) ||
        !ctx->native_constants[stage][slot].buffer) {
        errno = EINVAL;
        return -1;
    }
    *binding = ctx->native_constants[stage][slot];
    return 0;
}

static const enum pipe_shader_type native_vs_fs[] = {PIPE_SHADER_VERTEX, PIPE_SHADER_FRAGMENT};

int opengpu_native_uniform_stages(struct pipe_context *pipe,
    const struct pipe_opengpu_uniform_view views[2][13], const unsigned required[2][13],
    bool query_layout, struct drm_opengpu_native_uniform_stage stages[2])
{
    if (!pipe) { errno = EINVAL; return -1; }
    return pipe_opengpu_native_uniform_stages_for_draw(opengpu_screen_gpu(pipe->screen),
        views, required, octx(pipe)->graphics_uniform_bounds, query_layout, stages);
}

static int graphics_uniform_sources(struct pipe_context *pipe,
    const unsigned required[2][13], struct drm_opengpu_native_uniform_stage stages[2],int sample)
{
    struct pipe_opengpu_uniform_view views[2][13] = {0};
    if (!pipe || !required || !stages) { errno = EINVAL; return -1; }
    struct opengpu_context *ctx = octx(pipe);
    if (sample ? !ctx->native_sample_cache : !ctx->native_layout_valid) { errno = ENOTSUP; return -1; }
    for (unsigned stage = 0; stage < 2; stage++) for (unsigned slot = 0; slot < 13; slot++) {
        if (!required[stage][slot]) continue;
        const struct pipe_constant_buffer *cb = &ctx->native_constants[native_vs_fs[stage]][slot];
        if (ctx->native_constant_errors[native_vs_fs[stage]] & ((1u << slot) | (1u << 13))) { errno = EINVAL; return -1; }
        if (cb->buffer) views[stage][slot] = (struct pipe_opengpu_uniform_view){opengpu_resource(cb->buffer)->gpu,cb->buffer_offset,cb->buffer_size};
    }
    return opengpu_native_uniform_stages(pipe, views, required, !sample, stages);
}
int opengpu_native_graphics_uniform_sources(struct pipe_context *pipe,
    const unsigned required[2][13],struct drm_opengpu_native_uniform_stage stages[2])
{ return graphics_uniform_sources(pipe,required,stages,0); }
int opengpu_native_sample_uniform_sources(struct pipe_context *pipe,
    const unsigned required[2][13],struct drm_opengpu_native_uniform_stage stages[2])
{ return graphics_uniform_sources(pipe,required,stages,1);
}

void opengpu_native_sample_uniform_lease_release(struct opengpu_native_uniform_lease *lease)
{
    if(!lease)return;
    for(unsigned stage=0;stage<2;stage++)for(unsigned slot=0;slot<13;slot++)
        pipe_resource_reference(&lease->resources[stage][slot],NULL);
    memset(lease,0,sizeof(*lease));
}
int opengpu_native_sample_uniform_lease_capture(struct pipe_context *pipe,
    const unsigned required[2][13],struct opengpu_native_uniform_lease *out)
{
    struct opengpu_native_uniform_lease lease={0};
    if(!pipe || !required || !out){errno=EINVAL;return -1;}
    struct opengpu_context *ctx=octx(pipe);
    if(!ctx->native_sample_cache){errno=ENOTSUP;return -1;}
    for(unsigned stage=0;stage<2;stage++)for(unsigned slot=0;slot<13;slot++)if(required[stage][slot]){
        const struct pipe_constant_buffer *cb=&ctx->native_constants[native_vs_fs[stage]][slot];
        pipe_resource_reference(&lease.resources[stage][slot],cb->buffer);
    }
    if(graphics_uniform_sources(pipe,required,lease.stages,1)){
        int saved=errno;opengpu_native_sample_uniform_lease_release(&lease);errno=saved;return -1;
    }
    *out=lease;return 0;
}

static void set_constant_buffer(struct pipe_context *pipe,
                                enum pipe_shader_type shader, unsigned index,
                                bool take_ownership,
                                const struct pipe_constant_buffer *buf)
{
    struct opengpu_context *ctx = octx(pipe);
    const uint8_t *src = NULL;
    unsigned size = 0;

    if (shader == PIPE_SHADER_COMPUTE) {
        set_compute_constant(pipe, index, take_ownership, buf);
        return;
    }
    if ((ctx->native_joint_geometry && shader >= PIPE_SHADER_VERTEX && shader < PIPE_SHADER_COMPUTE) ||
        ((ctx->native_layout_valid || ctx->native_sample_cache) &&
         (shader == PIPE_SHADER_VERTEX || shader == PIPE_SHADER_FRAGMENT)))
        set_native_graphics_constant(pipe, shader, index, buf);

    if (shader == PIPE_SHADER_VERTEX && index == 0) {
        ctx->mvp_set = 0;
        ctx->mvp_b_set = 0;
        ctx->vs_opacity_set = 0;
        ctx->vs_alu_set = 0;
        ctx->vs_block_n = 0;
    }
    if (shader == PIPE_SHADER_FRAGMENT && index == 0) {
        ctx->fs_const_set = 0;
        ctx->fs_block_n = 0;
    }
    if (index == 0 && (shader == PIPE_SHADER_VERTEX ||
                       shader == PIPE_SHADER_FRAGMENT) && buf) {
        size = buf->buffer_size;
        if (buf->user_buffer) {
            size_t read_bytes = size < 32u * sizeof(float) ? size : 32u * sizeof(float);
            uintptr_t address = (uintptr_t)buf->user_buffer;

            if (buf->buffer || address > UINTPTR_MAX - buf->buffer_offset ||
                address + buf->buffer_offset > UINTPTR_MAX - read_bytes)
                goto invalid_graphics_constant;
            src = (const uint8_t *)(address + buf->buffer_offset);
        } else if (buf->buffer) {
            struct pipe_resource *resource = buf->buffer;
            struct pipe_opengpu_resource *gpu;
            uint64_t capacity;
            const uint8_t *map;
            size_t read_bytes = size < 32u * sizeof(float) ? size : 32u * sizeof(float);

            if (resource->screen != pipe->screen || resource->target != PIPE_BUFFER ||
                buf->buffer_offset > resource->width0 ||
                size > resource->width0 - buf->buffer_offset)
                goto invalid_graphics_constant;
            gpu = opengpu_resource(resource)->gpu;
            capacity = pipe_opengpu_resource_size(gpu);
            if (buf->buffer_offset > capacity || size > capacity - buf->buffer_offset)
                goto invalid_graphics_constant;
            map = pipe_opengpu_resource_map(gpu);
            if (!map || (uintptr_t)map > UINTPTR_MAX - buf->buffer_offset ||
                (uintptr_t)map + buf->buffer_offset > UINTPTR_MAX - read_bytes)
                goto invalid_graphics_constant;
            src = (const uint8_t *)((uintptr_t)map + buf->buffer_offset);
        } else if (buf->buffer_offset || size) {
            goto invalid_graphics_constant;
        }
    }
    if (src && shader == PIPE_SHADER_VERTEX) {
        unsigned nfloat = size / sizeof(float);

        if (nfloat > 20)
            nfloat = 20;
        memcpy(ctx->vs_block, src, nfloat * sizeof(float));
        ctx->vs_block_n = nfloat;
        if (size >= sizeof(ctx->mvp)) {
            memcpy(ctx->mvp, src, sizeof(ctx->mvp));
            ctx->mvp_set = 1;
        }
        if (size >= 32u * sizeof(float)) {
            memcpy(ctx->mvp_b, src + 16 * sizeof(float), sizeof(ctx->mvp_b));
            ctx->mvp_b_set = 1;
        }
        if (size >= 17u * sizeof(float)) {
            memcpy(&ctx->vs_opacity, src + 16 * sizeof(float), sizeof(ctx->vs_opacity));
            ctx->vs_opacity_set = 1;
        }
        if (size >= sizeof(ctx->vs_alu_word)) {
            memcpy(&ctx->vs_alu_word, src, sizeof(ctx->vs_alu_word));
            ctx->vs_alu_set = 1;
        }
    } else if (src && shader == PIPE_SHADER_FRAGMENT) {
        unsigned nfloat = size / sizeof(float);

        if (nfloat > 32)
            nfloat = 32;
        memcpy(ctx->fs_block, src, nfloat * sizeof(float));
        ctx->fs_block_n = nfloat;
        if (nfloat >= 4) {
            memcpy(ctx->fs_const, src, sizeof(ctx->fs_const));
            ctx->fs_const_set = 1;
        }
    }
    goto release_graphics_constant;
invalid_graphics_constant:
    errno = EINVAL;
    gpu_failed("invalid graphics constant buffer view");
release_graphics_constant:
    if (take_ownership && buf && buf->buffer) {
        struct pipe_resource *owned = buf->buffer;

        pipe_resource_reference(&owned, NULL);
    }
}

static struct pipe_sampler_view *create_sampler_view(
    struct pipe_context *pipe, struct pipe_resource *texture,
    const struct pipe_sampler_view *templ)
{
    struct pipe_sampler_view *view;

    if (!texture || !templ || texture->screen != pipe->screen)
        return NULL;
    if (texture->target == PIPE_BUFFER) {
        struct drm_opengpu_compute_texture_view native;
        bool supported = pipe_opengpu_screen_compute_buffer_textures(opengpu_screen_gpu(pipe->screen));
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        supported |= octx(pipe)->joint_textures;
#endif
        if (!supported) {
            errno=ENOTSUP;return NULL;
        }
        if (!opengpu_gallium_buffer_sampler_init(&native,3,texture,templ)) {
            errno=EINVAL;return NULL;
        }
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    } else if (texture->nr_samples > 1) {
        const bool compute = pipe_opengpu_screen_compute_multisample_textures(opengpu_screen_gpu(pipe->screen));
        const bool interleaved = octx(pipe)->fragment_textures &&
            pipe_opengpu_screen_native_interleaved_multisample(opengpu_screen_gpu(pipe->screen));
        if ((!compute && !octx(pipe)->joint_textures && !interleaved) || !joint_multisample_view(texture, templ)) {
            errno = ENOTSUP;
            return NULL;
        }
    } else if (opengpu_resource(texture)->image.levels) {
        const bool compute = pipe_opengpu_screen_compute_gather(opengpu_screen_gpu(pipe->screen));
        if ((!compute && !octx(pipe)->joint_textures && !(octx(pipe)->fragment_textures &&
                opengpu_gallium_fragment_mip_format(texture->format, texture->target))) ||
            joint_mip_view_format(texture, templ) < 0) {
            errno = ENOTSUP;
            return NULL;
        }
#endif
    } else if (texture->target != PIPE_TEXTURE_2D || templ->target != PIPE_TEXTURE_2D ||
        opengpu_resource(texture)->image.levels ||
        opengpu_format(templ->format) < 0 ||
        templ->u.tex.first_level != 0 || templ->u.tex.last_level != 0 ||
        templ->u.tex.first_layer != 0 || templ->u.tex.last_layer != 0 ||
        templ->swizzle_r > PIPE_SWIZZLE_1 || templ->swizzle_g > PIPE_SWIZZLE_1 ||
        templ->swizzle_b > PIPE_SWIZZLE_1 || templ->swizzle_a > PIPE_SWIZZLE_1)
        return NULL;
    view = CALLOC_STRUCT(pipe_sampler_view);
    if (!view)
        return NULL;
    *view = *templ;
    view->reference.count = 1;
    view->texture = NULL;
    view->context = pipe;
    pipe_resource_reference(&view->texture, texture);
    return view;
}

static void sampler_view_destroy(struct pipe_context *pipe,
                                 struct pipe_sampler_view *view)
{
    (void)pipe;
    pipe_resource_reference(&view->texture, NULL);
    FREE(view);
}

static void *create_sampler_state(struct pipe_context *pipe,
                                  const struct pipe_sampler_state *state)
{
    struct pipe_sampler_state *copy;
    (void)pipe;
    if (!state)
        return NULL;
    copy = MALLOC_STRUCT(pipe_sampler_state);
    if (copy)
        *copy = *state;
    return copy;
}

static void bind_sampler_states(struct pipe_context *pipe,
                                enum pipe_shader_type shader, unsigned start,
                                unsigned num, void **samplers)
{
    struct opengpu_context *ctx = octx(pipe);
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    const bool checked = shader == PIPE_SHADER_COMPUTE ?
        pipe_opengpu_screen_compute_gather(opengpu_screen_gpu(pipe->screen)) :
        ctx->joint_textures || (ctx->vertex_textures && shader == PIPE_SHADER_VERTEX) ||
        (ctx->fragment_textures && shader == PIPE_SHADER_FRAGMENT);
    if (checked && (unsigned)shader < ARRAY_SIZE(ctx->joint_samplers)) {
        const unsigned capacity = ARRAY_SIZE(ctx->joint_samplers[0]);
        if (start > capacity || num > capacity - start) {
            errno = EINVAL;
            gpu_failed("invalid joint sampler state range");
            return;
        }
        for (unsigned i = 0; i < num; ++i) {
            const unsigned slot = start + i;
            const uint32_t bit = UINT32_C(1) << slot;
            const struct pipe_sampler_state *sampler = samplers ? samplers[i] : NULL;
            if (sampler) {
                ctx->joint_samplers[shader][slot] = *sampler;
                ctx->joint_sampler_masks[shader] |= bit;
            } else {
                ctx->joint_sampler_masks[shader] &= ~bit;
            }
        }
    }
#endif
    if (shader != PIPE_SHADER_FRAGMENT || start != 0 || !num)
        return;
    ctx->fs_sampler_bound = samplers && samplers[0];
    if (ctx->fs_sampler_bound)
        ctx->fs_sampler = *(const struct pipe_sampler_state *)samplers[0];
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static void set_joint_sampler_views(struct opengpu_context *ctx, enum pipe_shader_type shader,
    unsigned start, unsigned num, unsigned unbind, bool take_ownership, struct pipe_sampler_view **views)
{
    struct pipe_sampler_view **bindings = ctx->joint_views[shader];
    const unsigned capacity = ARRAY_SIZE(ctx->joint_views[0]);
    if (start > capacity || num > capacity - start || unbind > capacity - start - num) {
        if (take_ownership && views)
            for (unsigned i = 0; i < num; ++i) {
                struct pipe_sampler_view *view = views[i];
                pipe_sampler_view_reference(&view, NULL);
            }
        errno = EINVAL;
        gpu_failed("invalid joint sampler view range");
        return;
    }
    for (unsigned i = 0; i < num; ++i) {
        struct pipe_sampler_view *view = views ? views[i] : NULL;
        struct pipe_sampler_view **slot = &bindings[start + i];
        if (view && (view->context != &ctx->base || !view->texture || view->texture->screen != ctx->base.screen)) {
            if (take_ownership)
                pipe_sampler_view_reference(&view, NULL);
            pipe_sampler_view_reference(slot, NULL);
            errno = EINVAL;
            gpu_failed("invalid joint sampler view");
        } else if (take_ownership) {
            pipe_sampler_view_reference(slot, NULL);
            *slot = view;
        } else {
            pipe_sampler_view_reference(slot, view);
        }
    }
    for (unsigned i = 0; i < unbind; ++i)
        pipe_sampler_view_reference(&bindings[start + num + i], NULL);
    if (shader == PIPE_SHADER_FRAGMENT && !start && (num || unbind)) {
        struct pipe_sampler_view *legacy = bindings[0];
        pipe_sampler_view_reference(&ctx->fs_view, legacy && legacy->target == PIPE_TEXTURE_2D &&
                                    !opengpu_resource(legacy->texture)->image.levels ? legacy : NULL);
    }
}
#endif

static void set_sampler_views(struct pipe_context *pipe,
                              enum pipe_shader_type shader, unsigned start,
                              unsigned num, unsigned unbind, bool take_ownership,
                              struct pipe_sampler_view **views)
{
    struct opengpu_context *ctx = octx(pipe);
    unsigned i;

    if (shader == PIPE_SHADER_COMPUTE) {
        struct pipe_opengpu_screen *screen = opengpu_screen_gpu(pipe->screen);
        struct pipe_sampler_view *next[32]={0};
        if (start>32 || num>32-start || unbind>32-start-num) goto invalid_compute;
        for (i=0;i<num;i++) if (views && views[i]) {
            const struct pipe_sampler_view *view = views[i];
            struct drm_opengpu_compute_texture_view native;
            if (view->context != pipe || !view->texture || view->texture->screen != pipe->screen)
                goto invalid_compute;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
            if (view->texture->nr_samples > 1 && pipe_opengpu_screen_compute_multisample_textures(screen) &&
                joint_multisample_view(view->texture, view))
                continue;
            if (view->target != PIPE_BUFFER && pipe_opengpu_screen_compute_gather(screen) &&
                joint_mip_view_format(view->texture, view) >= 0)
                continue;
#endif
            if (!pipe_opengpu_screen_compute_buffer_textures(screen) ||
                !opengpu_gallium_buffer_sampler_init(&native, 3 + start + i, view->texture, view))
                goto invalid_compute;
        }
        /* Acquire every incoming view before dropping any old slot, including
         * cross-slot aliases when those are the only surviving references. */
        for (i=0;i<num;i++) pipe_sampler_view_reference(&next[i],views?views[i]:NULL);
        for (i=0;i<num;i++) {
            pipe_sampler_view_reference(&ctx->cs_sampler_views[start+i],NULL);
            ctx->cs_sampler_views[start+i]=next[i];
        }
        for (i=0;i<unbind;i++) pipe_sampler_view_reference(&ctx->cs_sampler_views[start+num+i],NULL);
        ctx->cs_sampler_error=0;
        if (take_ownership && views)
            for (i=0;i<num;i++) { struct pipe_sampler_view *owned=views[i];pipe_sampler_view_reference(&owned,NULL); }
        return;
invalid_compute:
        if (take_ownership && views && num<=32)
            for (i=0;i<num;i++) { struct pipe_sampler_view *owned=views[i];pipe_sampler_view_reference(&owned,NULL); }
        ctx->cs_sampler_error=1;errno=EINVAL;gpu_failed("invalid compute sampler view");
        return;
    }
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if ((ctx->joint_textures || (ctx->vertex_textures && shader == PIPE_SHADER_VERTEX) ||
         (ctx->fragment_textures && shader == PIPE_SHADER_FRAGMENT)) &&
        (unsigned)shader < ARRAY_SIZE(ctx->joint_views)) {
        set_joint_sampler_views(ctx, shader, start, num, unbind, take_ownership, views);
        return;
    }
#endif
    if (shader != PIPE_SHADER_FRAGMENT) {
        if (take_ownership && views) {
            for (i = 0; i < num; i++)
                pipe_sampler_view_reference(&views[i], NULL);
        }
        return;
    }
    for (i = 0; i < num; i++) {
        unsigned slot = start + i;
        struct pipe_sampler_view *view = views ? views[i] : NULL;

        if (slot != 0) {
            if (take_ownership) { struct pipe_sampler_view *owned=view;pipe_sampler_view_reference(&owned,NULL); }
            continue;
        }
        if (view && (view->context != pipe || !view->texture ||
                     view->texture->screen != pipe->screen)) {
            if (take_ownership) { struct pipe_sampler_view *owned=view;pipe_sampler_view_reference(&owned,NULL); }
            pipe_sampler_view_reference(&ctx->fs_view, NULL);
            errno = EINVAL;
            gpu_failed("invalid fragment sampler view");
            continue;
        }
        /* Buffer operations are not implemented by the legacy FS sampler.
         * Do not reinterpret a byte-range buffer view as a normalized 2D one. */
        if (view && view->target == PIPE_BUFFER) {
            if (take_ownership) { struct pipe_sampler_view *owned=view;pipe_sampler_view_reference(&owned,NULL); }
            pipe_sampler_view_reference(&ctx->fs_view,NULL);
            errno=ENOTSUP;gpu_failed("buffer sampler requires the compute path");continue;
        }
        if (take_ownership) {
            pipe_sampler_view_reference(&ctx->fs_view, NULL);
            ctx->fs_view = view;
        } else {
            pipe_sampler_view_reference(&ctx->fs_view, view);
        }
    }
    if (start <= 0 && start + num + unbind > 0 && (num == 0 || !views))
        pipe_sampler_view_reference(&ctx->fs_view, NULL);
}

static void set_shader_images(struct pipe_context *pipe, enum pipe_shader_type shader,
    unsigned start, unsigned count, unsigned unbind, const struct pipe_image_view *images)
{
    struct opengpu_context *ctx=octx(pipe);
    struct pipe_image_view next[4]={{0}};
    const bool fragment = shader == PIPE_SHADER_FRAGMENT;
    struct pipe_image_view *bound = fragment ? ctx->fs_image_views : ctx->cs_image_views;
    unsigned mask = 15u;
    if (!fragment && shader != PIPE_SHADER_COMPUTE) return;
    if (start>4 || count>4-start || unbind>4-start-count) goto invalid;
    mask = ((1u << (count+unbind))-1u) << start;
    if (fragment && count && images &&
        !opengpu_has_native_fragment_images(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen)))) goto invalid;
    for (unsigned i=0;i<count;i++) if (images && images[i].resource) {
        struct drm_opengpu_compute_image_view native;
        if (images[i].resource->screen != pipe->screen ||
            (!fragment && !pipe_opengpu_screen_compute_buffer_images(opengpu_screen_gpu(pipe->screen))) ||
            !opengpu_gallium_image_init(&native,13+start+i,&images[i])) goto invalid;
    }
    for (unsigned i=0;i<count;i++) util_copy_image_view(&next[i],images?&images[i]:NULL);
    for (unsigned i=0;i<count;i++) {
        util_copy_image_view(&bound[start+i],NULL);
        bound[start+i]=next[i];
    }
    for (unsigned i=0;i<unbind;i++) util_copy_image_view(&bound[start+count+i],NULL);
    if (fragment) ctx->fs_image_errors &= ~mask;
    else ctx->cs_image_error=0;
    return;
invalid:
    if (fragment) ctx->fs_image_errors |= mask;
    else ctx->cs_image_error=1;
    errno=EINVAL;gpu_failed(fragment ? "invalid fragment image view" : "invalid compute image view");
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
/* A submit can outlive its issuing thread's finite wait. This backend has
 * no asynchronous dependency queue, so order commands on the waiting
 * context by waiting here, including when the issuer has been destroyed. */
static void fence_server_sync(struct pipe_context *pipe, struct pipe_fence_handle *fence)
{
    if (!fence)
        return;
    while (!pipe->screen->fence_finish(pipe->screen, pipe, fence, PIPE_TIMEOUT_INFINITE)) {
        if (errno == EINTR || errno == ETIME || errno == ETIMEDOUT)
            continue;
        /* The callback has no error return. Never issue dependent commands
         * on a context that lost its ordering guarantee. */
        octx(pipe)->server_wait_error = errno ? errno : EIO;
        fail_active_queries(octx(pipe));
        gpu_failed("server fence wait");
        return;
    }
}
#endif

static void flush(struct pipe_context *pipe, struct pipe_fence_handle **fence,
                  unsigned flags)
{
    (void)flags;
#ifndef OPENGPU_GALLIUM_JOINT_GEOMETRY
    (void)pipe;
#endif
    if (fence) {
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        pipe->screen->fence_reference(pipe->screen, fence, octx(pipe)->joint_fence);
#else
        *fence = NULL;
#endif
    }
}

/* A timed-out draw still owns its original resources. Recheck its fence
 * before exposing resource contents to Mesa or the winsys. */
static void flush_resource(struct pipe_context *pipe,
                           struct pipe_resource *resource)
{
    (void)resource;
    if (wait_joint_draw(octx(pipe)))
        gpu_failed("pending joint draw before resource flush");
}

/* These CPU mappings handle the sub-cache-line and pitched regions the DMA
 * engines cannot represent. buffer_unmap publishes destination writes through
 * the existing GPU cache invalidation path. Draws and DMA submissions are
 * synchronous in this Gallium context. */
static void clear_render_target(struct pipe_context *pipe,
                                struct pipe_surface *dst,
                                const union pipe_color_union *color,
                                unsigned dstx, unsigned dsty,
                                unsigned width, unsigned height,
                                bool render_condition_enabled)
{
    struct opengpu_context *ctx = octx(pipe);
    if (render_condition_enabled && conditional_render_discards(ctx))
        return;
    if (wait_joint_draw(ctx)) {
        gpu_failed("pending joint draw before target clear");
        return;
    }
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (dst && dst->texture && opengpu_resource(dst->texture)->joint_color) {
        if (clear_joint_color(ctx, dst, color,
                              dstx, dsty, width, height))
            gpu_failed("joint target clear failed");
        return;
    }
#endif
    util_clear_render_target(pipe, dst, color, dstx, dsty, width, height);
}

static void compute_reset(struct opengpu_context *ctx);

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
static void joint_texture_barrier(struct pipe_context *pipe, unsigned flags)
{
    if ((flags & PIPE_TEXTURE_BARRIER_FRAMEBUFFER) && wait_joint_draw(octx(pipe)))
        gpu_failed("pending joint draw before blend barrier");
}
#endif

static void memory_barrier(struct pipe_context *pipe, unsigned flags)
{
    struct opengpu_context *ctx = octx(pipe);
    if (wait_joint_draw(ctx)) {
        GPU_CONTEXT_FAILED(pipe, "pending joint draw before memory barrier");
        return;
    }
    if (flags && pipe_opengpu_compute_barrier(ctx->cs_gpu ? ctx->cs_gpu : ctx->gpu,
                                             ctx->fence_timeout_ms)) {
        compute_reset(ctx);
        GPU_CONTEXT_FAILED(pipe, "compute write publication failed");
    }
}

static void cache_reset_status(struct opengpu_context *ctx)
{
    if (ctx->notify_reset && ctx->pending_reset == PIPE_NO_RESET) {
        int saved = errno;
        ctx->pending_reset = get_device_reset_status(&ctx->base);
        errno = saved;
    }
}

static void compute_reset(struct opengpu_context *ctx)
{
    int saved = errno;
    if (ctx->cs_gpu && ctx->notify_reset && ctx->pending_reset == PIPE_NO_RESET) {
        /* A timed-out wait can leave a live producer. Resolve attribution
         * only after its fence signals and before losing the private ID. */
        if (pipe_opengpu_context_drain_compute(ctx->cs_gpu)) {
            errno = saved;
            return;
        }
        cache_reset_status(ctx);
    }
    if (!pipe_opengpu_context_destroy_checked(ctx->cs_gpu))
        ctx->cs_gpu = NULL;
    errno = saved;
}

static void *create_compute_state(struct pipe_context *pipe,
                                  const struct pipe_compute_state *state)
{
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_opengpu_screen *screen = opengpu_screen_gpu(pipe->screen);
    struct opengpu_compute_state *cs;
    struct opengpu_cs_shared shared = {0};
    uint32_t items, axis;
    bool checked_nir = false;
    if (!state) {
        errno = EINVAL; return NULL;
    }
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    checked_nir = state->ir_type == PIPE_SHADER_IR_NIR && pipe_opengpu_screen_compute_checked_textures(screen);
#endif
    if ((!checked_nir && state->ir_type != PIPE_SHADER_IR_TGSI) ||
        !state->prog || state->req_private_mem || state->req_input_mem) {
        errno = ENOTSUP; goto discard_ir;
    }
    if (pipe_opengpu_screen_compute_limits(screen, &items, &axis))
        goto discard_ir;
    if (state->req_local_mem) {
        if ((state->req_local_mem & 3u) ||
            pipe_opengpu_screen_compute_shared_limits(screen, &shared.base, &shared.bytes, &shared.lanes) ||
            !shared.bytes || state->req_local_mem > shared.bytes) {
            errno = ENOTSUP; goto discard_ir;
        }
        shared.required_bytes = (uint32_t)state->req_local_mem;
    }
    cs = CALLOC_STRUCT(opengpu_compute_state);
    if (!cs) { errno = ENOMEM; goto discard_ir; }
    const struct opengpu_cs_shared *shared_config = state->req_local_mem ? &shared : NULL;
    int emitted;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (checked_nir)
        emitted = opengpu_native_compute_nir_emit(pipe->screen, state->prog, shared_config,
            &cs->program, &cs->images, &cs->textures);
    else
#endif
        emitted = opengpu_cs_emit_image_info(state->prog, shared_config, &cs->program, &cs->images);
    if (emitted) {
        FREE(cs); errno = EINVAL; return NULL;
    }
    const unsigned shader_images = cs->program.image_reads | cs->program.image_writes | cs->program.image_queries;
    const bool checked_resources = pipe_opengpu_screen_compute_checked_texture_resources(screen);
    const uint32_t sampled_views = cs->textures.mip_units | cs->textures.multisample_units;
    const uint32_t checked_views = cs->textures.array_units | sampled_views;
    const uint32_t buffer_views = (cs->program.textures | cs->textures.array_units) & ~sampled_views;
    if ((buffer_views && !pipe_opengpu_screen_compute_buffer_textures(screen)) ||
        (cs->textures.mip_units && !pipe_opengpu_screen_compute_gather(screen)) ||
        (cs->textures.multisample_units && !pipe_opengpu_screen_compute_multisample_textures(screen)) ||
        (checked_views && !checked_resources &&
         (shader_images || cs->program.counter_reads || cs->program.counter_writes)) ||
        ((cs->program.counter_reads | cs->program.counter_writes) &&
         !pipe_opengpu_screen_compute_counter_source(screen)) ||
        (cs->program.shared_atomics && !pipe_opengpu_screen_compute_shared_atomics(screen)) ||
        (cs->program.storage_atomics && !pipe_opengpu_screen_compute_storage_atomics(screen)) ||
        (cs->images.atomics && !pipe_opengpu_screen_compute_image_atomics(screen)) ||
        (cs->images.float_exchange && !pipe_opengpu_screen_compute_image_float_exchange(screen)) ||
        (shader_images && !pipe_opengpu_screen_compute_image_backings(screen))) {
        FREE(cs); errno = ENOTSUP; return NULL;
    }
    if ((checked_views && !checked_resources) || !pipe_opengpu_screen_compute_uniforms(screen)) {
        for (unsigned i = 0; i < 13; i++) if (cs->program.constant_bytes[i]) {
            FREE(cs); errno = ENOTSUP; return NULL;
        }
    }
    cs->owner = pipe;
    cs->next = ctx->cs_states;
    ctx->cs_states = cs;
    return cs;
discard_ir:
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (state->ir_type == PIPE_SHADER_IR_NIR)
        ralloc_free((void *)state->prog);
#endif
    return NULL;
}

static void bind_compute_state(struct pipe_context *pipe, void *state)
{
    struct opengpu_context *ctx = octx(pipe);
    struct opengpu_compute_state *cs = state;
    if (cs && cs->owner != pipe) {
        cs = NULL; errno = EINVAL; gpu_failed("foreign compute state");
    }
    if (ctx->cs != cs) compute_reset(ctx);
    ctx->cs = cs;
}

static void delete_compute_state(struct pipe_context *pipe, void *state)
{
    struct opengpu_context *ctx = octx(pipe);
    struct opengpu_compute_state *cs = state, **link = &ctx->cs_states;
    if (!cs) return;
    while (*link && *link != cs) link = &(*link)->next;
    if (!*link) { errno = EINVAL; gpu_failed("foreign compute state deletion"); return; }
    if (ctx->cs == cs) { compute_reset(ctx); ctx->cs = NULL; }
    *link = cs->next;
    FREE(cs);
}

static void set_hw_atomic_buffers(struct pipe_context *pipe, unsigned start, unsigned count,
    const struct pipe_shader_buffer *buffers)
{
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_shader_buffer next = {0};
    if (start > 1 || count > 1 - start) goto invalid;
    if (!count) return;
    if (buffers) next = buffers[0];
    if (next.buffer) {
        if (next.buffer->screen != pipe->screen || next.buffer->target != PIPE_BUFFER ||
            (!pipe_opengpu_screen_compute_counter_source(opengpu_screen_gpu(pipe->screen)) &&
             !opengpu_has_native_fragment_buffers(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen)))) ||
            (next.buffer_offset & 3u) || (next.buffer_size & 3u) || !next.buffer_size ||
            next.buffer_offset > next.buffer->width0 ||
            next.buffer_size > next.buffer->width0 - next.buffer_offset) goto invalid;
    } else if (next.buffer_offset || next.buffer_size) goto invalid;
    next.buffer = NULL;
    pipe_resource_reference(&next.buffer, buffers ? buffers[0].buffer : NULL);
    pipe_resource_reference(&ctx->cs_counter.buffer, NULL);
    ctx->cs_counter = next; ctx->cs_counter_error = 0;
    return;
invalid:
    ctx->cs_counter_error = 1; errno = EINVAL; gpu_failed("invalid atomic-counter view");
}

static struct drm_opengpu_compute_uniform_view fragment_view(const struct pipe_shader_buffer *binding)
{
    return (struct drm_opengpu_compute_uniform_view) {
        .handle = pipe_opengpu_resource_handle(opengpu_resource(binding->buffer)->gpu),
        .offset = binding->buffer_offset, .bytes = binding->buffer_size,
    };
}

int opengpu_native_fragment_buffer_sources(struct pipe_context *pipe,
    const struct opengpu_native_fragment_buffer_usage *usage, struct drm_opengpu_native_fragment_resources *out)
{
    if (!pipe || !usage || !out) { errno = EINVAL; return -1; }
    struct opengpu_context *ctx = octx(pipe);
    const unsigned slots = usage->reads | usage->writes;
    const unsigned counters = usage->counter_reads | usage->counter_writes;
    const struct opengpu_image_usage *images = &usage->images;
    const unsigned units = opengpu_image_units(images);
    if ((!slots && !counters && !units) || (slots & ~15u) || (counters & ~255u) ||
        (units & ~15u) || (units & ~images->declared) || (images->writes & ~images->writable) ||
        (images->atomics & ~(images->reads & images->writes)) ||
        (usage->atomics & ~(usage->reads & usage->writes)) ||
        (usage->counter_writes & ~usage->counter_reads)) { errno = EINVAL; return -1; }
    if (check_fragment_buffers(pipe)) return -1;
    struct drm_opengpu_native_fragment_resources resources = {0};
    struct drm_opengpu_native_fragment_buffers *result = &resources.buffers;
    result->readable = usage->reads;
    result->writable = usage->writes;
    struct pipe_opengpu_screen *screen = opengpu_screen_gpu(pipe->screen);
    if ((units && !opengpu_has_native_fragment_images(pipe_opengpu_screen_fd(screen))) ||
        (images->atomics && !pipe_opengpu_screen_compute_image_atomics(screen)) ||
        (images->float_exchange && !pipe_opengpu_screen_compute_image_float_exchange(screen))) {
        errno = EOPNOTSUPP; return -1;
    }
    if (ctx->fs_image_errors & units) { errno = EINVAL; return -1; }
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned bit = 1u << i;
        if (!(units & bit)) continue;
        const struct pipe_image_view *v = &ctx->fs_image_views[i];
        struct drm_opengpu_compute_image_view *view = &resources.images[i];
        if (images->targets[i] == OPENGPU_TEXTURE_BUFFER_TARGET &&
            !pipe_opengpu_screen_compute_buffer_images(screen)) { errno = EOPNOTSUPP; return -1; }
        if (!v->resource || !opengpu_gallium_image_for_shader(view, i+1, v, images->targets[i]) ||
            view->image_format != images->formats[i] ||
            ((images->reads & bit) && !(v->access & PIPE_IMAGE_ACCESS_READ)) ||
            ((images->writes & bit) && !(v->access & PIPE_IMAGE_ACCESS_WRITE))) {
            errno = EINVAL; return -1;
        }
        /* Only retain writes that this shader can issue. Size-only queries
         * keep the view's original access for descriptor validation. */
        if ((images->reads | images->writes) & bit) {
            if (!(images->reads & bit)) view->flags &= ~OPENGPU_COMPUTE_IMAGE_READ;
            if (!(images->writes & bit)) view->flags &= ~OPENGPU_COMPUTE_IMAGE_WRITE;
        }
        view->slot = pipe_opengpu_resource_handle(opengpu_resource(v->resource)->gpu);
        if (!view->slot) { errno = EINVAL; return -1; }
    }
    if (ctx->fs_binding_errors & slots) { errno = EINVAL; return -1; }
    for (unsigned i = 0; i < 4; ++i) {
        if (!(slots & (1u << i))) continue;
        if (!ctx->fs_buffers[i].buffer ||
            ((usage->writes & (1u << i)) && !(ctx->fs_access[i] & OPENGPU_COMPUTE_STORAGE_WRITE))) {
            errno = EINVAL;
            return -1;
        }
        result->storage[i] = fragment_view(&ctx->fs_buffers[i]);
        if (!result->storage[i].handle) { errno = EINVAL; return -1; }
    }
    /* Gallium has one context-wide HW atomic binding. The storage slots
     * above are independent from the compute stage's storage array. */
    if (counters) {
        /* Version 2 checks each index against the actual bound words.
         * A short view must never acquire the declared array's extent. */
        if (ctx->cs_counter_error || !ctx->cs_counter.buffer || ctx->cs_counter.buffer_size > 32 ||
            (!ctx->fragment_buffer_bounds && (counters >> (ctx->cs_counter.buffer_size / 4)))) {
            errno = EINVAL;
            return -1;
        }
        result->counter = fragment_view(&ctx->cs_counter);
        if (!result->counter.handle) { errno = EINVAL; return -1; }
    }
    *out = resources;
    return 0;
}

static void set_shader_buffers(struct pipe_context *pipe, enum pipe_shader_type shader,
    unsigned start, unsigned count, const struct pipe_shader_buffer *buffers,
    unsigned writable_bitmask)
{
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_shader_buffer next[4] = {{0}};
    unsigned access[4] = {0}, j;
    const bool fragment = shader == PIPE_SHADER_FRAGMENT;
    struct pipe_shader_buffer *bound = fragment ? ctx->fs_buffers : ctx->cs_buffers;
    unsigned *grants = fragment ? ctx->fs_access : ctx->cs_access;
    if (shader != PIPE_SHADER_COMPUTE && !fragment) {
        if (!count || !buffers) return;
        errno = ENOTSUP;
        gpu_failed("unsupported shader storage stage");
        return;
    }
    if (start > 4 || count > 4 - start) goto invalid;
    if (fragment && !count) return;
    if (fragment && buffers &&
        !opengpu_has_native_fragment_buffers(pipe_opengpu_screen_fd(opengpu_screen_gpu(pipe->screen)))) {
        ctx->fs_binding_errors |= ((1u << count) - 1u) << start;
        errno = EOPNOTSUPP;
        gpu_failed("fragment storage unavailable");
        return;
    }
    for (j = 0; j < count; j++) {
        struct pipe_opengpu_storage_view view = {0};
        if (buffers) next[j] = buffers[j];
        if (next[j].buffer) {
            if (next[j].buffer->screen != pipe->screen || next[j].buffer->target != PIPE_BUFFER)
                goto invalid;
            /* GEM transport padding never expands the Gallium buffer view. */
            if (next[j].buffer_offset > next[j].buffer->width0 ||
                next[j].buffer_size > next[j].buffer->width0 - next[j].buffer_offset)
                goto invalid;
            access[j] = OPENGPU_COMPUTE_STORAGE_READ |
                ((writable_bitmask & (1u << j)) ? OPENGPU_COMPUTE_STORAGE_WRITE : 0);
            view.resource = opengpu_resource(next[j].buffer)->gpu;
            view.offset = next[j].buffer_offset; view.bytes = next[j].buffer_size;
            view.access = access[j];
        } else if (next[j].buffer_offset || next[j].buffer_size) goto invalid;
        if (fragment) {
            if (next[j].buffer && (!view.bytes || view.bytes > 0x8000000ull || (view.offset & 255u)))
                goto invalid;
        } else if (pipe_opengpu_storage_view_validate(opengpu_screen_gpu(pipe->screen), &view))
            goto invalid;
    }
    /* Acquire all incoming refs before releasing any old slot: cross-slot
     * aliases/reorders may otherwise destroy the only remaining reference. */
    for (j = 0; j < count; j++) {
        struct pipe_resource *resource = next[j].buffer;
        next[j].buffer = NULL;
        pipe_resource_reference(&next[j].buffer, resource);
    }
    for (j = 0; j < count; j++) {
        pipe_resource_reference(&bound[start + j].buffer, NULL);
        bound[start + j] = next[j];
        grants[start + j] = access[j];
    }
    if (fragment) ctx->fs_binding_errors &= ~(((1u << count) - 1u) << start);
    else ctx->cs_binding_error = 0;
    return;
invalid:
    if (fragment)
        ctx->fs_binding_errors |= start < 4 && count <= 4 - start ? ((1u << count) - 1u) << start : 15u;
    else ctx->cs_binding_error = EINVAL;
    errno = EINVAL;
    gpu_failed(fragment ? "invalid fragment storage view" : "invalid exact compute storage view");
}

int opengpu_pipe_set_compute_texel_fetch_bounds(struct pipe_context *pipe, int enable)
{
    if (!pipe) { errno = EINVAL; return -1; }
    if (!enable && octx(pipe)->robust_access) { errno = EPERM; return -1; }
    struct opengpu_context *ctx = octx(pipe);
    if (ctx->cs_gpu) {
        if (pipe_opengpu_set_compute_texel_fetch_bounds(ctx->cs_gpu, enable)) return -1;
    } else if (enable && !pipe_opengpu_screen_compute_texel_fetch_bounds(opengpu_screen_gpu(pipe->screen))) {
        errno = EOPNOTSUPP;
        return -1;
    }
    ctx->cs_texel_fetch_bounds = !!enable;
    return 0;
}

int opengpu_pipe_set_compute_buffer_bounds(struct pipe_context *pipe, int enable)
{
    if (!pipe) { errno = EINVAL; return -1; }
    if (!enable && octx(pipe)->robust_access) { errno = EPERM; return -1; }
    struct opengpu_context *ctx = octx(pipe);
    if (ctx->cs_gpu) {
        if (pipe_opengpu_set_compute_buffer_bounds(ctx->cs_gpu, enable)) return -1;
    } else if (enable && !pipe_opengpu_screen_compute_buffer_bounds(opengpu_screen_gpu(pipe->screen))) {
        errno = EOPNOTSUPP;
        return -1;
    }
    ctx->cs_buffer_bounds = !!enable;
    return 0;
}

static void launch_grid(struct pipe_context *pipe, const struct pipe_grid_info *info)
{
    struct opengpu_context *ctx = octx(pipe);
    struct pipe_opengpu_screen *screen = opengpu_screen_gpu(pipe->screen);
    struct drm_opengpu_compute_fault fault = {0};
    struct pipe_opengpu_storage_view views[4] = {{0}};
    struct pipe_opengpu_uniform_view uniforms[13] = {{0}};
    struct pipe_opengpu_buffer_texture textures[32] = {{0}};
    struct pipe_opengpu_buffer_image images[4] = {{0}};
    struct pipe_opengpu_indirect_source indirect = {0};
    uint32_t items, axis;
    uint64_t product = 1;
    unsigned i, used_constants = 0, buffer_views = 0;
    if (conditional_render_discards(ctx))
        return;
    if (wait_joint_draw(ctx))
        goto fail;
    if (!info || !ctx->cs || ctx->cs_binding_error || ctx->cs_sampler_error ||
        ctx->cs_image_error || info->pc || info->input ||
        info->work_dim > 3) goto invalid;
    const bool checked_textures =
        (ctx->cs->textures.array_units | ctx->cs->textures.mip_units | ctx->cs->textures.multisample_units) != 0;
    const bool checked_resources = checked_textures && pipe_opengpu_screen_compute_checked_texture_resources(screen);
    if (checked_textures && info->indirect &&
        (!checked_resources || !pipe_opengpu_screen_compute_indirect(screen))) goto invalid;
    if(ctx->cs->program.shared_atomics && !pipe_opengpu_screen_compute_shared_atomics(screen)) goto invalid;
    if(ctx->cs->program.storage_atomics && !pipe_opengpu_screen_compute_storage_atomics(screen)) goto invalid;
    if (pipe_opengpu_screen_compute_limits(screen, &items, &axis)) goto fail;
    for (i = 0; i < 3; i++) {
        if (info->grid_base[i] || (info->last_block[i] && info->last_block[i] != info->block[i]) ||
            !info->block[i] || info->block[i] > axis || product > items / info->block[i] ||
            (info->work_dim && i >= info->work_dim && info->block[i] != 1) ||
            (ctx->cs->program.fixed_block[i] && ctx->cs->program.fixed_block[i] != info->block[i]))
            goto invalid;
        product *= info->block[i];
    }
    /* Retain the exact logical source view. Version2 supplies dispatch and
     * GRID_SIZE from one producer-fenced driver snapshot. */
    uint32_t grid[3] = { info->grid[0], info->grid[1], info->grid[2] };
    if (info->indirect) {
        struct pipe_resource *source = info->indirect;
        struct opengpu_resource *ires;
        uint64_t offset = info->indirect_offset, capacity;
        if (source->screen != pipe->screen || source->target != PIPE_BUFFER ||
            (offset & 3u) || offset > source->width0 ||
            sizeof(grid) > source->width0 - offset) goto invalid;
        ires = opengpu_resource(source);
        capacity = pipe_opengpu_resource_size(ires->gpu);
        if (offset > capacity || sizeof(grid) > capacity - offset) goto invalid;
        if (pipe_opengpu_screen_compute_indirect(screen)) {
            indirect.resource = ires->gpu; indirect.binding_bytes = source->width0;
            indirect.offset = offset;
            for (i = 0; i < 3; i++)
                indirect.max_groups[i] = info->work_dim && i >= info->work_dim ? 1 : UINT32_MAX;
        } else {
            uint8_t *imap = pipe_opengpu_resource_map(ires->gpu);
            if (!imap) goto invalid;
            if (ctx->cs_gpu && pipe_opengpu_compute_barrier(ctx->cs_gpu, ctx->fence_timeout_ms))
                goto reset;
            memcpy(grid, imap + (size_t)offset, sizeof(grid));
        }
    }
    for (i = 0; i < 3; i++)
        if (!indirect.resource && info->work_dim && i >= info->work_dim && grid[i] != 1) goto invalid;
    for (i = 0; i < 4; i++) {
        unsigned needed = ((ctx->cs->program.reads | ctx->cs->program.writes) >> i) & 1u;
        if (needed && (!ctx->cs_buffers[i].buffer ||
            ((ctx->cs->program.writes & (1u << i)) &&
             !(ctx->cs_access[i] & OPENGPU_COMPUTE_STORAGE_WRITE)))) goto invalid;
        if (ctx->cs_buffers[i].buffer) {
            views[i].resource = opengpu_resource(ctx->cs_buffers[i].buffer)->gpu;
            views[i].offset = ctx->cs_buffers[i].buffer_offset;
            views[i].bytes = ctx->cs_buffers[i].buffer_size;
            views[i].access = ctx->cs_access[i];
        }
        if (pipe_opengpu_storage_view_validate(screen, &views[i])) goto fail;
    }
    for (i = 0; i < 13; i++) if (ctx->cs->program.constant_bytes[i]) {
        const struct pipe_constant_buffer *cb = &ctx->cs_constants[i];
        /* Only block loads have a bounded GUM1 encoding. Keep defaults
         * complete and submit the actual nonempty block view unchanged. */
        if (!cb->buffer ||
            ((!i || !ctx->cs_buffer_bounds) && cb->buffer_size < ctx->cs->program.constant_bytes[i]) ||
            (ctx->cs_constant_errors & ((1u << i) | (1u << 13)))) goto invalid;
        uniforms[i].resource = opengpu_resource(cb->buffer)->gpu;
        uniforms[i].offset = cb->buffer_offset; uniforms[i].bytes = cb->buffer_size;
        if (pipe_opengpu_uniform_view_validate(screen, &uniforms[i], i)) goto fail;
        used_constants = 1;
    }
    for (i = 0; i < 32; i++) {
        const struct pipe_sampler_view *v = ctx->cs_sampler_views[i];
        const uint32_t bit = UINT32_C(1) << i;
        const bool needed = ctx->cs->program.textures & bit;
        const bool selectable = ctx->cs->textures.array_units & bit;
        if (checked_textures && !needed && !selectable) continue;
        if (needed && !v) goto invalid;
        if (!v) continue;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        if (ctx->cs->textures.multisample_units & bit) {
            if (!capture_compute_multisample(ctx, i, v, &textures[i])) goto invalid;
            continue;
        }
        if (ctx->cs->textures.mip_units & bit) {
            if (!capture_compute_mips(ctx, i, v, &textures[i])) goto invalid;
            continue;
        }
#endif
        if (!pipe_opengpu_screen_compute_buffer_textures(screen)) goto invalid;
        if (!opengpu_gallium_buffer_sampler_init(&textures[i].view, 3 + i, v->texture, v) ||
            ((needed || selectable) && opengpu_buffer_native_kind(textures[i].view.format) !=
                ctx->cs->program.texture_kind[i])) goto invalid;
        textures[i].resource = opengpu_resource(v->texture)->gpu;
        textures[i].binding_bytes = v->texture->width0;
        if (textures[i].binding_bytes > OPENGPU_TEXTURE_VA_STRIDE) {
            struct opengpu_kernarg_va_plan span;
            if (opengpu_texture_va_plan(v->u.buf.offset, v->u.buf.size, i, 4096, &span))
                goto invalid;
            textures[i].binding_offset = v->u.buf.offset;
            textures[i].binding_bytes = v->u.buf.size;
            textures[i].view.levels[0].offset = 0;
        }
        buffer_views = 1;
    }
    for (i = 0; i < 4; i++) {
        const struct pipe_image_view *v = &ctx->cs_image_views[i];
        unsigned read = (ctx->cs->program.image_reads >> i) & 1;
        unsigned write = (ctx->cs->program.image_writes >> i) & 1;
        unsigned needed = read | write | ((ctx->cs->program.image_queries >> i) & 1);
        if (checked_textures && (!checked_resources || !needed)) continue;
        if (needed && !v->resource) goto invalid;
        if (!v->resource) continue;
        if (!pipe_opengpu_screen_compute_image_backings(screen) ||
            !opengpu_gallium_image_init(&images[i].view, 39 + i, v) ||
            (needed && !opengpu_gallium_image_for_shader(&images[i].view,39+i,v,ctx->cs->images.targets[i])) ||
            (needed && images[i].view.image_format != ctx->cs->program.image_format[i]) ||
            (read && !(v->access & PIPE_IMAGE_ACCESS_READ)) ||
            (write && !(v->access & PIPE_IMAGE_ACCESS_WRITE)) ||
            (v->resource->target == PIPE_BUFFER ? v->resource->width0 : opengpu_resource(v->resource)->image.bytes) >
                128u * 1024u * 1024u) goto invalid;
        images[i].resource = opengpu_resource(v->resource)->gpu;
        images[i].binding_bytes = v->resource->target == PIPE_BUFFER ? v->resource->width0 :
            opengpu_resource(v->resource)->image.bytes;
        buffer_views = 1;
    }
    if (!indirect.resource && (!grid[0] || !grid[1] || !grid[2])) return;
    /* HW counters have their own binding and retained original GEM. They
     * never borrow or displace one of the four checked SSBO windows. */
    struct pipe_opengpu_counter_view counter_view = {0};
    unsigned counter_mask = ctx->cs->program.counter_reads | ctx->cs->program.counter_writes;
    if (counter_mask) {
        if (counter_mask != 1 || ctx->cs_counter_error || !ctx->cs_counter.buffer ||
            !pipe_opengpu_screen_compute_counter_source(screen) ||
            (!ctx->cs_buffer_bounds && ctx->cs_counter.buffer_size < ctx->cs->program.counter_bytes)) goto invalid;
        counter_view.resource = opengpu_resource(ctx->cs_counter.buffer)->gpu;
        counter_view.offset = ctx->cs_counter.buffer_offset;
        counter_view.bytes = ctx->cs_counter.buffer_size;
        counter_view.count = MIN2(ctx->cs_counter.buffer_size / 4u, 8u);
    }
    /* Reusing a compute context skips the policy setters below. Reject a
     * lost buffer capability before changing any resource bindings. */
    if (ctx->cs_gpu && ctx->robust_access && !pipe_opengpu_screen_compute_buffer_bounds(screen)) {
        errno = EOPNOTSUPP;
        goto reset;
    }
    if (!ctx->cs_gpu) {
        ctx->cs_gpu = pipe_opengpu_context_create(screen);
        if (!ctx->cs_gpu) goto fail;
        /* Preserve an earlier primary reset before this new VM can fault. */
        cache_reset_status(ctx);
        if (ctx->cs_texel_fetch_bounds && pipe_opengpu_set_compute_texel_fetch_bounds(ctx->cs_gpu, 1))
            goto reset;
        if (ctx->cs_buffer_bounds && pipe_opengpu_set_compute_buffer_bounds(ctx->cs_gpu, 1))
            goto reset;
        if (pipe_opengpu_bind_cs(ctx->cs_gpu, ctx->cs->program.code,
                                ctx->cs->program.words * sizeof(uint32_t))) goto reset;
    }
    if (checked_resources) {
        if (pipe_opengpu_launch_grid_checked_texture_resources(ctx->cs_gpu, grid, info->block, views,
                textures, images, used_constants ? uniforms : NULL, counter_view,
                indirect.resource ? &indirect : NULL, ctx->fence_timeout_ms)) goto reset;
    } else if (checked_textures) {
        if (pipe_opengpu_launch_grid_checked_textures(ctx->cs_gpu, grid, info->block, views,
                textures, ctx->fence_timeout_ms)) goto reset;
    } else if (indirect.resource) {
        if (pipe_opengpu_launch_grid_indirect_resources(ctx->cs_gpu, info->block,
                            views, textures, images, used_constants ? uniforms : NULL,
                            counter_view, indirect, ctx->fence_timeout_ms)) goto reset;
        /* Only the version 2 indirect ioctl with a successful fence gets
         * this marker. CPU-decoded counts take the direct path below. */
        if (ctx->trace_draws)
            fprintf(stderr, "opengpu: complete indirect compute offset=%llu block=%ux%ux%u\n",
                    (unsigned long long)indirect.offset, info->block[0], info->block[1], info->block[2]);
    } else if (counter_mask) {
        if (pipe_opengpu_launch_grid_counter_source_resources(ctx->cs_gpu, grid, info->block,
                            views, textures, images, used_constants ? uniforms : NULL,
                            counter_view, ctx->fence_timeout_ms)) goto reset;
    } else if (buffer_views ? pipe_opengpu_launch_grid_buffers(ctx->cs_gpu, grid, info->block,
                            views, textures, images, used_constants ? uniforms : NULL, ctx->fence_timeout_ms) :
        used_constants ? pipe_opengpu_launch_grid_uniforms(ctx->cs_gpu, grid, info->block,
                            views, uniforms, ctx->fence_timeout_ms) :
                         pipe_opengpu_launch_grid_storage(ctx->cs_gpu, grid, info->block,
                            views, ctx->fence_timeout_ms)) goto reset;
    /* A CPU-decoded indirect command and a zero-sized direct grid must
     * never count as a completed producer submission. */
    if (ctx->trace_draws && !info->indirect && grid[0] && grid[1] && grid[2])
        fprintf(stderr, "opengpu: complete direct compute grid=%ux%ux%u block=%ux%ux%u\n",
                grid[0], grid[1], grid[2], info->block[0], info->block[1], info->block[2]);
    return;
invalid:
    errno = EINVAL;
fail: {
    const int saved = errno;
    char detail[192];
    const char *reason = strerror(saved);
    if (fault.status) {
        snprintf(detail, sizeof(detail), "%s, command %u status %u at device cycle %llu",
                 reason, fault.command_id, fault.status, (unsigned long long)fault.device_cycles);
        reason = detail;
    }
    gpu_failed("compute launch rejected");
    /* Keep one filterable ID and the format Mesa uses for the program label. */
    util_debug_message(&pipe->debug, ERROR, "opengpu: compute launch rejected (%s)", reason);
    errno = saved;
    return;
}
reset: {
    /* The private compute context is released before invoking user code.
     * A missing diagnostic (including older kernels) never replaces EIO. */
    const int saved = errno;
    if (saved == EIO && ctx->cs_gpu &&
        pipe_opengpu_compute_fault(ctx->cs_gpu, &fault))
        fault.status = 0;
    errno = saved;
    compute_reset(ctx);
    goto fail;
}
}

static void context_destroy(struct pipe_context *pipe)
{
    struct opengpu_context *ctx = octx(pipe);
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    pipe->screen->fence_reference(pipe->screen, &ctx->joint_fence, NULL);
    opengpu_native_sample_program_destroy(ctx->sample_program);
    release_joint_programs(ctx);
    while (ctx->joint_captures)
        joint_feedback_remove(ctx, &ctx->joint_captures);
    for (unsigned i = 0; i < ARRAY_SIZE(ctx->joint_targets); i++)
        pipe_so_target_reference(&ctx->joint_targets[i], NULL);
#endif
    FREE(ctx->native_sample_cache);
    unsigned i;

    compute_reset(ctx);
    while (ctx->cs_states) delete_compute_state(pipe, ctx->cs_states);
    /* Final destruction transfers an unresolved private context to the screen
     * instead of losing its pending-write/fence owner with this wrapper. */
    pipe_opengpu_context_destroy(ctx->cs_gpu);
    ctx->cs_gpu = NULL;
    for (i = 0; i < 4; i++) {
        pipe_resource_reference(&ctx->cs_buffers[i].buffer, NULL);
        pipe_resource_reference(&ctx->fs_buffers[i].buffer, NULL);
    }
    pipe_resource_reference(&ctx->cs_counter.buffer, NULL);
    for (i = 0; i < 13; i++) pipe_resource_reference(&ctx->cs_constants[i].buffer, NULL);
    for (unsigned stage = 0; stage < PIPE_SHADER_COMPUTE; stage++) for (i = 0; i < 13; i++)
        pipe_resource_reference(&ctx->native_constants[stage][i].buffer,NULL);
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    for (unsigned stage = 0; stage < ARRAY_SIZE(ctx->joint_views); ++stage)
        for (i = 0; i < ARRAY_SIZE(ctx->joint_views[stage]); ++i)
            pipe_sampler_view_reference(&ctx->joint_views[stage][i], NULL);
#endif
    for (i = 0; i < 32; i++) pipe_sampler_view_reference(&ctx->cs_sampler_views[i],NULL);
    for (i = 0; i < 4; i++) {
        util_copy_image_view(&ctx->cs_image_views[i],NULL);
        util_copy_image_view(&ctx->fs_image_views[i],NULL);
    }
    if (ctx->base.stream_uploader)
        u_upload_destroy(ctx->base.stream_uploader);
    ctx->base.stream_uploader = NULL;
    ctx->base.const_uploader = NULL;
    for (i = 0; i < ARRAY_SIZE(ctx->cbufs); ++i)
        pipe_surface_reference(&ctx->cbufs[i], NULL);
    pipe_surface_reference(&ctx->zsbuf, NULL);
    pipe_sampler_view_reference(&ctx->fs_view, NULL);
    for (i = 0; i < ARRAY_SIZE(ctx->vb); i++) {
        if (!ctx->vb[i].is_user_buffer)
            pipe_resource_reference(&ctx->vb[i].buffer.resource, NULL);
    }
    if (ctx->packed)
        pipe_opengpu_resource_destroy(opengpu_screen_gpu(pipe->screen),
                                      ctx->packed);
    if (ctx->sample_upload)
        pipe_opengpu_resource_destroy(opengpu_screen_gpu(ctx->base.screen),
                                      ctx->sample_upload);
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    while (ctx->queries)
        destroy_query(pipe, ctx->queries);
#endif
    pipe_opengpu_context_destroy(ctx->gpu);
    FREE(ctx);
}

struct pipe_context *opengpu_pipe_context_create(struct pipe_screen *screen,
                                            void *priv, unsigned flags)
{
    struct opengpu_context *ctx;

    ctx = CALLOC_STRUCT(opengpu_context);
    if (!ctx)
        return NULL;
    ctx->base.screen = screen;
    ctx->notify_reset = (flags & PIPE_CONTEXT_LOSE_CONTEXT_ON_RESET) != 0;
    if (ctx->notify_reset && !pipe_opengpu_screen_reset_status(opengpu_screen_gpu(screen))) {
        FREE(ctx);
        errno = EOPNOTSUPP;
        return NULL;
    }
    if (flags & PIPE_CONTEXT_ROBUST_BUFFER_ACCESS) {
        if (opengpu_pipe_set_compute_buffer_bounds(&ctx->base, 1) ||
            opengpu_pipe_set_compute_texel_fetch_bounds(&ctx->base, 1) ||
            opengpu_pipe_set_graphics_uniform_bounds(&ctx->base, 1) ||
            opengpu_pipe_set_vertex_attribute_bounds(&ctx->base, 1) ||
            opengpu_pipe_set_graphics_texel_fetch_bounds(&ctx->base, 1) ||
            opengpu_pipe_set_fragment_buffer_bounds(&ctx->base, 1)) {
            FREE(ctx);
            return NULL;
        }
        ctx->robust_access = true;
    }
    ctx->gpu = pipe_opengpu_context_create(opengpu_screen_gpu(screen));
    if (!ctx->gpu) {
        FREE(ctx);
        return NULL;
    }
    ctx->depth_range_supported = true;
    ctx->fence_timeout_ms = opengpu_fence_timeout_ms();
    ctx->trace_draws = getenv("OPENGPU_TRACE_DRAWS") != NULL &&
                       !strcmp(getenv("OPENGPU_TRACE_DRAWS"), "1");
    {
        struct pipe_opengpu_screen *gpu = opengpu_screen_gpu(screen);
        int saved = errno;
        ctx->native_layout_valid = !pipe_opengpu_screen_native_layout(gpu, &ctx->native_layout);
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        ctx->native_joint_geometry = opengpu_screen_joint_frame_limits(screen) != NULL;
        ctx->joint_textures = opengpu_screen_joint_textures(screen);
        ctx->fragment_textures = opengpu_screen_fragment_textures(screen);
        ctx->vertex_textures = opengpu_screen_vertex_textures(screen);
        const struct opengpu_native_sample_runtime *runtime = opengpu_screen_sample_runtime(screen);
        if (runtime && opengpu_native_sample_context_bootstrap(&ctx->base, runtime)) {
            pipe_opengpu_context_destroy(ctx->gpu);
            FREE(ctx);
            return NULL;
        }
#else
        ctx->native_joint_geometry = pipe_opengpu_screen_joint_geometry(gpu);
#endif
        errno = saved;
    }
    ctx->base.priv = priv;
    ctx->base.destroy = context_destroy;
    ctx->base.draw_vbo = draw_vbo;
    ctx->base.set_debug_callback = u_default_set_debug_callback;
    if (pipe_opengpu_screen_reset_status(opengpu_screen_gpu(screen)))
        ctx->base.get_device_reset_status = get_device_reset_status;
    ctx->base.create_compute_state = create_compute_state;
    ctx->base.bind_compute_state = bind_compute_state;
    ctx->base.delete_compute_state = delete_compute_state;
    ctx->base.set_shader_buffers = set_shader_buffers;
    ctx->base.set_hw_atomic_buffers = set_hw_atomic_buffers;
    ctx->base.launch_grid = launch_grid;
    ctx->base.clear = clear;
    ctx->base.flush = flush;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    ctx->base.fence_server_sync = fence_server_sync;
#endif
    ctx->base.create_blend_state = (void *(*)(struct pipe_context *,
                                              const struct pipe_blend_state *))
        create_blend;
    ctx->base.bind_blend_state = bind_blend;
    ctx->base.delete_blend_state = delete_state;
    ctx->base.create_rasterizer_state = create_rast;
    ctx->base.bind_rasterizer_state = bind_rast;
    ctx->base.delete_rasterizer_state = delete_state;
    ctx->base.create_depth_stencil_alpha_state = create_dsa;
    ctx->base.bind_depth_stencil_alpha_state = bind_dsa;
    ctx->base.delete_depth_stencil_alpha_state = delete_state;
    ctx->base.create_fs_state = create_fs_state;
    ctx->base.bind_fs_state = bind_fs_state;
    ctx->base.delete_fs_state = delete_shader;
    ctx->base.create_vs_state = create_vs_state;
    ctx->base.bind_vs_state = bind_vs_state;
    ctx->base.delete_vs_state = delete_shader;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    ctx->joint_sample_mask = ~0u;
    if (ctx->native_joint_geometry) {
        ctx->joint_patch_vertices = 3;
        ctx->base.create_tcs_state = create_joint_tcs;
        ctx->base.bind_tcs_state = bind_joint_tcs;
        ctx->base.delete_tcs_state = delete_joint_shader;
        ctx->base.create_tes_state = create_joint_tes;
        ctx->base.bind_tes_state = bind_joint_tes;
        ctx->base.delete_tes_state = delete_joint_shader;
        ctx->base.create_gs_state = create_joint_gs;
        ctx->base.bind_gs_state = bind_joint_gs;
        ctx->base.delete_gs_state = delete_joint_shader;
        ctx->base.set_patch_vertices = set_joint_patch_vertices;
        if (opengpu_screen_joint_advanced_blend(screen))
            ctx->base.texture_barrier = joint_texture_barrier;
        if (opengpu_screen_joint_feedback(screen)) {
            ctx->base.create_stream_output_target = create_joint_feedback_target;
            ctx->base.stream_output_target_destroy = destroy_joint_feedback_target;
            ctx->base.set_stream_output_targets = set_joint_feedback_targets;
            ctx->base.stream_output_target_offset = joint_feedback_target_offset;
        }
    }
#endif
    ctx->base.create_vertex_elements_state = create_ve;
    ctx->base.bind_vertex_elements_state = bind_ve;
    ctx->base.delete_vertex_elements_state = delete_state;
    ctx->base.set_vertex_buffers = set_vertex_buffers;
    ctx->base.create_surface = create_surface;
    ctx->base.surface_destroy = surface_destroy;
    ctx->base.set_framebuffer_state = set_framebuffer;
    ctx->base.set_viewport_states = set_viewport_states;
    ctx->base.set_scissor_states = set_scissor_states;
    ctx->base.set_blend_color = set_blend_color;
    ctx->base.set_stencil_ref = set_stencil_ref;
    ctx->base.set_sample_mask = set_sample_mask;
    ctx->base.create_query = create_query;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    ctx->base.begin_query = begin_query;
    ctx->base.end_query = end_query;
    ctx->base.get_query_result = get_query_result;
    ctx->base.destroy_query = destroy_query;
    ctx->base.render_condition = render_condition;
#endif
    ctx->base.set_active_query_state = set_active_query_state;
    ctx->base.set_clip_state = set_clip_state;
    ctx->base.set_polygon_stipple = set_polygon_stipple;
    ctx->base.set_constant_buffer = set_constant_buffer;
    ctx->base.set_inlinable_constants = set_inlinable_constants;
    ctx->base.create_sampler_view = create_sampler_view;
    ctx->base.sampler_view_destroy = sampler_view_destroy;
    ctx->base.create_sampler_state = create_sampler_state;
    ctx->base.bind_sampler_states = bind_sampler_states;
    ctx->base.delete_sampler_state = delete_state;
    ctx->base.set_sampler_views = set_sampler_views;
    ctx->base.set_shader_images = set_shader_images;
    ctx->base.buffer_map = buffer_map;
    ctx->base.buffer_unmap = buffer_unmap;
    ctx->base.texture_map = buffer_map;
    ctx->base.texture_unmap = buffer_unmap;
    ctx->base.buffer_subdata = u_default_buffer_subdata;
    ctx->base.texture_subdata = u_default_texture_subdata;
    ctx->base.transfer_flush_region = u_default_transfer_flush_region;
    ctx->base.flush_resource = flush_resource;
    ctx->base.resource_copy_region = resource_copy_region;
    ctx->base.blit = blit;
    ctx->base.clear_render_target = clear_render_target;
    ctx->base.clear_depth_stencil = clear_depth_stencil;
    ctx->base.clear_buffer = u_default_clear_buffer;
    ctx->base.memory_barrier = memory_barrier;
    ctx->base.stream_uploader = u_upload_create_default(&ctx->base);
    ctx->base.const_uploader = ctx->base.stream_uploader;
    ctx->rast.front_ccw = 1;
    return &ctx->base;
}
