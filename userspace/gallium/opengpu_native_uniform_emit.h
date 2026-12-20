/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_UNIFORM_EMIT_H
#define OPENGPU_NATIVE_UNIFORM_EMIT_H
#include <stdbool.h>
#include <stdint.h>
#include "opengpu_native_fragment_v2.h"
#include "opengpu_image_usage.h"
#include "opengpu_six_stage_texture_abi.h"
/* Native SoA layout. Vertex point size adds one output array in ABI v2. */
struct opengpu_native_uniform_layout {
    unsigned stage; /* 0 vertex, 1 fragment */
    unsigned capacity, attributes, varyings, colors;
    bool point_size;
};
static inline uint64_t opengpu_native_uniform_vertex_bytes(const struct opengpu_native_uniform_layout *layout)
{
    return (7u + 4u * layout->attributes + 4u * layout->varyings + layout->point_size)
        * (uint64_t)layout->capacity * sizeof(uint32_t);
}
struct opengpu_native_sampler_bindings {
    uint32_t used, required, shadows, multisample;
    uint8_t targets[OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE];
};
struct opengpu_native_uniform_program {
    uint32_t code[512];
    unsigned words, constant_bytes[13]; /* default, then logical UBOs 0..11 */
    uint64_t varying_mask; /* VS written components; FS actually read components */
    unsigned color_mask;
    struct opengpu_native_sampler_bindings samplers;
};
/* Straight-line raw MOV and unsigned word ALU. Unsupported shapes fail without
 * changing *out; this entry point neither advertises nor enables an API. */
int opengpu_native_uniform_emit(const void *tokens,
    const struct opengpu_native_uniform_layout *layout,
    struct opengpu_native_uniform_program *out);
/* Infer the native v1 interface from actual TGSI declarations, then emit.
 * Capacity must come from verified native layout discovery. Failure changes
 * neither output; no fixed one-attribute/one-varying layout is assumed. */
int opengpu_native_uniform_compile(const void *tokens, unsigned stage,
    unsigned capacity, struct opengpu_native_uniform_layout *layout,
    struct opengpu_native_uniform_program *program);
int opengpu_native_vertex_uniform_compile_direct_textures(const void *tokens, unsigned capacity,
    struct opengpu_native_uniform_layout *layout, struct opengpu_native_uniform_program *program);
int opengpu_native_vertex_uniform_emit_direct_textures(const void *tokens,
    const struct opengpu_native_uniform_layout *layout, struct opengpu_native_uniform_program *program);
/* Explicit VS-to-GS path with FP32 add in the native vertex SoA layout. */
int opengpu_native_vertex_geometry_compile(const void *tokens, unsigned token_words,
    unsigned capacity, struct opengpu_native_uniform_layout *layout,
    struct opengpu_native_uniform_program *program);
/* Independent FS8/9 entry; old VS/FS1 API and word streams are unchanged. */
int opengpu_native_fragment_uniform_compile_v2(const void *tokens,unsigned token_words,
    const struct opengpu_native_fragment_reflection_v2 *,const struct opengpu_native_fragment_config_v2 *,
    struct opengpu_native_fragment_program_v2 *);
/* Private GIR2 compiler entry. Masks describe statically named native
 * slots, not a grant to access an unbound or out-of-range view. */
struct opengpu_native_fragment_buffer_usage {
    uint32_t reads, writes, atomics;
    uint32_t counter_reads, counter_writes;
    struct opengpu_image_usage images;
};
/* In-memory ordinary ABI4/6/8 with checked uniforms and the full 128/16/4
 * layout. Keep the GSS3 program opt-in outside the serialized FS formats. */
struct opengpu_native_ordinary_fragment {
    struct opengpu_native_fragment_program_v2 program;
    uint64_t sample_varyings, center_varyings;
    uint64_t linear_mask;
    unsigned interpolation_version;
    unsigned advanced_blend_modes;
    struct opengpu_native_sampler_bindings samplers;
    struct opengpu_native_fragment_buffer_usage buffers;
};
int opengpu_native_fragment_uniform_compile_buffers(const void *tokens,unsigned token_words,unsigned version,
    bool fragment_interpolation,uint64_t center_inputs,struct opengpu_native_ordinary_fragment *);
int opengpu_native_fragment_uniform_compile_ordinary(const void *tokens,unsigned token_words,unsigned version,
    bool fragment_interpolation,uint64_t center_inputs,struct opengpu_native_ordinary_fragment *);
struct opengpu_native_tess_texture_link;
int opengpu_native_fragment_uniform_compile_direct_textures(const void *tokens,unsigned token_words,
    unsigned version,bool fragment_interpolation,uint64_t center_inputs,
    const struct opengpu_native_tess_texture_link *,struct opengpu_native_ordinary_fragment *);
#endif
