/* SPDX-License-Identifier: MIT */
/* Native graphics uniform loads retain the existing GUR1/GUB1 checked service.
 * SoA input/output access stays inside the native stage's private payload. */
#include "opengpu_native_tess_uniform_emit.h"
#include "opengpu_native_uniform_emit.h"
#include "opengpu_native_fragment_emit_internal.h"
#include "opengpu_native_texture_tgsi.h"
#include "opengpu_buffer_tgsi.h"
#include "opengpu_image_tgsi.h"
#include "opengpu_native_advanced_blend_abi.h"
#include "opengpu_native_sample_transport_features.h"
#include "opengpu_typed_fragment_state_abi.h"
#include "opengpu_uniform_abi.h"
#include "pipe/p_defines.h"
#include "tgsi/tgsi_parse.h"
#include <limits.h>
#include <string.h>

enum fragment_interpolation_mode {
    interpolation_center = 0,
    interpolation_centroid = 1,
    interpolation_sample = 2,
    interpolation_offset = 3,
};
enum { SAMPLER_ADDRESS_VECTOR = 31 };
enum { native_token_limit = 4096 };

enum { fragment_keep_register = 1 };

struct build {
    struct opengpu_native_uniform_program p;
    struct opengpu_native_uniform_layout layout;
    struct opengpu_native_fragment_metadata_v2 *v2;
    const struct opengpu_native_tess_texture_link *texture;
    uint32_t samplers;
    struct opengpu_checked_texture_views texture_views;
    uint64_t sample_varyings, sampled_centroid_varyings;
    uint64_t default_varyings, explicit_centroid_varyings, center_inputs;
    uint64_t linear_mask;
    unsigned interpolation_version;
    bool geometry_vertex, tessellation_vertex, geometry_pixel_mask, fragment_interpolation, discards;
    bool force_joint_sample_interpolation, ordinary_screen_linear;
    unsigned input_kind[32], output_kind[32], system_decl[32], system_array[32][4], system_kind[32];
    unsigned depth, sample_mask;
    bool broadcast_color;
    bool fragment_buffers;
    unsigned storage_declared, counters_declared;
    struct opengpu_native_fragment_buffer_usage usage;
    uint32_t address_decl;
    bool sampler_address_defined;
    bool direct_textures, scalar_x10_valid;
    uint32_t scalar_x10;
    unsigned uniform_address, uniform_selector;
    unsigned temp_decl[32], temp[32][4], next;
    const struct tgsi_parse_context *cursor;
    unsigned constants[13], first[13], last[13];
    unsigned input[32][4], output[32][4], input_decl[32], output_decl[32], written[32];
    uint32_t immediate[16][4];
    unsigned immediates, position, point_size_output;
    int64_t payload_offset, output_offset;
    unsigned immediate_sample_op;
    struct tgsi_src_register immediate_coords;
    int failed;
};
static void word(struct build *b, uint32_t v)
{ if (b->p.words == 512) b->failed = 1; else b->p.code[b->p.words++] = v; }
static uint32_t vec(unsigned fn, unsigned f3, unsigned rd, unsigned a, unsigned z)
{ return fn << 26 | 1u << 25 | z << 20 | a << 15 | f3 << 12 | rd << 7 | 0x57u; }
static void copy(struct build *b, unsigned to, unsigned from)
{ word(b, vec(0, 4, to, 0, from)); }
static void scalar(struct build *b, unsigned reg, uint32_t value)
{
    /* This straight-line emitter writes x10 only here. Track every write,
     * including indirect uniform bounds, so adjacent vector components
     * can share the same literal without reloading its upper/lower bits. */
    if (b->direct_textures && reg == 10) {
        if (b->scalar_x10_valid && b->scalar_x10 == value)
            return;
        b->scalar_x10 = value;
        b->scalar_x10_valid = true;
    }
    uint32_t high = (value + 0x800u) & 0xfffff000u, low = value & 4095;
    if (high) word(b, high | reg << 7 | 0x37u);
    if (low || !high) word(b, low << 20 | (high ? reg : 0) << 15 | reg << 7 | 0x13u);
}
static void splat(struct build *b, unsigned to, uint32_t value)
{
    /* vmv.v.i sign-extends five bits. Image RMW sequences repeatedly
     * stage unit numbers, zeroes and small operands. Keep those in one
     * word without touching the scalar scratch register. */
    if ((b->direct_textures || b->usage.images.declared) &&
        (value <= 15u || value >= 0xfffffff0u))
        word(b, vec(0x17, 3, to, value & 31u, 0));
    else {
        scalar(b, 10, value);
        word(b, vec(0x17, 4, to, 10, 0));
    }
}
static void custom1_vector(struct build *b, unsigned function, unsigned field, unsigned destination,
    unsigned left, unsigned right)
{
    word(b, function << 26 | 1u << 25 | right << 20 | left << 15 | field << 12 | destination << 7 | 0x2bu);
}
static void interpolate(struct build *b, unsigned mode, unsigned component, unsigned to, unsigned location)
{
    splat(b,to,component);
    custom1_vector(b,34,mode,to,to,location);
    b->interpolation_version=OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_PROGRAM_VERSION;
}
static void address(struct build *b, unsigned array, unsigned reg)
{
    uint32_t offset = array * b->layout.capacity * 4u;
    /* Keep the input and output cursors separate for ordinary texture
     * programs. A vertex MOV can cross the whole payload on every store
     * while both streams advance by just one component at a time. */
    int64_t *cursor = reg == 6 ? &b->payload_offset : &b->output_offset;
    const int64_t previous = *cursor;
    const int64_t delta = (int64_t)offset - previous;
    *cursor = offset;
    if (previous >= 0 && delta >= -2048 && delta <= 2047) {
        if (delta)
            word(b, ((uint32_t)delta & 0xfffu) << 20 | reg << 15 | reg << 7 | 0x13u);
        return;
    }
    /* Keep the validator's bounded x1/warp-relative pointer provenance.
     * LUI is a data value, never an ordinary-memory address authority. */
    if (offset <= 4088) {
        unsigned step = offset > 2044 ? 2044 : offset;
        word(b, step << 20 | 7u << 15 | reg << 7 | 0x13u);
        if (offset > step) word(b, (offset-step) << 20 | reg << 15 | reg << 7 | 0x13u);
    } else {
        scalar(b, reg, array);
        word(b, 1u << 25 | reg << 20 | 5u << 15 | reg << 7 | 0x33u);
        word(b, reg << 20 | 7u << 15 | reg << 7 | 0x33u);
    }
}
static void load(struct build *b, unsigned to, unsigned array)
{ address(b, array, 6); word(b, 1u << 25 | 6u << 15 | 6u << 12 | to << 7 | 7u); }
static void store(struct build *b, unsigned from, unsigned array)
{
    const unsigned reg = b->direct_textures ? 14 : 6;
    address(b, array, reg);
    word(b, 1u << 25 | reg << 15 | 6u << 12 | from << 7 | 0x27u);
}

struct comparison {
    unsigned function, format;
    bool swap;
};

static struct comparison compare_opcode(unsigned op)
{
    switch (op) {
    case TGSI_OPCODE_USEQ: return (struct comparison){0x18, 0, false};
    case TGSI_OPCODE_USNE: return (struct comparison){0x19, 0, false};
    case TGSI_OPCODE_USLT: return (struct comparison){0x1a, 0, false};
    case TGSI_OPCODE_USGE: return (struct comparison){0x1c, 0, true};
    case TGSI_OPCODE_ISLT: return (struct comparison){0x1b, 0, false};
    case TGSI_OPCODE_ISGE: return (struct comparison){0x1d, 0, true};
    case TGSI_OPCODE_SGE: return (struct comparison){0x1d, 0, true};
    case TGSI_OPCODE_FSEQ: return (struct comparison){0x18, 1, false};
    case TGSI_OPCODE_FSNE: return (struct comparison){0x1c, 1, false};
    case TGSI_OPCODE_FSLT: return (struct comparison){0x1b, 1, false};
    case TGSI_OPCODE_FSGE: return (struct comparison){0x19, 1, true};
    default: return (struct comparison){0};
    }
}

static void compare_mask(struct build *b, struct comparison compare, unsigned left, unsigned right)
{
    word(b, vec(compare.function, compare.format, 0, compare.swap ? left : right, compare.swap ? right : left));
}

static void merge_mask(struct build *b, unsigned to, unsigned selected, unsigned other)
{
    word(b, vec(0x17, 0, to, selected, other) & ~(1u << 25));
}

static bool uniform_indirect_index(const struct tgsi_ind_register *index)
{
    return index->File == TGSI_FILE_ADDRESS && index->Index == 0 &&
        !index->Swizzle && !index->ArrayID;
}

static int sources(unsigned op, bool v2, bool fragment_interpolation, bool ordinary_fragment)
{
    if (ordinary_fragment) {
        if (op == TGSI_OPCODE_KILL) return 0;
        if (op == TGSI_OPCODE_KILL_IF) return 1;
        if (op == TGSI_OPCODE_DDX || op == TGSI_OPCODE_DDY ||
            op == TGSI_OPCODE_DDX_FINE || op == TGSI_OPCODE_DDY_FINE) return 1;
        if (op == TGSI_OPCODE_IABS || op == TGSI_OPCODE_ISSG) return 1;
    }
    if (compare_opcode(op).function) return 2;
    switch (op) {
    case TGSI_OPCODE_END: return 0;
    case TGSI_OPCODE_MOV: case TGSI_OPCODE_INEG: return 1;
    case TGSI_OPCODE_U2F: case TGSI_OPCODE_I2F:
    case TGSI_OPCODE_F2U: case TGSI_OPCODE_F2I: return 1;
    case TGSI_OPCODE_INTERP_CENTROID: return v2 ? 1 : -1;
    case TGSI_OPCODE_INTERP_SAMPLE: case TGSI_OPCODE_INTERP_OFFSET:
        return fragment_interpolation ? 2 : -1;
    case TGSI_OPCODE_ADD: case TGSI_OPCODE_MUL: case TGSI_OPCODE_MAX: return 2;
    case TGSI_OPCODE_UCMP: case TGSI_OPCODE_MAD: case TGSI_OPCODE_FMA: return 3;
    case TGSI_OPCODE_UADD: case TGSI_OPCODE_UMUL: case TGSI_OPCODE_XOR:
    case TGSI_OPCODE_UMIN: case TGSI_OPCODE_IMIN: case TGSI_OPCODE_UMAX: case TGSI_OPCODE_IMAX:
    case TGSI_OPCODE_IMUL_HI: case TGSI_OPCODE_UMUL_HI:
    case TGSI_OPCODE_AND: case TGSI_OPCODE_OR: case TGSI_OPCODE_SHL: case TGSI_OPCODE_USHR: return 2;
    case TGSI_OPCODE_ISHR: return v2 ? 2 : -1;
    default: return -1;
    }
}
static bool exact_fragment_operation(unsigned op)
{
    switch (op) {
    case TGSI_OPCODE_MOV:
    case TGSI_OPCODE_ADD:
    case TGSI_OPCODE_MUL:
    case TGSI_OPCODE_MAD:
    case TGSI_OPCODE_FMA:
        return true;
    default:
        return false;
    }
}

static bool precise_fragment_operation(unsigned op)
{
    /* Mesa propagates precise through the integer producers of
     * uintBitsToFloat. These RVV operations preserve all 32 bits.
     * Keep the saturation and floating source modifier rules separate. */
    switch (op) {
    case TGSI_OPCODE_UADD: case TGSI_OPCODE_UMUL:
    case TGSI_OPCODE_AND: case TGSI_OPCODE_OR: case TGSI_OPCODE_XOR:
    case TGSI_OPCODE_SHL: case TGSI_OPCODE_USHR: case TGSI_OPCODE_ISHR:
        return true;
    default:
        return exact_fragment_operation(op);
    }
}

static bool float_source_modifiers(unsigned op)
{
    switch (op) {
    case TGSI_OPCODE_MOV:
    case TGSI_OPCODE_ADD: case TGSI_OPCODE_MUL: case TGSI_OPCODE_MAX:
    case TGSI_OPCODE_MAD: case TGSI_OPCODE_FMA:
    case TGSI_OPCODE_FSEQ: case TGSI_OPCODE_FSNE: case TGSI_OPCODE_FSLT: case TGSI_OPCODE_FSGE:
    case TGSI_OPCODE_F2U: case TGSI_OPCODE_F2I:
        return true;
    default:
        return false;
    }
}
static enum pipe_texture_target direct_sampler_target(unsigned target)
{
    switch (target) {
    case TGSI_TEXTURE_1D: case TGSI_TEXTURE_SHADOW1D: return PIPE_TEXTURE_1D;
    case TGSI_TEXTURE_1D_ARRAY: case TGSI_TEXTURE_SHADOW1D_ARRAY: return PIPE_TEXTURE_1D_ARRAY;
    case TGSI_TEXTURE_2D: case TGSI_TEXTURE_SHADOW2D: case TGSI_TEXTURE_2D_MSAA: return PIPE_TEXTURE_2D;
    case TGSI_TEXTURE_2D_ARRAY: case TGSI_TEXTURE_SHADOW2D_ARRAY:
    case TGSI_TEXTURE_2D_ARRAY_MSAA: return PIPE_TEXTURE_2D_ARRAY;
    case TGSI_TEXTURE_CUBE: case TGSI_TEXTURE_SHADOWCUBE: return PIPE_TEXTURE_CUBE;
    case TGSI_TEXTURE_CUBE_ARRAY: case TGSI_TEXTURE_SHADOWCUBE_ARRAY: return PIPE_TEXTURE_CUBE_ARRAY;
    case TGSI_TEXTURE_3D: return PIPE_TEXTURE_3D;
    case TGSI_TEXTURE_BUFFER: return PIPE_BUFFER;
    default: return PIPE_MAX_TEXTURE_TYPES;
    }
}

static bool shader_bias_target(unsigned opcode, unsigned target)
{
    if (opcode == TGSI_OPCODE_TXB2)
        return target == TGSI_TEXTURE_SHADOWCUBE;
    switch (target) {
    case TGSI_TEXTURE_1D:
    case TGSI_TEXTURE_SHADOW1D:
    case TGSI_TEXTURE_1D_ARRAY:
    case TGSI_TEXTURE_SHADOW1D_ARRAY:
    case TGSI_TEXTURE_2D:
    case TGSI_TEXTURE_SHADOW2D:
    case TGSI_TEXTURE_2D_ARRAY:
    case TGSI_TEXTURE_3D:
    case TGSI_TEXTURE_CUBE:
        return true;
    default:
        return false;
    }
}

/* Count and validate every optional token before calling Mesa's real parser. */
static int packets_mode(const struct tgsi_token *t, unsigned stage, bool v2,
    bool checked_texture,bool fragment_interpolation,bool ordinary_fragment, bool *broadcast_color, bool buffers)
{
    bool color_property = false;
    struct tgsi_header h; struct tgsi_processor p;
    memcpy(&h, t, 4); memcpy(&p, t + 1, 4);
    if (h.HeaderSize != 2 || !h.BodySize || h.BodySize > native_token_limit || p.Padding ||
        p.Processor != (stage ? PIPE_SHADER_FRAGMENT : PIPE_SHADER_VERTEX)) return -1;
    for (unsigned pos = 2, end = 2 + h.BodySize; pos < end;) {
        struct tgsi_token token; memcpy(&token, t + pos, 4);
        unsigned n = token.NrTokens;
        if (token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
            struct tgsi_declaration d; memcpy(&d, t + pos, 4);
            const bool system_value = d.File == TGSI_FILE_SYSTEM_VALUE && (v2 || !stage);
            const bool sampler_view = checked_texture && d.File == TGSI_FILE_SAMPLER_VIEW;
            const bool sampler = checked_texture && d.File == TGSI_FILE_SAMPLER;
            const bool address = d.File == TGSI_FILE_ADDRESS;
            const bool image = buffers && d.File == TGSI_FILE_IMAGE;
            if ((v2&&d.Local) || d.Array || d.Atomic || d.Padding || d.MemType ||
                n != 2u + d.Dimension + d.Semantic + d.Interpolate + sampler_view + image) return -1;
            if (image || (buffers && (d.File == TGSI_FILE_BUFFER || d.File == TGSI_FILE_HW_ATOMIC))) {
                if (d.Semantic || d.Interpolate || d.Dimension != (d.File == TGSI_FILE_HW_ATOMIC) ||
                    n > end - pos) return -1;
                if (d.Dimension) {
                    struct tgsi_declaration_dimension dim;
                    memcpy(&dim, t + pos + 2, 4);
                    if (dim.Padding || dim.Index2D) return -1;
                }
            } else if (d.File == TGSI_FILE_CONSTANT) {
                struct tgsi_declaration_dimension dim;
                if (!d.Dimension || d.Semantic || d.Interpolate || n > end - pos) return -1;
                memcpy(&dim, t + pos + 2, 4); if (dim.Padding || dim.Index2D > 12) return -1;
            } else if (d.Dimension || (d.Interpolate && (d.File != TGSI_FILE_INPUT || !stage)) ||
                (d.File != TGSI_FILE_INPUT && d.File != TGSI_FILE_OUTPUT &&
                 d.File != TGSI_FILE_TEMPORARY && !system_value && !sampler && !sampler_view && !address)) return -1;
        } else if (token.Type == TGSI_TOKEN_TYPE_IMMEDIATE) {
            struct tgsi_immediate i; memcpy(&i, t + pos, 4); n = i.NrTokens;
            if (n != 5 || i.Padding || (i.DataType != TGSI_IMM_UINT32 &&
                i.DataType != TGSI_IMM_INT32 && i.DataType != TGSI_IMM_FLOAT32)) return -1;
        } else if (token.Type == TGSI_TOKEN_TYPE_PROPERTY) {
            struct tgsi_property v; memcpy(&v, t + pos, 4);
            if(v.NrTokens!=2||v.Padding)return -1;
            if(v2){
                if (v.PropertyName == TGSI_PROPERTY_FS_COLOR0_WRITES_ALL_CBUFS) {
                    uint32_t value;
                    if (!broadcast_color || color_property || n > end - pos)
                        return -1;
                    memcpy(&value, t + pos + 1, sizeof(value));
                    if (value > 1)
                        return -1;
                    *broadcast_color = value;
                    color_property = true;
                } else if(v.PropertyName!=TGSI_PROPERTY_FS_COORD_ORIGIN&&v.PropertyName!=TGSI_PROPERTY_FS_COORD_PIXEL_CENTER&&
                    v.PropertyName!=TGSI_PROPERTY_FS_BLEND_EQUATION_ADVANCED)return -1;
            }else if(stage||v.PropertyName!=TGSI_PROPERTY_NEXT_SHADER)return -1;
        } else if (token.Type == TGSI_TOKEN_TYPE_INSTRUCTION) {
            struct tgsi_instruction i;
            memcpy(&i, t + pos, 4);
            /* TXD carries both gradients explicitly, including in VS. */
            const bool gradients = i.Opcode == TGSI_OPCODE_TXD && checked_texture;
            const bool bias = i.Opcode == TGSI_OPCODE_TXB || i.Opcode == TGSI_OPCODE_TXB2;
            const unsigned texture_opcode = gradients || bias ? TGSI_OPCODE_TEX : i.Opcode;
            const bool texture = i.Texture && checked_texture && opengpu_checked_texture_function(texture_opcode);
            const bool conditional_discard = i.Opcode == TGSI_OPCODE_KILL_IF;
            const bool no_destination = i.Opcode == TGSI_OPCODE_END || i.Opcode == TGSI_OPCODE_KILL || conditional_discard;
            const bool saturate = ordinary_fragment &&
                (exact_fragment_operation(i.Opcode) || i.Opcode == TGSI_OPCODE_MAX);
            const int atomic = opengpu_storage_atomic_operation(i.Opcode);
            const bool memory = buffers && (atomic >= 0 || i.Opcode == TGSI_OPCODE_LOAD ||
                i.Opcode == TGSI_OPCODE_STORE || i.Opcode == TGSI_OPCODE_RESQ);
            if (memory && (i.Texture || (atomic >= 0 && !i.Memory))) return -1;
            int count = memory ? (i.Opcode == TGSI_OPCODE_RESQ ? 1 : atomic < 0 ? 2 : atomic == 9 ? 4 : 3) :
                texture ? (gradients ? 4 : i.Opcode == TGSI_OPCODE_TXB2 ? 3 :
                (int)opengpu_checked_texture_sources(i.Opcode)) :
                i.Opcode == TGSI_OPCODE_UARL || (checked_texture && i.Opcode == TGSI_OPCODE_RCP) ? 1 :
                sources(i.Opcode, v2, fragment_interpolation, ordinary_fragment);
            n = i.NrTokens + 1;
            if (count < 0 || (bias && (!stage || !texture)) ||
                i.NumSrcRegs != (unsigned)count || i.NumDstRegs != !no_destination ||
                (i.Precise && v2 && !precise_fragment_operation(i.Opcode)) ||
                (i.Saturate && !saturate) || i.Label || (i.Texture && !texture) ||
                (i.Memory && !memory) || i.Padding || n > end - pos) {
                return -1;
            }
            unsigned q = pos + 1;
            if (i.Memory && q++ >= pos + n) return -1;
            if (texture) {
                struct tgsi_instruction_texture detail;
                if (q >= pos + n)
                    return -1;
                memcpy(&detail, t + q++, 4);
                if ((bias && !shader_bias_target(i.Opcode, detail.Texture)) ||
                    !opengpu_checked_texture_token(texture_opcode, &detail) ||
                    !opengpu_checked_texture_offsets(t + q, pos + n - q, detail.NumOffsets))
                    return -1;
                q += detail.NumOffsets;
            }
            if (i.NumDstRegs) {
                struct tgsi_dst_register d; if (q >= pos + n) return -1;
                memcpy(&d, t + q++, 4); if (d.Indirect || d.Dimension || d.Padding) return -1;
            }
            for (unsigned k = 0; k < i.NumSrcRegs; k++) {
                struct tgsi_src_register s; if (q >= pos + n) return -1;
                memcpy(&s, t + q++, 4);
                if ((s.Absolute || s.Negate) && !conditional_discard && !float_source_modifiers(i.Opcode))
                    return -1;
                if (s.Indirect) {
                    struct tgsi_ind_register index;
                    const bool sampler = texture && k + 1 == i.NumSrcRegs && s.File == TGSI_FILE_SAMPLER;
                    if (q >= pos + n)
                        return -1;
                    memcpy(&index, t + q++, 4);
                    if (sampler ? !opengpu_checked_sampler_indirect(&index) :
                        (s.File != TGSI_FILE_CONSTANT || !uniform_indirect_index(&index))) return -1;
                }
                if (memory && !k && i.Opcode != TGSI_OPCODE_STORE && s.File == TGSI_FILE_HW_ATOMIC) {
                    struct tgsi_dimension d;
                    if (!s.Dimension || q >= pos + n) return -1;
                    memcpy(&d, t + q++, 4);
                    if (d.Indirect || d.Dimension || d.Padding || d.Index) return -1;
                } else if (s.File == TGSI_FILE_CONSTANT) {
                    struct tgsi_dimension d; if (!s.Dimension || q >= pos + n) return -1;
                    memcpy(&d, t + q++, 4); if (d.Indirect || d.Dimension || d.Padding || d.Index < 0 || d.Index > 12) return -1;
                } else if (s.Dimension) return -1;
            }
            if (q != pos + n) return -1;
        } else return -1;
        if (!n || n > end - pos) return -1;
        pos += n;
    }
    return 0;
}
static int declaration_v2(struct build *b,const struct tgsi_full_declaration *d)
{
    unsigned first=d->Range.First,last=d->Range.Last,name=d->Semantic.Name,mask=d->Declaration.UsageMask;
    const bool ordinary_sample=b->v2->abi_version==OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE;
    const bool ordinary_pixel=b->v2->abi_version==OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD;
    const bool joint_sample_interpolation=b->v2->abi_version==7&&b->fragment_interpolation;
    const bool sample_inputs=ordinary_sample||b->v2->abi_version==7||b->v2->abi_version==9;
    if(!d->Declaration.Semantic||last>=32||first>last||!mask||d->Semantic.StreamX||d->Semantic.StreamY||
       d->Semantic.StreamZ||d->Semantic.StreamW)return -1;
    for(unsigned i=first;i<=last;i++){
        unsigned index=d->Semantic.Index+i-first,arrays[4]={0};
        unsigned *decl=d->Declaration.File==TGSI_FILE_SYSTEM_VALUE?b->system_decl:
            d->Declaration.File==TGSI_FILE_OUTPUT?b->output_decl:b->input_decl;
        unsigned (*mapping)[4]=d->Declaration.File==TGSI_FILE_SYSTEM_VALUE?b->system_array:
            d->Declaration.File==TGSI_FILE_OUTPUT?b->output:b->input;
        if(decl[i])return -1;
        if(d->Declaration.File==TGSI_FILE_OUTPUT){
            unsigned array=b->v2->input_arrays;
            if(name==TGSI_SEMANTIC_COLOR&&index<b->layout.colors&&(!b->broadcast_color||!index))array+=4*index;
            else if(name==TGSI_SEMANTIC_POSITION&&!index)array+=4*b->layout.colors-2;
            else if(name==TGSI_SEMANTIC_SAMPLEMASK&&!index&&!ordinary_pixel)array=~2u;
            else return -1;
            for(unsigned c=0;c<4;c++)arrays[c]=array==~2u?array:array+c;
            b->output_kind[i]=name;
        }else{
            if(d->Declaration.File==TGSI_FILE_INPUT){
                if(!d->Declaration.Interpolate||d->Interp.Padding)return -1;
                unsigned mode=d->Interp.Interpolate,loc=d->Interp.Location;
                if(name==TGSI_SEMANTIC_GENERIC){
                    const bool linear=mode==TGSI_INTERPOLATE_LINEAR&&b->ordinary_screen_linear;
                    if(index>=b->layout.varyings||
                       (!linear&&mode!=TGSI_INTERPOLATE_CONSTANT&&mode!=TGSI_INTERPOLATE_PERSPECTIVE)||
                       loc>TGSI_INTERPOLATE_LOC_SAMPLE||(loc==TGSI_INTERPOLATE_LOC_SAMPLE&&!sample_inputs)||
                       (ordinary_sample&&loc==TGSI_INTERPOLATE_LOC_CENTROID&&!b->fragment_interpolation)||
                       (mode==TGSI_INTERPOLATE_CONSTANT&&loc!=TGSI_INTERPOLATE_LOC_CENTER))return -1;
                    uint64_t bits=(uint64_t)mask<<(4*index);
                    if(mode==TGSI_INTERPOLATE_CONSTANT)b->v2->flat_mask|=bits;
                    if(linear)b->linear_mask|=bits;
                    if(loc==TGSI_INTERPOLATE_LOC_CENTROID){
                        if(ordinary_sample||joint_sample_interpolation)b->sampled_centroid_varyings|=bits;
                        else b->v2->centroid_mask|=bits;
                    }
                    if(joint_sample_interpolation&&!b->force_joint_sample_interpolation&&
                       mode==TGSI_INTERPOLATE_PERSPECTIVE&&
                       loc==TGSI_INTERPOLATE_LOC_CENTER)b->center_inputs|=bits;
                    if(ordinary_sample&&loc==TGSI_INTERPOLATE_LOC_SAMPLE)b->sample_varyings|=bits;
                }else if(name==TGSI_SEMANTIC_FACE){
                    if(index)return -1;
                }else if(name==TGSI_SEMANTIC_PCOORD){
                    /* Actual Mesa ESSL PointCoord is PCOORD/PERSPECTIVE at
                     * center. Its kind selects the existing geometry point
                     * coordinate arrays; it is never a generic varying. */
                    if((!b->v2->requires_geometry_owner&&!ordinary_pixel&&!ordinary_sample)||index||(mask&~3u)||
                       mode!=TGSI_INTERPOLATE_PERSPECTIVE||loc!=TGSI_INTERPOLATE_LOC_CENTER)return -1;
                }else if(name==TGSI_SEMANTIC_PRIMID||name==TGSI_SEMANTIC_LAYER){
                    if(ordinary_sample||ordinary_pixel||mode!=TGSI_INTERPOLATE_CONSTANT||loc!=TGSI_INTERPOLATE_LOC_CENTER)return -1;
                }else if(name!=TGSI_SEMANTIC_POSITION||mode!=TGSI_INTERPOLATE_LINEAR||loc!=TGSI_INTERPOLATE_LOC_CENTER)return -1;
            }else if(name==TGSI_SEMANTIC_GENERIC||name==TGSI_SEMANTIC_POSITION||name==TGSI_SEMANTIC_PRIMID||name==TGSI_SEMANTIC_LAYER)return -1;
            for(unsigned c=0;c<4;c++){
                if(name==TGSI_SEMANTIC_GENERIC)arrays[c]=6+4*index+c;
                else if(name==TGSI_SEMANTIC_POSITION&&!index)arrays[c]=c;
                else if(name==TGSI_SEMANTIC_PRIMID&&!index)arrays[c]=8+4*b->layout.varyings;
                else if(name==TGSI_SEMANTIC_LAYER&&!index)arrays[c]=b->v2->requires_geometry_owner?9+4*b->layout.varyings:~0u;
                else if(name==TGSI_SEMANTIC_PCOORD&&!index)arrays[c]=6+4*b->layout.varyings+c;
                else if(name==TGSI_SEMANTIC_FACE&&!index)arrays[c]=~3u;
                else if(name==TGSI_SEMANTIC_HELPER_INVOCATION&&!index)arrays[c]=~1u;
                else if(name==TGSI_SEMANTIC_SAMPLEMASK&&!index)arrays[c]=5;
                else if(name==TGSI_SEMANTIC_SAMPLEID&&!index&&sample_inputs)arrays[c]=b->v2->input_arrays-3;
                else if(name==TGSI_SEMANTIC_SAMPLEPOS&&!index&&sample_inputs)arrays[c]=b->v2->input_arrays-2+c;
                else return -1;
            }
            if(d->Declaration.File==TGSI_FILE_SYSTEM_VALUE)b->system_kind[i]=name;
            else b->input_kind[i]=name;
        }
        decl[i]=mask;memcpy(mapping[i],arrays,sizeof(arrays));
    }
    return 0;
}
static int declaration(struct build *b, const struct tgsi_full_declaration *d)
{
    if(b->v2&&(d->Declaration.File==TGSI_FILE_INPUT||d->Declaration.File==TGSI_FILE_OUTPUT||d->Declaration.File==TGSI_FILE_SYSTEM_VALUE))return declaration_v2(b,d);
    unsigned first = d->Range.First, last = d->Range.Last, mask = d->Declaration.UsageMask;
    if (!mask || first > last) return -1;
    switch (d->Declaration.File) {
    case TGSI_FILE_IMAGE:
        if (!b->fragment_buffers || mask != 15u) return -1;
        return opengpu_declare_image(&b->usage.images, d);
    case TGSI_FILE_BUFFER:
    case TGSI_FILE_HW_ATOMIC: {
        bool counter = d->Declaration.File == TGSI_FILE_HW_ATOMIC;
        unsigned *slots = counter ? &b->counters_declared : &b->storage_declared;
        if (!b->fragment_buffers || last >= (counter ? 8u : 4u) || mask != 15u) return -1;
        for (unsigned i = first; i <= last; ++i) {
            if (*slots & (1u << i)) return -1;
            *slots |= 1u << i;
        }
        return 0;
    }
    case TGSI_FILE_ADDRESS:
        if (last > (b->texture ? OPENGPU_CHECKED_SAMPLER_ADDRESS : 0) || !(mask & 1u) ||
            d->Declaration.Semantic || d->Declaration.Interpolate || d->Declaration.Local)
            return -1;
        for (unsigned i = first; i <= last; ++i) {
            if (b->address_decl & (1u << i)) return -1;
            b->address_decl |= 1u << i;
        }
        return 0;
    case TGSI_FILE_SAMPLER:
    case TGSI_FILE_SAMPLER_VIEW:
        if (!b->texture || last >= OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE ||
            d->Declaration.Semantic || d->Declaration.Dimension || d->Declaration.Interpolate || d->Declaration.Local)
            return -1;
        if (d->Declaration.File == TGSI_FILE_SAMPLER_VIEW)
            return opengpu_checked_texture_view(&b->texture_views, first, last, d->SamplerView.Resource);
        for (unsigned i = first; i <= last; ++i) {
            const uint32_t bit = UINT32_C(1) << i;
            if ((b->samplers & bit) || !(b->texture->samplers & bit))
                return -1;
            b->samplers |= bit;
        }
        return 0;
    case TGSI_FILE_CONSTANT: {
        unsigned slot = d->Dim.Index2D;
        if (b->constants[slot] || last >= (slot ? 1024u : 256u)) return -1;
        b->constants[slot] = mask; b->first[slot] = first; b->last[slot] = last; return 0;
    }
    case TGSI_FILE_TEMPORARY:
        if (last >= 32 || d->Declaration.Semantic) return -1;
        for (unsigned i = first; i <= last; i++) { if (b->temp_decl[i]) return -1; b->temp_decl[i] = mask; }
        return 0;
    case TGSI_FILE_SYSTEM_VALUE: {
        if (b->layout.stage || last >= 32 || first != last || !(mask & 1u) ||
            !d->Declaration.Semantic || d->Declaration.Local || d->Semantic.Index ||
            d->Semantic.StreamX || d->Semantic.StreamY || d->Semantic.StreamZ ||
            d->Semantic.StreamW || b->system_decl[first]) return -1;
        /* The vertex payload stores the biased vertex ID and the original
         * zero-based instance ID after the attribute arrays. */
        unsigned array = 4 * b->layout.attributes;
        if (d->Semantic.Name == TGSI_SEMANTIC_INSTANCEID)
            ++array;
        else if (d->Semantic.Name != TGSI_SEMANTIC_VERTEXID)
            return -1;
        b->system_array[first][0] = array;
        b->system_decl[first] = 1;
        return 0;
    }
    case TGSI_FILE_INPUT: case TGSI_FILE_OUTPUT: {
        int output = d->Declaration.File == TGSI_FILE_OUTPUT;
        if (last >= 32 || (output && !d->Declaration.Semantic)) return -1;
        if (d->Declaration.Semantic && (d->Semantic.StreamX || d->Semantic.StreamY ||
            d->Semantic.StreamZ || d->Semantic.StreamW)) return -1;
        for (unsigned i = first; i <= last; i++) {
            unsigned index = d->Semantic.Index + i - first, array;
            unsigned *decl = output ? b->output_decl : b->input_decl;
            unsigned (*mapping)[4] = output ? b->output : b->input;
            if (decl[i]) return -1;
            if (!b->layout.stage) {
                if (!output) {
                    if (d->Declaration.Semantic || i >= b->layout.attributes) return -1;
                    array = i * 4;
                } else if (d->Semantic.Name == TGSI_SEMANTIC_POSITION && first == last && !index) {
                    if (b->position) return -1;
                    b->position = i + 1; array = b->layout.attributes * 4 + 3;
                } else if (d->Semantic.Name == TGSI_SEMANTIC_PSIZE && b->layout.point_size &&
                           first == last && !index && (mask & 1) && !b->point_size_output) {
                    b->point_size_output = i + 1;
                    decl[i] = 1;
                    mapping[i][0] = b->layout.attributes * 4 + 7 + b->layout.varyings * 4;
                    continue;
                } else if (d->Semantic.Name == TGSI_SEMANTIC_GENERIC && index < b->layout.varyings)
                    array = b->layout.attributes * 4 + 7 + index * 4;
                else return -1;
            } else {
                if (!d->Declaration.Semantic) return -1;
                if (!output && d->Semantic.Name == TGSI_SEMANTIC_GENERIC && index < b->layout.varyings &&
                    d->Declaration.Interpolate && d->Interp.Interpolate == TGSI_INTERPOLATE_CONSTANT) array = 6 + index * 4;
                else if (!output && d->Semantic.Name == TGSI_SEMANTIC_POSITION && first == last && !index) array = 0;
                else if (output && d->Semantic.Name == TGSI_SEMANTIC_COLOR && index < b->layout.colors)
                    array = 6 + b->layout.varyings * 4 + index * 4;
                else return -1;
            }
            decl[i] = mask; for (unsigned c = 0; c < 4; c++) mapping[i][c] = array + c;
        }
        return 0;
    }
    default: return -1;
    }
}
static int source_v2(struct build *b,unsigned file,unsigned i,unsigned c,unsigned to,bool centroid)
{
    if(i>=32)return -1;
    unsigned kind=file==TGSI_FILE_SYSTEM_VALUE?b->system_kind[i]:b->input_kind[i];
    unsigned decl=file==TGSI_FILE_SYSTEM_VALUE?b->system_decl[i]:b->input_decl[i];
    unsigned array=file==TGSI_FILE_SYSTEM_VALUE?b->system_array[i][c]:b->input[i][c];
    if (kind == TGSI_SEMANTIC_FACE && c) {
        /* Both TGSI FACE vectors have the form (F, 0, 0, 1). Mesa can
         * reference the constant channels even with an X-only mask. */
        splat(b, to, c == 3 ? (file == TGSI_FILE_SYSTEM_VALUE ? 1u : 0x3f800000u) : 0);
        return 0;
    }
    if(!(decl&(1u<<c))||(centroid&&kind!=TGSI_SEMANTIC_GENERIC))return -1;
    uint32_t bit=0;
    switch(kind){
    case TGSI_SEMANTIC_GENERIC: {
        const uint64_t component=UINT64_C(1)<<(array-6);
        bit=OPENGPU_FRAGMENT_VARYING;
        b->p.varying_mask|=component;
        if(b->sampled_centroid_varyings&component){
            /* Per-sample arrays carry sample-location values. */
            b->v2->used_sysvals|=bit;
            interpolate(b,interpolation_centroid,array-6,to,0);
            return 0;
        }
        if(centroid)b->explicit_centroid_varyings|=component&~b->v2->flat_mask;
        else b->default_varyings|=component;
        if(!centroid && (b->center_inputs&component)){
            b->v2->used_sysvals|=bit;
            interpolate(b,interpolation_center,array-6,to,0);
            return 0;
        }
        break;
    }
    case TGSI_SEMANTIC_POSITION:bit=OPENGPU_FRAGMENT_FRAG_COORD;break;
    case TGSI_SEMANTIC_SAMPLEID:if(c)return -1;bit=OPENGPU_FRAGMENT_SAMPLE_ID;break;
    case TGSI_SEMANTIC_SAMPLEPOS:if(c>1)return -1;bit=OPENGPU_FRAGMENT_SAMPLE_POSITION;break;
    case TGSI_SEMANTIC_SAMPLEMASK:if(c)return -1;bit=OPENGPU_FRAGMENT_SAMPLE_MASK_IN;break;
    case TGSI_SEMANTIC_PRIMID:if(c)return -1;bit=OPENGPU_FRAGMENT_PRIMITIVE_ID;break;
    case TGSI_SEMANTIC_LAYER:if(c)return -1;bit=OPENGPU_FRAGMENT_LAYER_ZERO;break;
    case TGSI_SEMANTIC_FACE:
        b->v2->used_sysvals |= OPENGPU_FRAGMENT_FRONT_FACING;
        load(b, to, 4);
        word(b, vec(9, 3, to, 1, to));  /* bit 0 of the fragment flags */
        if (file == TGSI_FILE_SYSTEM_VALUE) {
            /* Integer TGSI system value, all ones for a front face. */
            word(b, vec(11, 3, to, 31, to));
            word(b, vec(0, 3, to, 1, to));
        } else {
            /* Mesa lowers the floating input with FACE >= 0. Map the
             * flag to signed 2*bit - 1 before the float conversion. */
            word(b, vec(0x25, 3, to, 1, to));
            word(b, vec(0, 3, to, 31, to));
            word(b, vec(0x12, 1, to, 3, to));
        }
        return 0;
    case TGSI_SEMANTIC_HELPER_INVOCATION:if(c)return -1;bit=OPENGPU_FRAGMENT_HELPER;break;
    case TGSI_SEMANTIC_PCOORD:
        if(c>1||(!b->v2->requires_geometry_owner&&
           b->v2->abi_version!=OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD&&
           b->v2->abi_version!=OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE))return -1;
        bit=32u;break;
    default:return -1;
    }
    b->v2->used_sysvals|=bit;
    if(array==~0u)splat(b,to,0);
    else if(array==~1u){
        load(b,to,4);word(b,vec(0x28,3,to,1,to));word(b,vec(9,3,to,1,to));
        word(b,vec(11,3,to,31,to));word(b,vec(0,3,to,1,to));
    }else load(b,to,array);
    return 0;
}
static unsigned source_component(const struct tgsi_src_register *s,unsigned channel)
{
    const unsigned swizzle[] = {s->SwizzleX,s->SwizzleY,s->SwizzleZ,s->SwizzleW};
    return swizzle[channel];
}

static int load_indirect_uniform(struct build *b, unsigned destination, unsigned slot,
                                 unsigned base, unsigned component)
{
    if (!b->uniform_address)
        return -1;
    if (!b->uniform_selector) {
        if (b->next > 21)
            return -1;
        b->uniform_selector = b->next++;
    }
    /* Clamp the signed relative index before scaling. Replace any clamped
     * lane with an aligned offset past the checked view. */
    scalar(b, 10, (uint32_t)((int)b->first[slot] - (int)base));
    word(b, vec(0x07, 4, destination, 10, b->uniform_address));
    scalar(b, 10, (uint32_t)((int)b->last[slot] - (int)base));
    word(b, vec(0x05, 4, destination, 10, destination));
    word(b, vec(0x19, 0, 0, b->uniform_address, destination));
    word(b, vec(0x25, 3, destination, 4, destination));
    if (base || component) {
        scalar(b, 10, base * 16 + component * 4);
        word(b, vec(0, 4, destination, 10, destination));
    }
    scalar(b, 10, OPENGPU_UNIFORM_BLOCK_BYTES);
    word(b, vec(0x17, 4, destination, 10, destination) & ~(1u << 25));
    splat(b, b->uniform_selector, slot ? slot - 1 : OPENGPU_UNIFORM_DEFAULT_BLOCK);
    custom1_vector(b, 7, 0, destination, b->uniform_selector, destination);
    return 0;
}

static int source(struct build *b, const struct tgsi_full_src_register *s, unsigned channel, unsigned to, bool centroid)
{
    unsigned c = source_component(&s->Register,channel);
    int i = s->Register.Index;
    if (i < 0) return -1;
    if(b->v2&&(s->Register.File==TGSI_FILE_INPUT||s->Register.File==TGSI_FILE_SYSTEM_VALUE))
        return source_v2(b,s->Register.File,(unsigned)i,c,to,centroid);
    switch (s->Register.File) {
    case TGSI_FILE_CONSTANT: {
        unsigned slot = s->Dimension.Index, bytes = (unsigned)i * 16 + c * 4 + 4;
        if (!(b->constants[slot] & (1u << c))) return -1;
        if (s->Register.Indirect) {
            if (load_indirect_uniform(b, to, slot, i, c)) return -1;
            bytes = b->last[slot] * 16 + c * 4 + 4;
        } else {
            if ((unsigned)i < b->first[slot] || (unsigned)i > b->last[slot]) return -1;
            scalar(b, 11, slot ? slot - 1 : 31); scalar(b, 12, bytes - 4);
            word(b, 7u << 25 | 12u << 20 | 11u << 15 | 13u << 7 | 0x0bu);
            word(b, vec(0x17, 4, to, 13, 0));
        }
        if (b->p.constant_bytes[slot] < bytes) b->p.constant_bytes[slot] = bytes;
        return 0;
    }
    case TGSI_FILE_TEMPORARY:
        if (i >= 32 || !b->temp[i][c]) return -1;
        copy(b, to, b->temp[i][c]); return 0;
    case TGSI_FILE_INPUT:
        if (i >= 32 || !(b->input_decl[i] & (1u << c))) return -1;
        if (b->layout.stage && b->input[i][c] >= 6)
            b->p.varying_mask |= UINT64_C(1) << (b->input[i][c] - 6);
        load(b, to, b->input[i][c]); return 0;
    case TGSI_FILE_SYSTEM_VALUE:
        if (i >= 32 || c || !b->system_decl[i]) return -1;
        load(b, to, b->system_array[i][0]); return 0;
    case TGSI_FILE_IMMEDIATE:
        if ((unsigned)i >= b->immediates) return -1;
        splat(b, to, b->immediate[i][c]); return 0;
    default: return -1;
    }
}

static unsigned alu_source(struct build *b, const struct tgsi_full_src_register *s,
    unsigned channel, unsigned scratch, bool centroid)
{
    unsigned reg = scratch;
    if ((b->direct_textures || b->geometry_pixel_mask || (b->tessellation_vertex && b->texture)) &&
        s->Register.File == TGSI_FILE_TEMPORARY) {
        /* ALU results stay in scratch until all source channels have been read. */
        const int i = s->Register.Index;
        if (i < 0 || i >= 32)
            return 0;
        reg = b->temp[i][source_component(&s->Register, channel)];
        if (!reg)
            return 0;
    } else if (source(b, s, channel, scratch, centroid)) {
        return 0;
    }
    if (s->Register.Absolute) {
        word(b, vec(0x0a, 1, scratch, reg, reg)); /* vfsgnjx clears the sign bit. */
        reg = scratch;
    }
    if (s->Register.Negate) {
        word(b, vec(0x09, 1, scratch, reg, reg)); /* vfsgnjn flips the sign bit. */
        reg = scratch;
    }
    return reg;
}

static int interpolation_source(struct build *b, const struct tgsi_src_register *s,
    unsigned channel, unsigned to, unsigned mode)
{
    const int index=s->Index;
    const unsigned component=source_component(s,channel);
    if(s->File!=TGSI_FILE_INPUT || index<0 || index>=32 ||
        b->input_kind[index]!=TGSI_SEMANTIC_GENERIC || !(b->input_decl[index]&(1u<<component)))
        return -1;
    const unsigned varying=b->input[index][component]-6;
    b->p.varying_mask|=UINT64_C(1)<<varying;
    b->v2->used_sysvals|=OPENGPU_FRAGMENT_VARYING;
    interpolate(b,mode,varying,to,mode==interpolation_centroid?0:28);
    return 0;
}

static int gather_parameters(struct build *b, const struct tgsi_full_instruction *in)
{
    struct opengpu_checked_gather plan;
    if (!opengpu_checked_gather_plan(in, b->immediate, b->immediates, &plan))
        return -1;
    /* v25 is one of the result temporaries, free until the gather writes back. */
    splat(b, 25, 0);
    for (unsigned pair = 0; pair < 3; ++pair) {
        unsigned regs[2] = {25, 25};
        for (unsigned part = 0; part < 2; ++part) {
            const unsigned index = 2 * pair + part;
            if (plan.channels[index] == OPENGPU_TEXTURE_UNUSED_CHANNEL)
                continue;
            regs[part] = 26 + part;
            if (source(b, in->Src + (index == 4 ? plan.reference_source : 0), plan.channels[index], regs[part], false))
                return -1;
        }
        custom1_vector(b, 3, pair, 0, regs[0], regs[1]);
    }
    for (unsigned pair = 3; pair < 6; ++pair)
        custom1_vector(b, 3, pair, 0, 25, 25);
    unsigned offset = 25;
    if (plan.runtime_offset.Register.File != TGSI_FILE_NULL) {
        if (source(b, &plan.runtime_offset, 0, 26, false) || source(b, &plan.runtime_offset, 1, 27, false))
            return -1;
        word(b, vec(9, 3, 26, 15, 26)); /* vand.vi */
        word(b, vec(9, 3, 27, 15, 27));
        word(b, vec(0x25, 3, 27, 4, 27)); /* vsll.vi */
        word(b, vec(10, 0, 27, 26, 27)); /* vor.vv */
        offset = 27;
    } else if (plan.offset_words[0]) {
        splat(b, 27, plan.offset_words[0]);
        offset = 27;
    }
    custom1_vector(b, 3, 6, 0, 25, offset);
    if (plan.offset_words[1])
        splat(b, 27, plan.offset_words[1]);
    custom1_vector(b, 3, 7, 0, plan.offset_words[1] ? 27 : 25, 25);
    splat(b, 27, plan.control);
    return 0;
}

static int texture_instruction(struct build *b, const struct tgsi_full_instruction *in, unsigned mask)
{
    const unsigned operation = in->Instruction.Opcode;
    const unsigned target = in->Texture.Texture;
    const bool single_row = opengpu_checked_texture_single_row(target);
    const bool gradients = operation == TGSI_OPCODE_TXD;
    const bool separate_bias = operation == TGSI_OPCODE_TXB2;
    const bool shader_bias = operation == TGSI_OPCODE_TXB || separate_bias;
    const unsigned function = gradients || shader_bias ? 4 : opengpu_checked_texture_emit_function(operation, target);
    const unsigned reference_channel = opengpu_checked_texture_reference_channel(target);
    const bool gather = function == OPENGPU_CHECKED_GATHER;
    const bool multisample = opengpu_checked_texture_multisample(target);
    const unsigned source_count = gradients ? 4 : separate_bias ? 3 : opengpu_checked_texture_sources(operation);
    const struct tgsi_full_src_register *sampler = &in->Src[source_count - 1];
    const struct tgsi_full_src_register *coord = &in->Src[0];
    unsigned unit;
    if (!function || !opengpu_checked_texture_operand(sampler, b->texture, &b->texture_views,
        b->samplers, in->Texture.Texture, &unit))
        return -1;
    if (b->direct_textures) {
        const enum pipe_texture_target pipe_target = direct_sampler_target(target);
        const bool shadow = reference_channel != OPENGPU_TEXTURE_UNUSED_CHANNEL;
        struct opengpu_native_sampler_bindings *bindings = &b->p.samplers;
        if (pipe_target == PIPE_MAX_TEXTURE_TYPES)
            return -1;
        const unsigned first = sampler->Register.Index;
        const unsigned count = sampler->Register.Indirect ? b->texture->array_remaining[first] : 1u;
        if (!sampler->Register.Indirect)
            bindings->required |= UINT32_C(1) << first;
        for (unsigned slot = first; slot < first + count; ++slot) {
            const uint32_t bit = UINT32_C(1) << slot;
            if ((bindings->used & bit) && (bindings->targets[slot] != pipe_target ||
                !!(bindings->shadows & bit) != shadow || !!(bindings->multisample & bit) != multisample))
                return -1;
            bindings->used |= bit;
            bindings->targets[slot] = pipe_target;
            if (shadow)
                bindings->shadows |= bit;
            if (multisample)
                bindings->multisample |= bit;
        }
    }
    const bool buffer = in->Texture.Texture == TGSI_TEXTURE_BUFFER;
    const bool shadow = function == 4 && reference_channel != OPENGPU_TEXTURE_UNUSED_CHANNEL;
    const bool has_z = opengpu_checked_texture_cube(target) || target == TGSI_TEXTURE_3D;
    const bool array = opengpu_checked_texture_array(target);
    /* All lanes in this straight-line program retain the eight parameter
     * pairs until another texture operation writes them. Only reuse an
     * identical immediate (including its swizzle and explicit LOD). The
     * sampler and control registers still have to be set for every use. */
    uint32_t offset = 0;
    if (!gather && !opengpu_checked_texel_offset(in, b->immediate, b->immediates, &offset))
        return -1;
    const bool immediate = !offset && b->direct_textures && target == TGSI_TEXTURE_2D &&
        (operation == TGSI_OPCODE_TEX || operation == TGSI_OPCODE_TXL) &&
        coord->Register.File == TGSI_FILE_IMMEDIATE;
    const bool reuse = immediate && b->immediate_sample_op == operation &&
        !memcmp(&b->immediate_coords, &coord->Register, sizeof(b->immediate_coords));
    b->immediate_sample_op = immediate ? operation : 0;
    b->immediate_coords = coord->Register;
    if (reuse) {
        splat(b, 27, operation == TGSI_OPCODE_TXL);
    } else if (gather) {
        if (gather_parameters(b, in))
            return -1;
    } else if (function == 6) {
        if (mask & ~opengpu_checked_texture_size_mask(target))
            return -1;
        if (buffer || multisample) splat(b, 27, 0);
        else if (source(b, coord, 0, 27, false)) return -1;
    } else {
        if (source(b, coord, 0, 26, false))
            return -1;
        if (buffer) splat(b, 27, 0);
        else if (single_row) splat(b, 27, function == 5 ? 0 : 0x3f000000u);
        else if (source(b, coord, 1, 27, false)) return -1;
        custom1_vector(b, 3, 0, 0, 26, 27);
        unsigned z = 27;
        if (has_z || array) {
            z = 26;
            if (!has_z) splat(b, z, 0);
            if ((has_z && source(b, coord, 2, z, false)) ||
                (array && source(b, coord, opengpu_checked_texture_layer_channel(target), 27, false)))
                return -1;
            if (!array) splat(b, 27, 0);
        } else if (!buffer) splat(b, 27, 0);
        custom1_vector(b, 3, 1, 0, z, 27);
        if (array) splat(b, 27, 0);
        const bool separate_lod = operation == TGSI_OPCODE_TXL2;
        const bool sample_lod = operation == TGSI_OPCODE_TXL || separate_lod;
        const bool explicit_lod = !buffer && !multisample && (sample_lod || operation == TGSI_OPCODE_TXF);
        const unsigned lod = explicit_lod && !shadow ? 26 : 27;
        if (shadow && source(b, coord + (operation == TGSI_OPCODE_TEX2), reference_channel, 26, false))
            return -1;
        if (explicit_lod && source(b, coord + separate_lod, separate_lod ? 0 : 3, lod, false))
            return -1;
        custom1_vector(b, 3, 2, 0, shadow ? 26 : 27, lod);
        if (gradients) {
            /* Words 7–12 retain Mesa's direction gradients. Array layers
             * are discrete, and a one-row texture has only an S gradient. */
            splat(b, 28, 0);
            if (source(b, &in->Src[1], 0, 26, false) ||
                (!single_row && source(b, &in->Src[1], 1, 27, false)))
                return -1;
            custom1_vector(b, 3, 3, 0, 28, 26);
            if (has_z && source(b, &in->Src[1], 2, 26, false))
                return -1;
            custom1_vector(b, 3, 4, 0, single_row ? 28 : 27, has_z ? 26 : 28);
            if (source(b, &in->Src[2], 0, 26, false) ||
                (!single_row && source(b, &in->Src[2], 1, 27, false)))
                return -1;
            custom1_vector(b, 3, 5, 0, 26, single_row ? 28 : 27);
            if (has_z && source(b, &in->Src[2], 2, 26, false))
                return -1;
            if (offset) splat(b, 27, offset);
            custom1_vector(b, 3, 6, 0, has_z ? 26 : 28, offset ? 27 : 28);
            custom1_vector(b, 3, 7, 0, 28, 28);
        } else {
            if (shadow && explicit_lod) splat(b, 27, 0);
            if (multisample && source(b, coord, 3, 26, false))
                return -1;
            if (shader_bias && source(b, coord + separate_bias, separate_bias ? 0 : 3, 26, false))
                return -1;
            custom1_vector(b, 3, 3, 0, multisample || shader_bias ? 26 : 27, 27);
            if (offset) splat(b, 26, offset);
            for (unsigned pair = 4; pair < 8; ++pair)
                custom1_vector(b, 3, pair, 0, 27, pair == 6 && offset ? 26 : 27);
        }
        if (sample_lod || shadow || gradients)
            splat(b, 27, (gradients ? 2u : sample_lod ? 1u : 0u) | (shadow ? 4u : 0u));
    }
    if (sampler->Register.Indirect) {
        if (!b->sampler_address_defined) return -1;
        splat(b, 29, unit);
        custom1_vector(b, OPENGPU_SIX_STAGE_TEXTURE_ARRAY_SELECT_FUNCTION, 0, 26, SAMPLER_ADDRESS_VECTOR, 29);
    } else splat(b, 26, unit);
    for (unsigned c = 0; c < 4; ++c)
        if (mask & (1u << c))
            custom1_vector(b, function, opengpu_checked_texture_result_component(target, function, shadow, c),
                22 + c, 26, 27);
    return 0;
}

static int discard_instruction(struct build *b, const struct tgsi_full_instruction *in)
{
    if (in->Instruction.Opcode == TGSI_OPCODE_KILL) {
        b->discards = true;
        splat(b, fragment_keep_register, 0);
        return 0;
    }
    if (!b->discards) {
        b->discards = true;
        splat(b, fragment_keep_register, UINT32_MAX);
    }
    const struct tgsi_full_src_register *predicate = &in->Src[0];
    const struct comparison negative = {0x1b, 1, predicate->Register.Negate};
    splat(b, 27, 0);
    if (predicate->Register.Absolute)
        splat(b, 28, 0x7fffffffu);
    unsigned tested = 0;
    for (unsigned c = 0; c < 4; c++) {
        const unsigned component = 1u << source_component(&predicate->Register, c);
        if (tested & component) continue;
        tested |= component;
        if (source(b, predicate, c, 26, false)) return -1;
        if (predicate->Register.Absolute)
            word(b, vec(9, 0, 26, 28, 26));
        compare_mask(b, negative, 26, 27);
        merge_mask(b, fragment_keep_register, 27, fragment_keep_register);
    }
    return 0;
}

static void fragment_quad_difference(struct build *b, unsigned to, unsigned value, bool horizontal)
{
    const unsigned axis = horizontal ? 1 : 2;
    /* Quads are TL/TR/BL/BR. Form paired lane indices, then subtract the
     * gathered values as FP32. The integer derivative opcode subtracts bits. */
    word(b, vec(0x14, 2, 27, 17, 0));                 /* vid.v */
    word(b, vec(9, 3, 28, (~axis) & 31u, 27));        /* vand.vi */
    word(b, vec(10, 3, 27, axis, 28));                /* vor.vi */
    word(b, vec(0x0c, 0, to, 28, value));             /* vrgather.vv */
    word(b, vec(0x0c, 0, 29, 27, value));
    word(b, vec(0x02, 1, to, to, 29));                /* vfsub.vv */
}

static bool ordinary_sample_result(const struct tgsi_full_instruction *in)
{
    const unsigned op = in->Instruction.Opcode;
    return in->Instruction.Texture && (opengpu_checked_texture_function(op) == 4 ||
        op == TGSI_OPCODE_TXD || op == TGSI_OPCODE_TXB || op == TGSI_OPCODE_TXB2);
}

/* The admitted program is straight-line. Follow each TEMP component up to
 * its next write to identify which results of an ordinary sample are used.
 * ALU operands use the destination mask; texture coordinates, interpolation
 * arguments and discard predicates may consume other components. */
static int observe_sample_components(const struct tgsi_token *tokens, uint8_t *observed)
{
    struct tgsi_parse_context parse;
    uint16_t pending[32][4] = {{0}};
    if (tgsi_parse_init(&parse, tokens) != TGSI_PARSE_OK)
        return -1;
    while (!tgsi_parse_end_of_tokens(&parse)) {
        const unsigned position = parse.Position;
        tgsi_parse_token(&parse);
        if (parse.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
            continue;
        const struct tgsi_full_instruction *in = &parse.FullToken.FullInstruction;
        const struct tgsi_instruction *insn = &in->Instruction;
        const struct tgsi_dst_register *dst = &in->Dst[0].Register;
        const unsigned op = insn->Opcode;
        const bool special = insn->Texture || !insn->NumDstRegs || op == TGSI_OPCODE_UARL ||
            op == TGSI_OPCODE_INTERP_CENTROID || op == TGSI_OPCODE_INTERP_SAMPLE || op == TGSI_OPCODE_INTERP_OFFSET;
        const unsigned mask = special ? 15u : dst->WriteMask;
        for (unsigned i = 0; i < insn->NumSrcRegs; ++i) {
            const struct tgsi_src_register *src = &in->Src[i].Register;
            if (src->File != TGSI_FILE_TEMPORARY || (unsigned)src->Index >= 32)
                continue;
            const unsigned swizzles[] = {src->SwizzleX, src->SwizzleY, src->SwizzleZ, src->SwizzleW};
            for (unsigned c = 0; c < 4; ++c) if (mask & (1u << c)) {
                const unsigned component = swizzles[c];
                observed[pending[src->Index][component]] |= 1u << component;
            }
        }
        if (insn->Texture) {
            for (unsigned i = 0; i < in->Texture.NumOffsets; ++i) {
                const struct tgsi_texture_offset *offset = &in->TexOffsets[i];
                if (offset->File != TGSI_FILE_TEMPORARY || (unsigned)offset->Index >= 32)
                    continue;
                observed[pending[offset->Index][offset->SwizzleX]] |= 1u << offset->SwizzleX;
                observed[pending[offset->Index][offset->SwizzleY]] |= 1u << offset->SwizzleY;
            }
        }
        if (insn->NumDstRegs && dst->File == TGSI_FILE_TEMPORARY && (unsigned)dst->Index < 32) {
            const unsigned definition = ordinary_sample_result(in) ? position : 0;
            for (unsigned c = 0; c < 4; ++c)
                if (dst->WriteMask & (1u << c)) pending[dst->Index][c] = definition;
        }
    }
    tgsi_parse_free(&parse);
    return 0;
}

/* Match the channels consumed by the emitter before applying the source
 * swizzle. Coordinate arity is independent of the load result mask. */
static unsigned fragment_source_channels(const struct tgsi_full_instruction *in, unsigned src)
{
    const unsigned op = in->Instruction.Opcode;
    if (op == TGSI_OPCODE_LOAD || op == TGSI_OPCODE_STORE || opengpu_storage_atomic_operation(op) >= 0) {
        const bool store_op = op == TGSI_OPCODE_STORE;
        if (src == (store_op ? 0u : 1u)) {
            const unsigned file = store_op ? in->Dst[0].Register.File : in->Src[0].Register.File;
            if (file != TGSI_FILE_IMAGE || in->Memory.Texture == TGSI_TEXTURE_BUFFER) return 1;
            return in->Memory.Texture == TGSI_TEXTURE_2D ? 3 : 7;
        }
        return store_op ? in->Dst[0].Register.WriteMask : 1;
    }
    if (in->Instruction.Texture || !in->Instruction.NumDstRegs || op == TGSI_OPCODE_INTERP_SAMPLE ||
        op == TGSI_OPCODE_INTERP_OFFSET || op == TGSI_OPCODE_INTERP_CENTROID) return 15;
    if (op == TGSI_OPCODE_RCP || op == TGSI_OPCODE_UARL) return 1;
    return in->Dst[0].Register.WriteMask;
}

/* All sources have been copied to scratch before commit_result. On
 * exhaustion, scan the validated straight-line buffer program for reads
 * before the next write of each component. These packets admit neither
 * texture offsets nor indirect TEMP indices. */
static unsigned reuse_fragment_temp(struct build *b, unsigned dst, unsigned mask)
{
    if (!b->fragment_buffers) return 0;
    struct tgsi_parse_context rest = *b->cursor;
    unsigned live[32] = {0}, written[32] = {0};
    live[dst] = mask;
    while (!tgsi_parse_end_of_tokens(&rest)) {
        tgsi_parse_token(&rest);
        if (rest.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION) continue;
        const struct tgsi_full_instruction *in = &rest.FullToken.FullInstruction;
        for (unsigned i = 0; i < in->Instruction.NumSrcRegs; ++i) {
            const struct tgsi_src_register *src = &in->Src[i].Register;
            if (src->File != TGSI_FILE_TEMPORARY) continue;
            const unsigned index = src->Index;
            if (index >= 32) return 0;
            const unsigned channels = fragment_source_channels(in, i);
            unsigned reads = 0;
            for (unsigned c = 0; c < 4; ++c)
                if (channels & (1u << c)) reads |= 1u << source_component(src, c);
            live[index] |= reads & ~written[index];
        }
        const struct tgsi_dst_register *out = &in->Dst[0].Register;
        if (in->Instruction.NumDstRegs && out->File == TGSI_FILE_TEMPORARY) {
            if ((unsigned)out->Index >= 32) return 0;
            written[out->Index] |= out->WriteMask;
        }
    }
    for (unsigned i = 0; i < 32; ++i) {
        for (unsigned c = 0; c < 4; ++c) {
            if (!b->temp[i][c] || (live[i] & (1u << c))) continue;
            unsigned reg = b->temp[i][c];
            b->temp[i][c] = 0;
            return reg;
        }
    }
    return 0;
}

static int commit_result(struct build *b, const struct tgsi_full_instruction *in, unsigned mask)
{
    const struct tgsi_dst_register *dst = &in->Dst[0].Register;
    const int i = dst->Index;
    if (in->Instruction.Saturate) {
        splat(b, 26, 0);
        splat(b, 27, 0x3f800000u);
    }
    for (unsigned c = 0; c < 4; c++) if (mask & (1u << c)) {
        if (in->Instruction.Saturate) {
            word(b, vec(0x06, 1, 22 + c, 26, 22 + c));   /* vfmax.vv */
            word(b, vec(0x04, 1, 22 + c, 27, 22 + c));   /* vfmin.vv */
        }
        if (dst->File == TGSI_FILE_TEMPORARY) {
            if (!b->temp[i][c]) {
                b->temp[i][c] = b->next <= 21 ? b->next++ : reuse_fragment_temp(b, i, mask);
                if (!b->temp[i][c]) return -1;
            }
            copy(b, b->temp[i][c], 22 + c);
        } else {
            unsigned array = b->output[i][c];
            if(b->v2&&array==~2u){copy(b,30,22+c);b->sample_mask=1;}
            else store(b,22+c,array);
            b->written[i]|=1u<<c;
            if(b->v2){
                if(array==~2u)continue;
                if(b->output_kind[i]==TGSI_SEMANTIC_POSITION){b->depth=1;continue;}
                if (b->broadcast_color) {
                    /* gl_FragColor supplies each private color array. */
                    for (unsigned target = 1; target < b->layout.colors; target++)
                        store(b, 22 + c, array + 4 * target);
                    b->p.color_mask = (1u << b->layout.colors) - 1;
                } else {
                    b->p.color_mask |= 1u << ((array - b->v2->input_arrays) / 4);
                }
            }else if (b->layout.stage)
                b->p.color_mask |= 1u << ((array - 6 - b->layout.varyings * 4) / 4);
            else if ((unsigned)i + 1 != b->position && (unsigned)i + 1 != b->point_size_output)
                b->p.varying_mask |= UINT64_C(1) << (array - b->layout.attributes * 4 - 7);
        }
    }
    return 0;
}

/* Direct GSB1 and GAM1 operations only. Hardware suppresses helper-lane
 * writes. The straight-line compiler cannot predicate a later instruction
 * on an earlier discard, so this entry rejects discard programs. */
static int fragment_image_source(struct build *b, const struct tgsi_full_src_register *src,
    unsigned channel, unsigned to)
{
    return source(b, src, channel, to, false);
}

static int fragment_image(struct build *b, const struct tgsi_full_instruction *in)
{
    static const struct opengpu_image_ops ops = {fragment_image_source, splat, custom1_vector, word};
    const int atomic = opengpu_storage_atomic_operation(in->Instruction.Opcode);
    const int ret = atomic >= 0 ? opengpu_emit_image_atomic(b, &ops, &b->usage.images, in, (unsigned)atomic) :
        opengpu_emit_image(b, &ops, &b->usage.images, in);
    if (ret || in->Instruction.Opcode == TGSI_OPCODE_STORE) return ret;
    for (unsigned c=0; c<4; c++)
        if (in->Dst[0].Register.WriteMask & (1u << c)) copy(b, 22+c, 26+c);
    return 0;
}

static int fragment_counter(struct build *b, const struct tgsi_full_instruction *in)
{
    const struct tgsi_src_register *reg = &in->Src[0].Register;
    const unsigned index = reg->Index;
    const unsigned opcode = in->Instruction.Opcode;
    unsigned function = 17;
    if (index >= 8 || !(b->counters_declared & (1u << index)) || !reg->Dimension ||
        in->Dst[0].Register.WriteMask != 1 || !in->Instruction.Memory ||
        in->Memory.Texture || in->Memory.Qualifier ||
        (opcode != TGSI_OPCODE_LOAD && opcode != TGSI_OPCODE_ATOMUADD)) return -1;
    /* Mesa supplies the address as the dimensioned index. Validate its
     * redundant byte operand without adding it a second time. */
    const struct tgsi_src_register *offset = &in->Src[1].Register;
    if (offset->Indirect || offset->Dimension || offset->Index < 0 ||
        !((offset->File == TGSI_FILE_IMMEDIATE && (unsigned)offset->Index < b->immediates) ||
          (offset->File == TGSI_FILE_TEMPORARY && offset->Index < 32 &&
           b->temp[offset->Index][source_component(offset, 0)]))) return -1;
    if (opcode == TGSI_OPCODE_ATOMUADD) {
        const struct tgsi_src_register *amount = &in->Src[2].Register;
        if (amount->File != TGSI_FILE_IMMEDIATE || (unsigned)amount->Index >= b->immediates)
            return -1;
        uint32_t delta = b->immediate[amount->Index][source_component(amount, 0)];
        if (delta != 1 && delta != UINT32_MAX) return -1;
        function = delta == 1 ? 18 : 19;
        b->usage.counter_writes |= 1u << index;
    }
    splat(b, 26, index);
    custom1_vector(b, function, 0, 22, 26, 0);
    /* GAM1 decrement returns new. TGSI atomic add returns old. */
    if (function == 19) word(b, vec(0, 3, 22, 1, 22));
    b->usage.counter_reads |= 1u << index;
    return 0;
}

static int fragment_buffer(struct build *b, const struct tgsi_full_instruction *in)
{
    const unsigned opcode = in->Instruction.Opcode;
    const bool store_op = opcode == TGSI_OPCODE_STORE;
    const struct tgsi_dst_register *dst = &in->Dst[0].Register;
    const struct tgsi_src_register *reg = &in->Src[0].Register;
    const unsigned binding = store_op ? dst->Index : reg->Index;
    const int atomic = opengpu_storage_atomic_operation(opcode);
    if (!b->fragment_buffers) return -1;
    if ((store_op ? dst->File : reg->File) == TGSI_FILE_IMAGE) return fragment_image(b, in);
    if (opcode == TGSI_OPCODE_RESQ || (in->Instruction.Memory && (in->Memory.Padding || in->Memory.Format))) return -1;
    if (!store_op && reg->File == TGSI_FILE_HW_ATOMIC) return fragment_counter(b, in);
    if ((store_op ? dst->File : reg->File) != TGSI_FILE_BUFFER ||
        binding >= 4 || !(b->storage_declared & (1u << binding)) ||
        (in->Instruction.Memory && in->Memory.Texture != TGSI_TEXTURE_BUFFER) ||
        (in->Instruction.Memory && (in->Memory.Qualifier & ~(atomic >= 0 ? TGSI_MEMORY_COHERENT : 0)))) return -1;

    /* v22..v25 stage the result before changing a potentially aliased
     * temporary. v26..v29 hold the address, binding and operands. */
    if (source(b, &in->Src[store_op ? 0 : 1], 0, 26, false)) return -1;
    splat(b, 27, binding);
    const unsigned bit = 1u << binding;
    if (atomic >= 0) {
        if (dst->WriteMask != 1 ||
            source(b, &in->Src[atomic == 9 ? 3 : 2], 0, 28, false)) return -1;
        if (atomic == 9) {
            if (source(b, &in->Src[2], 0, 29, false)) return -1;
        } else splat(b, 29, 0);
        custom1_vector(b, 24, 0, 0, 28, 29);
        custom1_vector(b, atomic < 8 ? 25 : 26, atomic % 8, 22, 27, 26);
        b->usage.atomics |= bit;
        b->usage.reads |= bit;
        b->usage.writes |= bit;
        return 0;
    }
    for (unsigned c = 0; c < 4; ++c) if (dst->WriteMask & (1u << c)) {
        if (c) {
            /* Never wrap a component offset back into the visible view.
             * The aligned sentinel exceeds every supported block size. */
            scalar(b, 10, UINT32_MAX - 3u - 4u*c);
            word(b, vec(4, 4, 28, 10, 26)); /* vminu.vx */
            word(b, vec(0, 3, 28, 4u*c, 28));
        }
        if (store_op) {
            if (source(b, &in->Src[1], c, 29, false)) return -1;
            custom1_vector(b, 14, 0, 0, 29, 0);
            custom1_vector(b, 16, 0, 0, 27, c ? 28 : 26);
        } else custom1_vector(b, 15, 0, 22 + c, 27, c ? 28 : 26);
    }
    if (store_op) {
        b->usage.writes |= bit;
        word(b, 0x0330000fu);
    } else b->usage.reads |= bit;
    return 0;
}

static int instruction(struct build *b, const struct tgsi_full_instruction *in, unsigned observed)
{
    unsigned op = in->Instruction.Opcode; if (op == TGSI_OPCODE_END) return 1;
    if (op == TGSI_OPCODE_KILL || op == TGSI_OPCODE_KILL_IF)
        return discard_instruction(b, in);
    const struct comparison compare = compare_opcode(op);
    const struct tgsi_dst_register *dst = &in->Dst[0].Register;
    int i = dst->Index; unsigned mask = dst->WriteMask, fn = 0, f3 = 0,convert=99;
    unsigned interpolation=0;
    const bool horizontal = op == TGSI_OPCODE_DDX || op == TGSI_OPCODE_DDX_FINE;
    const bool derivative = horizontal || op == TGSI_OPCODE_DDY || op == TGSI_OPCODE_DDY_FINE;
    if (i < 0 || i >= 32 || !mask) return -1;
    if (op == TGSI_OPCODE_UARL) {
        if (dst->File != TGSI_FILE_ADDRESS || mask != 1u || !(b->address_decl & (1u << i)))
            return -1;
        if (!i) {
            if (source(b, in->Src, 0, 26, false))
                return -1;
            if (!b->uniform_address) {
                if (b->next > 21)
                    return -1;
                b->uniform_address = b->next++;
            }
            copy(b, b->uniform_address, 26);
        } else if (i == OPENGPU_CHECKED_SAMPLER_ADDRESS && b->texture) {
            if (source(b, in->Src, 0, SAMPLER_ADDRESS_VECTOR, false))
                return -1;
            b->sampler_address_defined = true;
        } else {
            return -1;
        }
        return 0;
    }
    if (op == TGSI_OPCODE_STORE) return fragment_buffer(b, in);
    unsigned declared = dst->File == TGSI_FILE_TEMPORARY ? b->temp_decl[i] :
        dst->File == TGSI_FILE_OUTPUT ? b->output_decl[i] : 0;
    if (mask & ~declared) return -1;
    if (op == TGSI_OPCODE_LOAD || op == TGSI_OPCODE_RESQ || opengpu_storage_atomic_operation(op) >= 0) {
        if (dst->File != TGSI_FILE_TEMPORARY || fragment_buffer(b, in)) return -1;
        return commit_result(b, in, mask);
    }
    if (in->Instruction.Texture) {
        unsigned fetch_mask = mask;
        if (b->direct_textures && dst->File == TGSI_FILE_TEMPORARY && ordinary_sample_result(in)) {
            mask &= observed;
            /* Even a discarded result must exercise the declared binding. */
            fetch_mask = mask ? mask : 1u << __builtin_ctz(fetch_mask);
        }
        if (texture_instruction(b, in, fetch_mask)) return -1;
    }
    switch (op) {
    case TGSI_OPCODE_TEX: case TGSI_OPCODE_TEX2: case TGSI_OPCODE_TXL: case TGSI_OPCODE_TXL2:
    case TGSI_OPCODE_TXB: case TGSI_OPCODE_TXB2: case TGSI_OPCODE_TXF:
    case TGSI_OPCODE_TXF_LZ: case TGSI_OPCODE_TXQ: case TGSI_OPCODE_TG4: case TGSI_OPCODE_TXD:
        if (!in->Instruction.Texture)
            return -1;
        break;
    case TGSI_OPCODE_MOV: case TGSI_OPCODE_DDX: case TGSI_OPCODE_DDY:
    case TGSI_OPCODE_DDX_FINE: case TGSI_OPCODE_DDY_FINE: break;
    case TGSI_OPCODE_RCP:
        if (!b->texture || source(b, in->Src, 0, 26, false)) return -1;
        splat(b, 27, 0x3f800000u);
        word(b, vec(0x20, 1, 26, 26, 27)); /* vfdiv.vv v26, v27, v26 */
        break;
    case TGSI_OPCODE_INTERP_CENTROID:
        if(b->fragment_interpolation)interpolation=interpolation_centroid;
        else if(!b->v2 || b->v2->abi_version!=OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD ||
           in->Src[0].Register.File!=TGSI_FILE_INPUT)return -1;
        break;
    case TGSI_OPCODE_INTERP_SAMPLE:
    case TGSI_OPCODE_INTERP_OFFSET:
        if(!b->fragment_interpolation)return -1;
        interpolation=op==TGSI_OPCODE_INTERP_SAMPLE?interpolation_sample:interpolation_offset;
        if(source(b,&in->Src[1],0,28,false) ||
            (interpolation==interpolation_offset && source(b,&in->Src[1],1,29,false)))return -1;
        break;
    case TGSI_OPCODE_ADD: f3 = 1; break;
    case TGSI_OPCODE_MUL: fn = 0x24; f3 = 1; break;
    case TGSI_OPCODE_MAX: fn = 0x06; f3 = 1; break;
    case TGSI_OPCODE_UCMP: case TGSI_OPCODE_MAD: case TGSI_OPCODE_FMA: break;
    case TGSI_OPCODE_UADD: break;
    case TGSI_OPCODE_UMIN: fn = 0x04; break;
    case TGSI_OPCODE_IMIN: fn = 0x05; break;
    case TGSI_OPCODE_UMAX: fn = 0x06; break;
    case TGSI_OPCODE_IMAX: fn = 0x07; break;
    case TGSI_OPCODE_UMUL: fn = 0x25; f3 = 2; break;
    case TGSI_OPCODE_IMUL_HI: fn = 0x27; f3 = 2; break;
    case TGSI_OPCODE_UMUL_HI: fn = 0x24; f3 = 2; break;
    case TGSI_OPCODE_IABS: case TGSI_OPCODE_ISSG: case TGSI_OPCODE_INEG: break;
    case TGSI_OPCODE_XOR: fn = 11; break;
    case TGSI_OPCODE_AND: fn = 9; break;
    case TGSI_OPCODE_OR: fn = 10; break;
    case TGSI_OPCODE_SHL: fn = 0x25; break;
    case TGSI_OPCODE_USHR: fn = 0x28; break;
    case TGSI_OPCODE_U2F: convert = 2; break;
    case TGSI_OPCODE_I2F: convert = 3; break;
    case TGSI_OPCODE_F2U: convert = 6; break;
    case TGSI_OPCODE_F2I: convert = 7; break;
    case TGSI_OPCODE_ISHR:
        if (!b->v2) return -1;
        fn = 0x29;
        break;
    default:
        if (!compare.function) return -1;
    }
    if(b->v2&&dst->File==TGSI_FILE_OUTPUT){
        if((b->output_kind[i]==TGSI_SEMANTIC_POSITION&&mask!=4)||
           (b->output_kind[i]==TGSI_SEMANTIC_SAMPLEMASK&&mask!=1))return -1;
    }
    /* Read all source channels before committing any destination channel. */
    const bool centroid=op==TGSI_OPCODE_INTERP_CENTROID;
    for (unsigned c = 0; !in->Instruction.Texture && c < 4; c++) if (mask & (1u << c)) {
        if (op == TGSI_OPCODE_RCP) {
            copy(b, 22 + c, 26);
            continue;
        }
        if (interpolation) {
            if(interpolation_source(b,&in->Src[0].Register,c,22+c,interpolation))return -1;
            continue;
        }
        if ((b->direct_textures || b->geometry_vertex || b->geometry_pixel_mask) && op == TGSI_OPCODE_MOV &&
            !in->Src[0].Register.Absolute && !in->Src[0].Register.Negate) {
            if (source(b, &in->Src[0], c, 22 + c, false)) return -1;
            continue;
        }
        const unsigned first = alu_source(b, &in->Src[0], c, 26, centroid);
        if (!first) return -1;
        if (derivative) fragment_quad_difference(b, 22 + c, first, horizontal);
        else if (op == TGSI_OPCODE_MOV || centroid) copy(b, 22 + c, first);
        else if (op == TGSI_OPCODE_INEG) {
            splat(b, 28, 0);
            word(b, vec(0x02, 0, 22 + c, first, 28));  /* vsub.vv */
        } else if (op == TGSI_OPCODE_IABS) {
            splat(b, 28, 0);
            word(b, vec(0x02, 0, 29, first, 28));  /* vsub.vv */
            word(b, vec(0x07, 0, 22 + c, 29, first));  /* vmax.vv */
        } else if (op == TGSI_OPCODE_ISSG) {
            splat(b, 28, 1);
            splat(b, 29, UINT32_MAX);
            word(b, vec(0x05, 0, 22 + c, 28, first));  /* vmin.vv */
            word(b, vec(0x07, 0, 22 + c, 29, 22 + c));  /* vmax.vv */
        } else if (compare.function) {
            const unsigned second = alu_source(b, &in->Src[1], c, 27, false);
            if (!second) return -1;
            splat(b, 28, UINT32_MAX);
            splat(b, 29, 0);
            copy(b, 22 + c, 29);
            compare_mask(b, compare, first, second);
            merge_mask(b, 22 + c, 28, 29);
        } else if(op==TGSI_OPCODE_UCMP){
            if(source(b,&in->Src[1],c,27,false)||source(b,&in->Src[2],c,28,false))return -1;
            copy(b,22+c,28);word(b,vec(0x19,3,0,0,first));word(b,vec(23,0,22+c,27,28)&~(1u<<25));
        }else if(op==TGSI_OPCODE_MAD || op==TGSI_OPCODE_FMA){
            const unsigned second = alu_source(b, &in->Src[1], c, 27, false);
            const unsigned third = alu_source(b, &in->Src[2], c, 28, false);
            if (!second || !third) return -1;
            /* Mesa's NIR-to-TGSI path encodes fused ffma as MAD. */
            copy(b, 22 + c, third);
            word(b, vec(0x2c, 1, 22 + c, second, first));
        }else if(convert!=99)word(b,vec(0x12,1,22+c,convert,first));
        else {
            const unsigned second = alu_source(b, &in->Src[1], c, 27, false);
            if (!second) return -1;
            word(b, vec(fn, f3, 22 + c, second, first));
        }
    }
    return commit_result(b, in, mask);
}
static int emit_mode(const void *tokens, const struct opengpu_native_uniform_layout *layout,
    struct opengpu_native_uniform_program *out,unsigned next_stage,
    struct opengpu_native_fragment_metadata_v2 *v2,
    const struct opengpu_native_tess_texture_link *texture,bool fragment_interpolation,
    struct opengpu_native_ordinary_fragment *ordinary, unsigned advanced_blend_modes,
    uint32_t *interpolation_version, bool force_joint_sample_interpolation,
    struct opengpu_native_fragment_buffer_usage *usage)
{
    struct build b = {.payload_offset = -1, .output_offset = -1}; struct tgsi_parse_context parse; int ended = 0;
    uint8_t observed[native_token_limit + 2] = {0};
    unsigned observed_blend_modes = 0;
    if (!tokens || !layout || !out || layout->stage > 1 || !layout->capacity ||
        layout->attributes > 16 || layout->varyings > 16 || layout->colors > 4 ||
        (layout->stage ? (layout->attributes || layout->point_size) : layout->colors != 0) ||
        (layout->point_size && next_stage != PIPE_SHADER_FRAGMENT) ||
        layout->capacity > UINT_MAX / (4u * 136u) ||
        (texture && !opengpu_checked_texture_link(texture)) ||
        packets_mode(tokens, layout->stage, v2 != NULL, texture != NULL,
            fragment_interpolation, ordinary != NULL, ordinary ? &b.broadcast_color : NULL, usage != NULL)) return -1;
    b.fragment_buffers = usage != NULL;
    b.cursor = &parse;
    b.layout = *layout; b.next = 2;b.v2=v2; b.texture=texture;
    b.direct_textures = texture && (ordinary || (!layout->stage && next_stage == PIPE_SHADER_FRAGMENT));
    if (b.direct_textures && observe_sample_components(tokens, observed)) return -1;
    b.geometry_pixel_mask = v2 && v2->abi_version == 10;
    b.fragment_interpolation=fragment_interpolation;
    b.ordinary_screen_linear=ordinary&&fragment_interpolation;
    b.force_joint_sample_interpolation=force_joint_sample_interpolation;
    b.center_inputs = ordinary ? ordinary->center_varyings : 0;
    b.geometry_vertex = !layout->stage && next_stage == PIPE_SHADER_GEOMETRY;
    b.tessellation_vertex = !layout->stage && next_stage == PIPE_SHADER_TESS_CTRL;
    word(&b, 0x01007557u); /* e32 VLMAX; decoder retains the task active mask. */
    word(&b, 0x00241393u); word(&b, 0x007083b3u); /* x7 = kernarg + 4*local base */
    word(&b, 0x00249293u); /* x5 = 4*trusted physical task capacity */
    if (tgsi_parse_init(&parse, tokens) != TGSI_PARSE_OK) return -1;
    while (!tgsi_parse_end_of_tokens(&parse)) {
        int ret = 0; if (ended) { b.failed = 1; break; }
        const unsigned position = parse.Position;
        tgsi_parse_token(&parse);
        switch (parse.FullToken.Token.Type) {
        case TGSI_TOKEN_TYPE_DECLARATION: ret = declaration(&b, &parse.FullToken.FullDeclaration); break;
        case TGSI_TOKEN_TYPE_IMMEDIATE:
            if (b.immediates == 16) { ret = -1; break; }
            for (unsigned c = 0; c < 4; c++) b.immediate[b.immediates][c] = parse.FullToken.FullImmediate.u[c].Uint;
            b.immediates++; break;
        case TGSI_TOKEN_TYPE_PROPERTY:
            if(v2){
                unsigned name=parse.FullToken.FullProperty.Property.PropertyName,value=parse.FullToken.FullProperty.u[0].Data;
                if(name==TGSI_PROPERTY_FS_BLEND_EQUATION_ADVANCED) {
                    if (!value || observed_blend_modes ||
                        (value & ~(OPENGPU_NATIVE_ADVANCED_BLEND_EQUATIONS << 1)) ||
                        (!ordinary && value != advanced_blend_modes))
                        ret = -1;
                    observed_blend_modes=value;
                }else if(name != TGSI_PROPERTY_FS_COLOR0_WRITES_ALL_CBUFS &&
                         value!=(name==TGSI_PROPERTY_FS_COORD_ORIGIN?TGSI_FS_COORD_ORIGIN_LOWER_LEFT:
                            TGSI_FS_COORD_PIXEL_CENTER_HALF_INTEGER))ret=-1;
            }else if (parse.FullToken.FullProperty.u[0].Data != next_stage) ret = -1;
            break;
        case TGSI_TOKEN_TYPE_INSTRUCTION:
            ret = instruction(&b, &parse.FullToken.FullInstruction, observed[position]);
            if (ret == 1) { ended = 1; ret = 0; } break;
        default: ret = -1;
        }
        if (ret < 0) { b.failed = 1; break; }
    }
    tgsi_parse_free(&parse);
    if(v2){
        /* ABI4 supplies one interpolation location per varying component. */
        if(b.default_varyings&b.explicit_centroid_varyings&~v2->centroid_mask)return -1;
        v2->centroid_mask|=b.explicit_centroid_varyings;
        for(unsigned i=0;i<32;i++)if(b.output_decl[i]&&b.output_kind[i]==TGSI_SEMANTIC_COLOR&&b.written[i]&&b.written[i]!=15)b.failed=1;
        unsigned control=1u|(b.depth<<1)|(b.p.color_mask<<2);
        if(b.sample_mask){word(&b,vec(9,3,30,15,30));word(&b,vec(0x25,3,30,7,30));
            splat(&b,31,control|64u);word(&b,vec(10,0,31,30,31));}
        else splat(&b,31,control);
        if (b.discards)
            word(&b, vec(9, 0, 31, fragment_keep_register, 31));
        store(&b,31,v2->input_arrays+4*layout->colors+1);
        v2->varying_mask=b.p.varying_mask;v2->output_color_mask=b.p.color_mask;
        v2->writes_depth=b.depth;v2->writes_sample_mask=b.sample_mask;
        memcpy(v2->constant_bytes,b.p.constant_bytes,sizeof(v2->constant_bytes));
        for(unsigned i=0;i<13;i++)v2->requires_uniform_owner|=!!b.p.constant_bytes[i];
    }else if (layout->stage) {
        splat(&b, 26, 1u | b.p.color_mask << 2);
        store(&b, 26, 7 + layout->varyings * 4 + layout->colors * 4);
    } else if (!b.position || b.written[b.position - 1] != 15 ||
               (layout->point_size && (!b.point_size_output || b.written[b.point_size_output - 1] != 1))) b.failed = 1;
    word(&b, 0x0330000fu); word(&b, 0x30500073u);
    if (!ended || b.failed || (!ordinary && observed_blend_modes != advanced_blend_modes) ||
        (layout->stage && !v2 && !b.p.color_mask)) return -1;
    if(ordinary){
        ordinary->samplers = b.p.samplers;
        ordinary->sample_varyings=b.sample_varyings&b.p.varying_mask;
        ordinary->center_varyings=b.default_varyings&~(b.sample_varyings|v2->flat_mask);
        ordinary->linear_mask=b.linear_mask&b.p.varying_mask;
        ordinary->interpolation_version=b.interpolation_version;
        ordinary->advanced_blend_modes = observed_blend_modes;
    }
    if (usage) {
        if (b.discards || !(b.usage.reads || b.usage.writes || b.usage.counter_reads ||
            opengpu_image_units(&b.usage.images))) return -1;
        *usage = b.usage;
    }
    if(interpolation_version)*interpolation_version=b.interpolation_version;
    *out = b.p; return 0;
}

static int emit_next(const void *tokens,const struct opengpu_native_uniform_layout *layout,
    struct opengpu_native_uniform_program *out,unsigned next_stage)
{ return emit_mode(tokens,layout,out,next_stage,NULL,NULL,false,NULL,0,NULL,false,NULL); }
int opengpu_native_fragment_emit_metadata(const void *tokens,unsigned token_words,
    struct opengpu_native_fragment_metadata_v2 *metadata,struct opengpu_native_uniform_program *out,
    const struct opengpu_native_tess_texture_link *texture, unsigned advanced_blend_modes,
    bool fragment_interpolation, bool force_joint_sample_interpolation, uint32_t *interpolation_version)
{
    struct tgsi_header h;
    if(!tokens||!metadata||!out||token_words<3||token_words>4098)return -1;
    memcpy(&h,tokens,4);if(h.HeaderSize!=2||h.BodySize!=token_words-2)return -1;
    struct opengpu_native_uniform_layout layout = {.stage = 1, .capacity = 128,
        .varyings = metadata->varying_slots, .colors = metadata->color_slots};
    return emit_mode(tokens,&layout,out,0,metadata,texture,fragment_interpolation,NULL,advanced_blend_modes,
        interpolation_version,force_joint_sample_interpolation,NULL);
}

static int compile_ordinary_fragment(const void *tokens,unsigned token_words,unsigned version,
    bool fragment_interpolation,uint64_t center_inputs,const struct opengpu_native_tess_texture_link *textures,
    struct opengpu_native_ordinary_fragment *out,bool buffers)
{
    struct tgsi_header header;
    const bool per_sample=version==OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE;
    const bool pixel_mask=version==OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_FRAGMENT_VERSION;
    if(!tokens||!out||token_words<3||token_words>4098)return -1;
    if(!per_sample&&!pixel_mask&&version!=OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD)return -1;
    if(center_inputs&&(!per_sample||!fragment_interpolation))return -1;
    memcpy(&header,tokens,sizeof(header));
    if(header.HeaderSize!=2||header.BodySize!=token_words-2)return -1;

    const struct opengpu_native_uniform_layout layout = {.stage = 1, .capacity = 128, .varyings = 16, .colors = 4};
    struct opengpu_native_sample_shader_layout sample;
    if(!opengpu_native_sample_shader_layout(OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE,
        layout.varyings,layout.colors,layout.capacity,&sample))return -1;
    const unsigned input_arrays=per_sample?sample.input_arrays:sample.sample_id_array+pixel_mask;
    const unsigned array_stride=sample.capacity*4;
    struct opengpu_native_ordinary_fragment compiled={.center_varyings=center_inputs,.program.metadata={
        .abi_version=version,.input_arrays=input_arrays,.array_stride=array_stride,
        .prefix_bytes=(input_arrays+4*layout.colors+2)*array_stride,
        .requires_sample_owner=per_sample,.thread_capacity=sample.capacity,
        .varying_slots=layout.varyings,.color_slots=layout.colors}};
    struct opengpu_native_uniform_program program;
    if(emit_mode(tokens,&layout,&program,0,&compiled.program.metadata,textures,fragment_interpolation,&compiled,0,NULL,false,
        buffers ? &compiled.buffers : NULL))return -1;
    if(center_inputs&~compiled.center_varyings)return -1;
    compiled.program.metadata.flat_mask&=program.varying_mask;
    compiled.program.metadata.centroid_mask&=program.varying_mask;
    memcpy(compiled.program.code,program.code,program.words*sizeof(program.code[0]));
    compiled.program.words=program.words;
    *out=compiled;
    return 0;
}
int opengpu_native_fragment_uniform_compile_buffers(const void *tokens,unsigned token_words,unsigned version,
    bool fragment_interpolation,uint64_t center_inputs,struct opengpu_native_ordinary_fragment *out)
{
    return compile_ordinary_fragment(tokens,token_words,version,fragment_interpolation,center_inputs,NULL,out,true);
}

int opengpu_native_fragment_uniform_compile_ordinary(const void *tokens,unsigned token_words,unsigned version,
    bool fragment_interpolation,uint64_t center_inputs,struct opengpu_native_ordinary_fragment *out)
{
    return compile_ordinary_fragment(tokens,token_words,version,fragment_interpolation,center_inputs,NULL,out,false);
}

static struct opengpu_native_tess_texture_link direct_texture_slots(const struct opengpu_native_tess_texture_link *linked)
{
    /* Mesa resolves API texture units to Gallium slots before setting the views.
     * Indirect operands also need the linked NIR array extents. */
    struct opengpu_native_tess_texture_link textures = {.samplers = UINT32_MAX};
    for (unsigned slot = 0; slot < OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE; ++slot) {
        textures.units[slot] = slot;
        if (linked && (linked->samplers & (UINT32_C(1) << slot)) && linked->units[slot] == slot)
            textures.array_remaining[slot] = linked->array_remaining[slot];
    }
    return textures;
}

int opengpu_native_fragment_uniform_compile_direct_textures(const void *tokens,unsigned token_words,
    unsigned version,bool fragment_interpolation,uint64_t center_inputs,
    const struct opengpu_native_tess_texture_link *linked,struct opengpu_native_ordinary_fragment *out)
{
    const struct opengpu_native_tess_texture_link textures = direct_texture_slots(linked);
    return compile_ordinary_fragment(tokens,token_words,version,fragment_interpolation,center_inputs,&textures,out,false);
}
int opengpu_native_fragment_uniform_compile_v2(const void *tokens,unsigned token_words,
    const struct opengpu_native_fragment_reflection_v2 *r,const struct opengpu_native_fragment_config_v2 *c,
    struct opengpu_native_fragment_program_v2 *out)
{
    struct opengpu_native_fragment_program_v2 p={0};struct opengpu_native_uniform_program program;
    struct tgsi_header h;
    if(!out||!tokens||token_words<3||token_words>4098||opengpu_native_fragment_metadata_init_v2(r,c,&p.metadata))return -1;
    memcpy(&h,tokens,4);
    if(h.HeaderSize!=2||h.BodySize!=token_words-2)return -1;
    struct opengpu_native_uniform_layout layout = {.stage = 1, .capacity = 128,
        .varyings = c->varying_slots, .colors = c->color_slots};
    if(emit_mode(tokens,&layout,&program,0,&p.metadata,NULL,false,NULL,0,NULL,false,NULL)||!opengpu_native_fragment_metadata_valid_v2(&p.metadata))return -1;
    p.words=program.words;memcpy(p.code,program.code,p.words*4);*out=p;return 0;
}
static int compile_next(const void *tokens, unsigned stage,
    unsigned capacity, struct opengpu_native_uniform_layout *out_layout,
    struct opengpu_native_uniform_program *out_program, unsigned next_stage,
    const struct opengpu_native_tess_texture_link *texture)
{
    struct opengpu_native_uniform_layout layout = {.stage=stage,.capacity=capacity};
    struct opengpu_native_uniform_program program;
    struct tgsi_parse_context parse;
    int failed = 0; unsigned next_count=0;
    if (!tokens || !out_layout || !out_program || stage > 1 || !capacity ||
        packets_mode(tokens, stage, false, texture != NULL, false, false, NULL, false) ||
        tgsi_parse_init(&parse,tokens) != TGSI_PARSE_OK) return -1;
    while (!tgsi_parse_end_of_tokens(&parse)) {
        tgsi_parse_token(&parse);
        if (parse.FullToken.Token.Type == TGSI_TOKEN_TYPE_PROPERTY &&
            parse.FullToken.FullProperty.Property.PropertyName == TGSI_PROPERTY_NEXT_SHADER) next_count++;
        if (parse.FullToken.Token.Type != TGSI_TOKEN_TYPE_DECLARATION) continue;
        const struct tgsi_full_declaration *d = &parse.FullToken.FullDeclaration;
        unsigned first = d->Range.First, last = d->Range.Last, count, *slots = NULL;
        if (first > last) { failed = 1; break; }
        count = last - first + 1;
        if (!stage && d->Declaration.File == TGSI_FILE_INPUT) {
            if (d->Declaration.Semantic || last >= 16) { failed = 1; break; }
            if (layout.attributes < last+1) layout.attributes = last+1;
        } else if ((d->Declaration.File == (stage ? TGSI_FILE_INPUT : TGSI_FILE_OUTPUT)) &&
            d->Declaration.Semantic && d->Semantic.Name == TGSI_SEMANTIC_GENERIC) {
            slots = &layout.varyings;
        } else if (!stage && next_stage == PIPE_SHADER_FRAGMENT && d->Declaration.File == TGSI_FILE_OUTPUT &&
            d->Declaration.Semantic && d->Semantic.Name == TGSI_SEMANTIC_PSIZE) {
            layout.point_size = true;
        } else if (stage && d->Declaration.File == TGSI_FILE_OUTPUT &&
            d->Declaration.Semantic && d->Semantic.Name == TGSI_SEMANTIC_COLOR) slots = &layout.colors;
        if (slots) {
            unsigned end = d->Semantic.Index + count;
            if (end > (slots == &layout.colors ? 4u : 16u)) { failed = 1; break; }
            if (*slots < end) *slots = end;
        }
    }
    tgsi_parse_free(&parse);
    if (failed || (next_stage != PIPE_SHADER_FRAGMENT && next_count != 1) ||
        emit_mode(tokens, &layout, &program, next_stage, NULL, texture, false, NULL, 0, NULL, false, NULL)) return -1;
    *out_layout = layout; *out_program = program; return 0;
}

/* Existing VS/FS entry points remain exactly NEXT_SHADER=FRAGMENT. */
int opengpu_native_uniform_emit(const void *tokens,const struct opengpu_native_uniform_layout *layout,
    struct opengpu_native_uniform_program *out)
{ return emit_next(tokens,layout,out,PIPE_SHADER_FRAGMENT); }
int opengpu_native_uniform_compile(const void *tokens,unsigned stage,unsigned capacity,
    struct opengpu_native_uniform_layout *layout,struct opengpu_native_uniform_program *out)
{ return compile_next(tokens,stage,capacity,layout,out,PIPE_SHADER_FRAGMENT,NULL); }

int opengpu_native_vertex_uniform_compile_direct_textures(const void *tokens, unsigned capacity,
    struct opengpu_native_uniform_layout *layout, struct opengpu_native_uniform_program *out)
{
    const struct opengpu_native_tess_texture_link textures = direct_texture_slots(NULL);
    return compile_next(tokens, 0, capacity, layout, out, PIPE_SHADER_FRAGMENT, &textures);
}

int opengpu_native_vertex_uniform_emit_direct_textures(const void *tokens,
    const struct opengpu_native_uniform_layout *layout, struct opengpu_native_uniform_program *out)
{
    if (!layout || layout->stage)
        return -1;
    const struct opengpu_native_tess_texture_link textures = direct_texture_slots(NULL);
    return emit_mode(tokens, layout, out, PIPE_SHADER_FRAGMENT, NULL, &textures, false, NULL, 0, NULL, false, NULL);
}
/* Explicit actual linked VS->TCS compiler. Identical VS SoA v1 word layout,
 * original NEXT_SHADER property retained; no token rewriting or public gate. */
int opengpu_native_vertex_tess_compile(const void *tokens,unsigned capacity,
    struct opengpu_native_uniform_layout *layout,struct opengpu_native_uniform_program *out)
{ return compile_next(tokens,0,capacity,layout,out,PIPE_SHADER_TESS_CTRL,NULL); }

int opengpu_native_vertex_tess_compile_checked_texture(const void *tokens, unsigned token_words, unsigned capacity,
    const struct opengpu_native_tess_texture_link *texture, struct opengpu_native_uniform_layout *layout,
    struct opengpu_native_uniform_program *out)
{
    struct tgsi_header header;
    if (!tokens || token_words < 3 || token_words > 4098 || !opengpu_checked_texture_link(texture))
        return -1;
    memcpy(&header, tokens, sizeof(header));
    if (header.HeaderSize != 2 || header.BodySize != token_words - 2)
        return -1;
    return compile_next(tokens, 0, capacity, layout, out, PIPE_SHADER_TESS_CTRL, texture);
}

int opengpu_native_vertex_geometry_compile(const void *tokens, unsigned token_words,
    unsigned capacity, struct opengpu_native_uniform_layout *layout,
    struct opengpu_native_uniform_program *out)
{
    struct tgsi_header header;
    if (!tokens || token_words < 3 || token_words > 4098)
        return -1;
    memcpy(&header, tokens, sizeof(header));
    if (header.HeaderSize != 2 || header.BodySize != token_words - 2)
        return -1;
    return compile_next(tokens, 0, capacity, layout, out, PIPE_SHADER_GEOMETRY, NULL);
}
