/* SPDX-License-Identifier: MIT */
/* Bounded 32-bit TGSI -> checked resources and canonical forward SIMT scopes. */
#include "opengpu_cs_emit.h"
#include "pipe/p_defines.h"
#include "tgsi/tgsi_parse.h"
#include "opengpu_buffer_views.h"
#include "opengpu_native_texture_tgsi.h"
#include "opengpu_shared_own_proof.h"
#include "opengpu_shader_validator.h"
#include <stdlib.h>
#include <string.h>

/* Shared address expressions are rematerialized, not assigned one physical
 * vector register each. Mesa CSE retains 32 stripe addresses plus ordinary
 * values across store/load phases. Keep that bounded analysis table separate
 * from the unchanged legacy declaration and v2..v21 register limits. */
#define CS_TEMPS 64u
#define CS_LEGACY_TEMPS 32u
#define CS_IMMS 32u
#define CS_LEGACY_IMMS 16u
#define CS_SYSTEMS 8u
#define CS_TOKENS 4096u

enum shared_expr_kind { EXPR_UNKNOWN, EXPR_CONSTANT, EXPR_LOCAL, EXPR_PEER };
struct shared_expr { unsigned kind, scale; uint32_t offset; };

struct build {
    struct opengpu_cs_program p;
    unsigned declared[CS_TEMPS], reg[CS_TEMPS][4], next_reg;
    unsigned sys_mask[CS_SYSTEMS], sys_name[CS_SYSTEMS], buffers;
    unsigned const_mask[13], const_first[13], const_last[13];
    unsigned address_declared, address_defined, resource_address;
    unsigned counters;
    uint32_t samplers, array_units, mip_units, multisample_units;
    struct opengpu_checked_texture_views sampler_views;
    const struct opengpu_native_tess_texture_link *texture_link;
    const unsigned *texture_observed;
    unsigned texture_position;
    int texture_coordinate_temp;
    unsigned texture_coordinate_component;
    unsigned recycle_temporaries;
    unsigned images, image_writable, image_target[4], image_atomics, image_float_exchange, compact_image_atomics;
    unsigned cf, cf_depth, cf_count, loop_depth, scoped_barrier, planned[CS_TEMPS][4];
    uint32_t imm[CS_IMMS][4];
    unsigned nimm;
    const struct opengpu_cs_shared *shared;
    struct shared_expr expr[CS_TEMPS][4];
    struct opengpu_shared_range ranges[CS_TEMPS][4];
    unsigned shared_declared, shared_used, shared_written, shared_visible;
    struct opengpu_shared_own_proof shared_own;
    unsigned shared_address_valid[2], shared_address_offset[2];
    int failed;
};

enum fp_form {
    FP_MOVE, FP_BINARY, FP_COMPARE, FP_FUSED, FP_FROM_INTEGER, FP_TO_INTEGER,
    FP_SQRT, FP_RECIPROCAL, FP_RECIPROCAL_SQRT,
};

struct fp_operation {
    enum fp_form form;
    unsigned sources, function;
};

static const struct fp_operation *compute_fp_operation(unsigned opcode)
{
    static const struct fp_operation operations[] = {
        [TGSI_OPCODE_MOV]  = {FP_MOVE, 1, 0},
        [TGSI_OPCODE_ADD]  = {FP_BINARY, 2, 0x00},
        [TGSI_OPCODE_MUL]  = {FP_BINARY, 2, 0x24},
        [TGSI_OPCODE_DIV]  = {FP_BINARY, 2, 0x20},
        [TGSI_OPCODE_MIN]  = {FP_BINARY, 2, 0x04},
        [TGSI_OPCODE_MAX]  = {FP_BINARY, 2, 0x06},
        [TGSI_OPCODE_FSEQ] = {FP_COMPARE, 2, 0x18},
        [TGSI_OPCODE_FSNE] = {FP_COMPARE, 2, 0x1c},
        [TGSI_OPCODE_FSLT] = {FP_COMPARE, 2, 0x1b},
        [TGSI_OPCODE_FSGE] = {FP_COMPARE, 2, 0x19},
        [TGSI_OPCODE_MAD]  = {FP_FUSED, 3, 0x2c},
        [TGSI_OPCODE_FMA]  = {FP_FUSED, 3, 0x2c},
        [TGSI_OPCODE_U2F]  = {FP_FROM_INTEGER, 1, 2},
        [TGSI_OPCODE_I2F]  = {FP_FROM_INTEGER, 1, 3},
        [TGSI_OPCODE_F2U]  = {FP_TO_INTEGER, 1, 6},
        [TGSI_OPCODE_F2I]  = {FP_TO_INTEGER, 1, 7},
        [TGSI_OPCODE_SQRT] = {FP_SQRT, 1, 0},
        [TGSI_OPCODE_RCP]  = {FP_RECIPROCAL, 1, 0},
        [TGSI_OPCODE_RSQ]  = {FP_RECIPROCAL_SQRT, 1, 0},
    };
    return opcode < ARRAY_SIZE(operations) && operations[opcode].sources ? &operations[opcode] : NULL;
}

static bool filtered_texture_opcode(unsigned opcode)
{
    return opcode == TGSI_OPCODE_TEX || opcode == TGSI_OPCODE_TXL || opcode == TGSI_OPCODE_TXL2;
}

/* Existing checked storage word RMW operation IDs, not global pointer AMOs. */
static int storage_atomic_operation(unsigned op)
{
    switch(op) {
    case TGSI_OPCODE_ATOMXCHG: return 0;
    case TGSI_OPCODE_ATOMUADD: return 1;
    case TGSI_OPCODE_ATOMXOR: return 2;
    case TGSI_OPCODE_ATOMOR: return 3;
    case TGSI_OPCODE_ATOMAND: return 4;
    case TGSI_OPCODE_ATOMIMIN: return 5;
    case TGSI_OPCODE_ATOMIMAX: return 6;
    case TGSI_OPCODE_ATOMUMIN: return 7;
    case TGSI_OPCODE_ATOMUMAX: return 8;
    case TGSI_OPCODE_ATOMCAS: return 9;
    default: return -1;
    }
}

static void word(struct build *b, uint32_t insn)
{
    if (b->p.words == 512) { b->failed = 1; return; }
    b->p.code[b->p.words++] = insn;
}

static uint32_t vec(unsigned fn, unsigned f3, unsigned rd, unsigned a, unsigned z)
{
    return fn << 26 | 1u << 25 | z << 20 | a << 15 | f3 << 12 | rd << 7 | 0x57u;
}

static void copy(struct build *b, unsigned to, unsigned from)
{
    word(b, vec(0, 4, to, 0, from)); /* vadd.vx to,from,x0 */
}

static void scalar(struct build *b, uint32_t value)
{
    uint32_t high = (value + 0x800u) & 0xfffff000u;
    uint32_t low = value & 0xfffu;
    if (high) word(b, high | 10u << 7 | 0x37u);
    if (low || !high)
        word(b, low << 20 | (high ? 10u : 0u) << 15 | 10u << 7 | 0x13u);
}

static void splat(struct build *b, unsigned reg, uint32_t value)
{
    /* Image RMW sequences otherwise spend two or three words per small
     * coordinate/selector constant and exhaust the unchanged 512-word bound.
     * VMV.V.I carries a signed five-bit literal; legacy programs keep their
     * existing word stream. x10 is only scalar()'s explicit scratch output. */
    if (b->compact_image_atomics && (value <= 15 || value >= UINT32_C(0xfffffff0))) {
        word(b,vec(0x17,3,reg,value&31,0));
        return;
    }
    scalar(b, value);
    word(b, vec(0x17, 4, reg, 10, 0));
}

/* Validate packet extents before the real Mesa parser touches optional fields. */
static int packets(const struct tgsi_token *t, bool linked, bool *sampler_array, bool *checked_sample)
{
    struct tgsi_header h;
    struct tgsi_processor processor;
    unsigned pos, end;
    memcpy(&h, t, 4);
    if (h.HeaderSize != 2 || !h.BodySize || h.BodySize > CS_TOKENS) return -1;
    memcpy(&processor, t + 1, 4);
    if (processor.Processor != PIPE_SHADER_COMPUTE || processor.Padding) return -1;
    end = 2 + h.BodySize;
    for (pos = 2; pos < end;) {
        struct tgsi_token token;
        unsigned n, q, i;
        memcpy(&token, t + pos, 4);
        n = token.NrTokens;
        if (token.Type == TGSI_TOKEN_TYPE_IMMEDIATE) {
            struct tgsi_immediate imm;
            memcpy(&imm, t + pos, 4);
            n = imm.NrTokens;
            if (n != 5 || imm.Padding ||
                (imm.DataType != TGSI_IMM_UINT32 && imm.DataType != TGSI_IMM_INT32 &&
                 imm.DataType != TGSI_IMM_FLOAT32)) return -1;
        } else if (token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
            struct tgsi_declaration d;
            memcpy(&d, t + pos, 4);
            if (d.Interpolate || d.Array || d.Atomic || d.Padding ||
                (d.File == TGSI_FILE_MEMORY ? d.MemType != TGSI_MEMORY_TYPE_SHARED : d.MemType != 0)) return -1;
            if (d.File == TGSI_FILE_CONSTANT || d.File == TGSI_FILE_HW_ATOMIC) {
                struct tgsi_declaration_dimension dim;
                if (!d.Dimension || d.Semantic || n != 3 || n > end - pos) return -1;
                memcpy(&dim, t + pos + 2, 4);
                if (dim.Padding || dim.Index2D > (d.File == TGSI_FILE_CONSTANT ? 12u : 0u)) return -1;
            } else if (d.File == TGSI_FILE_SAMPLER_VIEW || d.File == TGSI_FILE_IMAGE) {
                if (d.Dimension || d.Semantic || n != 3 || n > end - pos) return -1;
            } else if ((d.File != TGSI_FILE_TEMPORARY && d.File != TGSI_FILE_BUFFER &&
                        d.File != TGSI_FILE_SAMPLER && d.File != TGSI_FILE_MEMORY &&
                        d.File != TGSI_FILE_SYSTEM_VALUE && d.File != TGSI_FILE_ADDRESS) || d.Dimension ||
                       n != 2u + d.Semantic) return -1;
        } else if (token.Type == TGSI_TOKEN_TYPE_PROPERTY) {
            struct tgsi_property p;
            memcpy(&p, t + pos, 4);
            if (p.NrTokens != 2 || p.Padding) return -1;
        } else if (token.Type == TGSI_TOKEN_TYPE_INSTRUCTION) {
            struct tgsi_instruction insn;
            memcpy(&insn, t + pos, 4);
            /* TGSI instruction NrTokens counts its following tokens, unlike
             * declaration/immediate/property lengths, which include the head. */
            n = 1u + insn.NrTokens;
            bool loop_label = insn.Opcode == TGSI_OPCODE_BGNLOOP || insn.Opcode == TGSI_OPCODE_ENDLOOP;
            const bool gather_instruction = linked && insn.Texture && insn.Opcode == TGSI_OPCODE_TG4;
            const bool filtered_instruction = linked && insn.Texture && filtered_texture_opcode(insn.Opcode);
            const unsigned texture_sources = opengpu_checked_texture_sources(insn.Opcode);
            const struct fp_operation *fp = compute_fp_operation(insn.Opcode);
            if ((insn.Label && !loop_label && insn.Opcode != TGSI_OPCODE_UIF && insn.Opcode != TGSI_OPCODE_ELSE) ||
                insn.Padding || (insn.Memory && insn.Texture) ||
                (insn.Saturate && (!fp || fp->form == FP_TO_INTEGER || fp->form == FP_COMPARE)) ||
                insn.NumDstRegs > 1 ||
                insn.NumSrcRegs > (fp ? fp->sources : insn.Opcode == TGSI_OPCODE_ATOMCAS ? 4u :
                    storage_atomic_operation(insn.Opcode) >= 0 || insn.Opcode == TGSI_OPCODE_UCMP ? 3u :
                    gather_instruction || filtered_instruction ? texture_sources : 2u)) return -1;
            if (n > end - pos) return -1;
            q = pos + 1;
            if (insn.Label) {
                struct tgsi_instruction_label label;
                if (q >= pos + n) return -1;
                memcpy(&label, t + q++, 4);
                if (label.Padding || (loop_label && label.Label)) return -1;
            }
            if (insn.Texture) {
                struct tgsi_instruction_texture tex;
                if (q >= pos + n) return -1;
                memcpy(&tex, t + q++, 4);
                if (filtered_instruction) {
                    struct opengpu_checked_gather_shape shape;
                    if (!opengpu_checked_gather_decode_shape(tex.Texture, &shape) || shape.shadow)
                        return -1;
                }
                if (gather_instruction || filtered_instruction ||
                    (linked && opengpu_checked_texture_multisample(tex.Texture))) {
                    if (!opengpu_checked_texture_token(insn.Opcode, &tex) ||
                        !opengpu_checked_texture_offsets(t + q, pos + n - q, tex.NumOffsets)) return -1;
                    q += tex.NumOffsets;
                    *checked_sample = true;
                } else if (tex.Texture != TGSI_TEXTURE_BUFFER || tex.NumOffsets || tex.Padding ||
                    (insn.Opcode != TGSI_OPCODE_TXF && insn.Opcode != TGSI_OPCODE_TXF_LZ &&
                     insn.Opcode != TGSI_OPCODE_TXQ)) return -1;
            }
            if (insn.Memory && q >= pos + n) return -1;
            q += insn.Memory;
            for (i = 0; i < insn.NumDstRegs; i++, q++) {
                struct tgsi_dst_register dst;
                if (q >= pos + n) return -1;
                memcpy(&dst, t + q, 4);
                if (dst.Indirect || dst.Dimension || dst.Padding) return -1;
            }
            for (i = 0; i < insn.NumSrcRegs; i++, q++) {
                struct tgsi_src_register src;
                if (q >= pos + n) return -1;
                memcpy(&src, t + q, 4);
                if ((src.Absolute || src.Negate) && (!fp || fp->form == FP_FROM_INTEGER)) return -1;
                if (src.Indirect) {
                    struct tgsi_ind_register ind;
                    const bool sampler = linked && insn.Texture && src.File == TGSI_FILE_SAMPLER &&
                        i == texture_sources - 1;
                    if ((!sampler && src.File != TGSI_FILE_CONSTANT && src.File != TGSI_FILE_HW_ATOMIC) ||
                        ++q >= pos + n) return -1;
                    memcpy(&ind, t + q, 4);
                    if (sampler || src.File == TGSI_FILE_HW_ATOMIC) {
                        if (!opengpu_checked_sampler_indirect(&ind)) return -1;
                    } else if (ind.File != TGSI_FILE_ADDRESS || ind.Index || ind.Swizzle || ind.ArrayID) return -1;
                    *sampler_array |= sampler;
                }
                if (src.File == TGSI_FILE_CONSTANT || src.File == TGSI_FILE_HW_ATOMIC) {
                    struct tgsi_dimension dim;
                    if (!src.Dimension || ++q >= pos + n) return -1;
                    memcpy(&dim, t + q, 4);
                    if (dim.Indirect || dim.Dimension || dim.Padding ||
                        dim.Index < 0 || dim.Index > (src.File == TGSI_FILE_CONSTANT ? 12 : 0)) return -1;
                } else if (src.Dimension) return -1;
            }
            if (q != pos + n) return -1;
        } else return -1;
        if (!n || n > end - pos) return -1;
        pos += n;
    }
    return 0;
}

static int declaration(struct build *b, const struct tgsi_full_declaration *d)
{
    unsigned first = d->Range.First, last = d->Range.Last, i;
    unsigned mask = d->Declaration.UsageMask;
    if (!mask || first > last) return -1;
    switch (d->Declaration.File) {
    case TGSI_FILE_HW_ATOMIC:
        if (last >= 8 || mask != 15 || !d->Declaration.Dimension || d->Dim.Index2D ||
            d->Declaration.Semantic || b->cf) return -1;
        for (i = first; i <= last; i++) {
            if (b->counters & (1u << i)) return -1;
            b->counters |= 1u << i;
        }
        if (b->p.counter_bytes < (last + 1) * 4) b->p.counter_bytes = (last + 1) * 4;
        return 0;
    case TGSI_FILE_MEMORY:
        if (!b->shared || first != TGSI_MEMORY_TYPE_SHARED || last != first || d->Declaration.Semantic ||
            d->Declaration.MemType != TGSI_MEMORY_TYPE_SHARED || b->shared_declared) return -1;
        b->shared_declared = 1;
        return 0;
    case TGSI_FILE_SAMPLER:
        if (last >= 32 || d->Declaration.Semantic) return -1;
        for (i = first; i <= last; i++) {
            if (b->samplers & (UINT32_C(1) << i)) return -1;
            b->samplers |= UINT32_C(1) << i;
        }
        return 0;
    case TGSI_FILE_SAMPLER_VIEW: {
        unsigned type = d->SamplerView.ReturnTypeX, kind;
        if (last >= 32 || (!b->texture_link && d->SamplerView.Resource != TGSI_TEXTURE_BUFFER) ||
            type != d->SamplerView.ReturnTypeY || type != d->SamplerView.ReturnTypeZ ||
            type != d->SamplerView.ReturnTypeW) return -1;
        if (type == TGSI_RETURN_TYPE_FLOAT) kind = 0;
        else if (type == TGSI_RETURN_TYPE_UINT) kind = 1;
        else if (type == TGSI_RETURN_TYPE_SINT) kind = 2;
        else return -1;
        if (opengpu_checked_texture_view(&b->sampler_views, first, last, d->SamplerView.Resource)) return -1;
        for (i = first; i <= last; i++)
            b->p.texture_kind[i] = kind;
        return 0;
    }
    case TGSI_FILE_IMAGE: {
        int format = opengpu_buffer_image_format(d->Image.Format);
        unsigned target;
        switch (d->Image.Resource) {
        case TGSI_TEXTURE_2D: target = 0; break;
        case TGSI_TEXTURE_2D_ARRAY: target = 1; break;
        case TGSI_TEXTURE_CUBE: target = 2; break;
        case TGSI_TEXTURE_3D: target = 3; break;
        case TGSI_TEXTURE_BUFFER: target = 5; break;
        default: return -1;
        }
        if (last >= 4 ||
            d->Image.Raw || d->Image.Padding || format < 0) return -1;
        for (i = first; i <= last; i++) {
            if (b->images & (1u << i)) return -1;
            b->images |= 1u << i;
            if (d->Image.Writable) b->image_writable |= 1u << i;
            b->p.image_format[i] = (unsigned)format;
            b->image_target[i] = target;
        }
        return 0;
    }
    case TGSI_FILE_ADDRESS:
        if (first || (last != 0 && last != 2) || !(mask & 1) ||
            d->Declaration.Semantic || b->address_declared ||
            (last == 2 && !b->counters && !b->texture_link)) return -1;
        b->address_declared = last == 2 ? 5 : 1;
        return 0;
    case TGSI_FILE_CONSTANT:
        i = d->Dim.Index2D;
        if (i > 12 || last >= (i ? 1024u : 256u) || b->const_mask[i]) return -1;
        b->const_mask[i] = mask;
        b->const_first[i] = first;
        b->const_last[i] = last;
        return 0;
    case TGSI_FILE_TEMPORARY:
        if (last >= (b->shared ? CS_TEMPS : CS_LEGACY_TEMPS) || d->Declaration.Semantic) return -1;
        for (i = first; i <= last; i++) {
            if (b->declared[i]) return -1;
            b->declared[i] = mask;
        }
        return 0;
    case TGSI_FILE_BUFFER:
        if (last >= 4 || d->Declaration.Semantic) return -1;
        for (i = first; i <= last; i++) {
            if (b->buffers & (1u << i)) return -1;
            b->buffers |= 1u << i;
        }
        return 0;
    case TGSI_FILE_SYSTEM_VALUE:
        if (!d->Declaration.Semantic || first != last || last >= CS_SYSTEMS ||
            d->Semantic.Index || d->Semantic.StreamX || d->Semantic.StreamY ||
            d->Semantic.StreamZ || d->Semantic.StreamW || b->sys_mask[first]) return -1;
        if (d->Semantic.Name != TGSI_SEMANTIC_THREAD_ID &&
            d->Semantic.Name != TGSI_SEMANTIC_BLOCK_ID &&
            d->Semantic.Name != TGSI_SEMANTIC_BLOCK_SIZE &&
            d->Semantic.Name != TGSI_SEMANTIC_GRID_SIZE) return -1;
        b->sys_mask[first] = mask;
        b->sys_name[first] = d->Semantic.Name;
        return 0;
    default: return -1;
    }
}

static unsigned swizzle(const struct tgsi_src_register *s, unsigned c)
{
    unsigned v[] = {s->SwizzleX, s->SwizzleY, s->SwizzleZ, s->SwizzleW};
    return v[c];
}

/* Only affine local-ID stripes and the validator's exact adjacent-warp XOR
 * earn a scalar shared address. Unknown, masked or data-derived addresses
 * never acquire provenance merely because their numeric range looks small. */
static struct shared_expr expression(const struct build *b,
    const struct tgsi_full_src_register *full, unsigned component)
{
    const struct tgsi_src_register *s = &full->Register;
    unsigned c = swizzle(s, component), index = (unsigned)s->Index;
    struct shared_expr unknown = {0};
    if (!b->shared || s->Index < 0) return unknown;
    if (s->File == TGSI_FILE_TEMPORARY && index < CS_TEMPS) return b->expr[index][c];
    if (s->File == TGSI_FILE_IMMEDIATE && index < b->nimm)
        return (struct shared_expr){EXPR_CONSTANT, 0, b->imm[index][c]};
    if (s->File != TGSI_FILE_SYSTEM_VALUE || index >= CS_SYSTEMS || c >= 3 ||
        !(b->sys_mask[index] & (1u << c))) return unknown;
    if (b->sys_name[index] == TGSI_SEMANTIC_BLOCK_SIZE && b->p.fixed_block[c])
        return (struct shared_expr){EXPR_CONSTANT, 0, b->p.fixed_block[c]};
    if (b->sys_name[index] == TGSI_SEMANTIC_THREAD_ID &&
        b->p.fixed_block[0] && b->p.fixed_block[1] == 1 && b->p.fixed_block[2] == 1)
        return c ? (struct shared_expr){EXPR_CONSTANT, 0, 0} :
                   (struct shared_expr){EXPR_LOCAL, 1, 0};
    return unknown;
}

static struct shared_expr expression_op(unsigned op, struct shared_expr a,
                                        struct shared_expr z, unsigned items, unsigned lanes)
{
    struct shared_expr unknown = {0};
    if (op == TGSI_OPCODE_MOV) return a;
    if (op == TGSI_OPCODE_INEG)
        return a.kind == EXPR_CONSTANT ? (struct shared_expr){EXPR_CONSTANT, 0, 0u - a.offset} : unknown;
    if (!a.kind || !z.kind) return unknown;
    if (a.kind == EXPR_CONSTANT && z.kind == EXPR_CONSTANT) {
        uint32_t value;
        switch (op) {
        case TGSI_OPCODE_UADD: value = a.offset + z.offset; break;
        case TGSI_OPCODE_UMUL: value = a.offset * z.offset; break;
        case TGSI_OPCODE_SHL: value = a.offset << (z.offset & 31); break;
        case TGSI_OPCODE_USHR: value = a.offset >> (z.offset & 31); break;
        case TGSI_OPCODE_AND: value = a.offset & z.offset; break;
        case TGSI_OPCODE_OR: value = a.offset | z.offset; break;
        case TGSI_OPCODE_XOR: value = a.offset ^ z.offset; break;
        default: return unknown;
        }
        return (struct shared_expr){EXPR_CONSTANT, 0, value};
    }
    if ((op == TGSI_OPCODE_UADD || op == TGSI_OPCODE_UMUL || op == TGSI_OPCODE_XOR) &&
        a.kind == EXPR_CONSTANT) { struct shared_expr tmp = a; a = z; z = tmp; }
    if ((a.kind != EXPR_LOCAL && a.kind != EXPR_PEER) || z.kind != EXPR_CONSTANT) return unknown;
    if (op == TGSI_OPCODE_UADD) {
        uint64_t sum = (uint64_t)a.offset + z.offset;
        if (sum <= UINT32_MAX) { a.offset = (uint32_t)sum; return a; }
    } else if ((op == TGSI_OPCODE_SHL && z.offset == 2) ||
               (op == TGSI_OPCODE_UMUL && z.offset == 4)) {
        if (a.scale == 1 && a.offset <= UINT32_MAX / 4) {
            a.scale = 4; a.offset *= 4; return a;
        }
    } else if (op == TGSI_OPCODE_XOR && a.kind == EXPR_LOCAL && !a.offset &&
               lanes == 16 && items == 128 && z.offset == a.scale * lanes) {
        a.kind = EXPR_PEER; return a;
    }
    return unknown;
}

static struct opengpu_shared_range source_range(const struct build *b,
    const struct tgsi_full_src_register *src, unsigned component)
{
    struct shared_expr e = expression(b, src, component);
    if (e.kind == EXPR_CONSTANT) return opengpu_range_constant(e.offset);
    if (e.kind == EXPR_LOCAL || e.kind == EXPR_PEER) {
        uint64_t end = (uint64_t)e.offset + (b->p.fixed_block[0] - 1ull) * e.scale;
        if (end <= UINT32_MAX && b->p.fixed_block[0])
            return (struct opengpu_shared_range){e.offset, (uint32_t)end,
                e.scale == 4 ? (~e.offset & 3u) : 0u, 1};
    }
    const struct tgsi_src_register *s = &src->Register;
    if (s->File == TGSI_FILE_TEMPORARY && s->Index >= 0 && (unsigned)s->Index < CS_TEMPS)
        return b->ranges[s->Index][swizzle(s, component)];
    return (struct opengpu_shared_range){0};
}

static struct opengpu_shared_range range_op(unsigned op,
    struct opengpu_shared_range a, struct opengpu_shared_range z)
{
    if (op == TGSI_OPCODE_MOV) return a;
    unsigned n;
    switch (op) {
    case TGSI_OPCODE_UADD: n = OPENGPU_RANGE_ADD; break;
    case TGSI_OPCODE_UMUL: n = OPENGPU_RANGE_MUL; break;
    case TGSI_OPCODE_AND: n = OPENGPU_RANGE_AND; break;
    case TGSI_OPCODE_OR: n = OPENGPU_RANGE_OR; break;
    case TGSI_OPCODE_XOR: n = OPENGPU_RANGE_XOR; break;
    case TGSI_OPCODE_SHL: n = OPENGPU_RANGE_SHL; break;
    case TGSI_OPCODE_USHR: n = OPENGPU_RANGE_SHR; break;
    default: return (struct opengpu_shared_range){0};
    }
    return opengpu_range_eval(n, a, z);
}

static void materialize(struct build *b, struct shared_expr e, unsigned to)
{
    if (e.kind == EXPR_CONSTANT) { splat(b, to, e.offset); return; }
    copy(b, to, 1);
    if (e.kind == EXPR_PEER) {
        scalar(b, b->shared->lanes);
        word(b, vec(11, 4, to, 10, to));
    }
    if (e.scale == 4) word(b, vec(0x25, 3, to, 2, to));
    if (e.offset) { scalar(b, e.offset); word(b, vec(0, 4, to, 10, to)); }
}

static int source(struct build *b, const struct tgsi_full_src_register *full,
                  unsigned component, unsigned to)
{
    const struct tgsi_src_register *s = &full->Register;
    unsigned c = swizzle(s, component), i = (unsigned)s->Index;
    if (s->Index < 0) return -1;
    switch (s->File) {
    case TGSI_FILE_CONSTANT: {
        unsigned slot = (unsigned)full->Dimension.Index, bytes = i * 16 + c * 4 + 4;
        if (slot > 12 || !(b->const_mask[slot] & (1u << c)) ||
            i < b->const_first[slot] || i > b->const_last[slot]) return -1;
        if (s->Indirect) {
            if (!(b->address_defined & 1)) return -1;
            /* v30 retains the complete UARL value across other sources and
             * TEMP rewrites. Check it before <<4 or base addition; invalid
             * lanes use an aligned offset beyond every supported CB view. */
            scalar(b, 4);
            word(b, vec(0x25, 4, to, 10, 30));
            scalar(b, bytes - 4);
            word(b, vec(0, 4, to, 10, to));
            splat(b, 31, 0x4000u);
            scalar(b, b->const_last[slot] - i);
            word(b, vec(0x1c, 4, 0, 10, 30));
            word(b, vec(0x17, 0, 31, to, 31) & ~(1u << 25));
            bytes = b->const_last[slot] * 16 + c * 4 + 4;
        } else splat(b, 31, bytes - 4);
        /* Reuse the load destination for its selector after the byte offset
         * is ready; persistent ADDR0(v30) and all other operands stay intact. */
        splat(b, to, slot ? slot - 1 : 31);
        word(b, 7u << 26 | 1u << 25 | 31u << 20 | to << 15 | to << 7 | 0x2bu);
        if (b->p.constant_bytes[slot] < bytes) b->p.constant_bytes[slot] = bytes;
        return 0;
    }
    case TGSI_FILE_TEMPORARY:
        if (i < CS_TEMPS && b->shared && b->expr[i][c].kind) {
            materialize(b, b->expr[i][c], to); return 0;
        }
        if (i >= CS_TEMPS || !b->reg[i][c]) return -1;
        copy(b, to, b->reg[i][c]);
        return 0;
    case TGSI_FILE_IMMEDIATE:
        if (i >= b->nimm) return -1;
        splat(b, to, b->imm[i][c]);
        return 0;
    case TGSI_FILE_SYSTEM_VALUE:
        if (i >= CS_SYSTEMS || c >= 3 || !(b->sys_mask[i] & (1u << c))) return -1;
        switch (b->sys_name[i]) {
        case TGSI_SEMANTIC_BLOCK_ID:
            word(b, vec(0x17, 4, to, 2 + c, 0)); break;
        case TGSI_SEMANTIC_BLOCK_SIZE:
            word(b, vec(0x17, 4, to, 5 + c, 0)); break;
        case TGSI_SEMANTIC_THREAD_ID:
            if (!c) word(b, vec(0x22, 6, to, 5, 1));
            else {
                word(b, vec(0x20, 6, to, 5, 1));
                word(b, vec(c == 1 ? 0x22 : 0x20, 6, to, 6, to));
            }
            break;
        case TGSI_SEMANTIC_GRID_SIZE:
            word(b, (4u * c) << 20 | 1u << 15 | 2u << 12 | 10u << 7 | 0x03u);
            word(b, vec(0x17, 4, to, 10, 0)); break;
        default: return -1;
        }
        return 0;
    default: return -1;
    }
}

static int source_register(struct build *b, const struct tgsi_full_src_register *full,
                           unsigned component, unsigned scratch, unsigned *reg)
{
    const struct tgsi_src_register *s = &full->Register;
    unsigned index = (unsigned)s->Index, c = swizzle(s, component);
    struct shared_expr e = expression(b, full, component);
    if (b->shared && e.kind == EXPR_LOCAL && e.scale == 1 && !e.offset) {
        *reg = 1; return 0;
    }
    /* ALU sources can read resident temporaries directly. All destination
     * channels are still staged before the instruction commits them. */
    if (!e.kind && s->File == TGSI_FILE_TEMPORARY &&
        s->Index >= 0 && index < CS_TEMPS && b->reg[index][c]) {
        *reg = b->reg[index][c]; return 0;
    }
    *reg = scratch;
    return source(b, full, component, scratch);
}

/* A symbolic TEMP is fully represented by expr and is rematerialized on
 * every use. Its old physical slot is only a hint, never a live value. Keep
 * the existing direct-load/copy shape, but reacquire any hinted slot before
 * turning the TEMP back into a resident value. Counter ADDR2 is an independent
 * persistent owner even when no ordinary TEMP names that register. */
static unsigned temporary_register(struct build *b, unsigned hint)
{
    if (!b->shared && !b->recycle_temporaries) return b->next_reg <= 21 ? b->next_reg++ : 0;
    uint32_t used = b->resource_address ? UINT32_C(1) << b->resource_address : 0;
    for (unsigned t = 0; t < CS_TEMPS; ++t)
        for (unsigned c = 0; c < 4; ++c)
            if ((!b->shared || !b->expr[t][c].kind) && b->reg[t][c]) used |= UINT32_C(1) << b->reg[t][c];
    if (hint >= 2 && hint <= 21 && !(used & (UINT32_C(1) << hint))) return hint;
    for (unsigned r = 2; r <= 21; ++r) if (!(used & (UINT32_C(1) << r))) return r;
    return 0;
}

static int resident_destination(struct build *b, unsigned t, unsigned c)
{
    if (b->cf) {
        if (b->shared && !b->planned[t][c] && b->next_reg <= 21)
            b->planned[t][c] = b->next_reg++;
        b->reg[t][c] = b->planned[t][c];
    }
    else if (b->shared && b->expr[t][c].kind)
        b->reg[t][c] = temporary_register(b, b->reg[t][c]);
    else if (!b->reg[t][c])
        b->reg[t][c] = b->cf ? b->planned[t][c] : temporary_register(b, 0);
    b->expr[t][c] = (struct shared_expr){0};
    b->ranges[t][c] = (struct opengpu_shared_range){0};
    return b->reg[t][c] ? 0 : -1;
}

static int destination(struct build *b, const struct tgsi_dst_register *d)
{
    unsigned c, i = (unsigned)d->Index;
    if (d->Index < 0 || i >= CS_TEMPS || d->File != TGSI_FILE_TEMPORARY ||
        !d->WriteMask || (d->WriteMask & ~b->declared[i])) return -1;
    /* Results are staged in v26..29 before any temp is overwritten, preserving
     * parallel TGSI writemasks/swizzles even when destination aliases a source. */
    for (c = 0; c < 4; c++) if (d->WriteMask & (1u << c)) {
        if (resident_destination(b, i, c)) return -1;
        copy(b, b->reg[i][c], 26 + c);
    }
    return 0;
}

static int fp_source_register(struct build *b, const struct tgsi_full_src_register *src,
    unsigned component, unsigned scratch, unsigned *reg)
{
    if (source_register(b, src, component, scratch, reg)) return -1;
    if (src->Register.Absolute) {
        word(b, vec(0x0a, 1, scratch, *reg, *reg)); /* vfsgnjx clears the sign. */
        *reg = scratch;
    }
    if (src->Register.Negate) {
        word(b, vec(0x09, 1, scratch, *reg, *reg)); /* vfsgnjn flips the sign. */
        *reg = scratch;
    }
    return 0;
}

static int fp_instruction(struct build *b, const struct tgsi_full_instruction *in, const struct fp_operation *fp)
{
    const struct tgsi_dst_register *dst = &in->Dst[0].Register;
    if (in->Instruction.NumSrcRegs != fp->sources) return -1;
    const bool replicate = fp->form == FP_SQRT || fp->form == FP_RECIPROCAL || fp->form == FP_RECIPROCAL_SQRT;
    unsigned replicated = 0;
    for (unsigned c = 0; c < 4; ++c) if (dst->WriteMask & (1u << c)) {
        unsigned operands[3];
        const unsigned result = 26 + c;
        if (replicated) {
            copy(b, result, replicated);
            continue;
        }
        for (unsigned s = 0; s < fp->sources; ++s)
            if (fp_source_register(b, &in->Src[s], replicate ? 0 : c, 22 + s, &operands[s])) return -1;
        const unsigned left = operands[0];
        switch (fp->form) {
        case FP_MOVE:
            copy(b, result, left);
            break;
        case FP_BINARY:
            word(b, vec(fp->function, 1, result, operands[1], left));
            break;
        case FP_COMPARE: {
            const unsigned right = operands[1];
            const bool reverse = in->Instruction.Opcode == TGSI_OPCODE_FSGE;
            word(b, vec(fp->function, 1, 0, reverse ? left : right, reverse ? right : left));
            splat(b, result, 0);
            word(b, vec(0x17, 3, result, 31, result) & ~(1u << 25));
            break;
        }
        case FP_FUSED:
            /* Mesa encodes ffma as MAD. vfmacc reads its old destination. */
            copy(b, result, operands[2]);
            word(b, vec(fp->function, 1, result, operands[1], left));
            break;
        case FP_FROM_INTEGER:
        case FP_TO_INTEGER:
            word(b, vec(0x12, 1, result, fp->function, left));
            break;
        case FP_SQRT:
            word(b, vec(0x13, 1, result, 0, left));
            break;
        case FP_RECIPROCAL:
        case FP_RECIPROCAL_SQRT:
            if (fp->form == FP_RECIPROCAL_SQRT)
                word(b, vec(0x13, 1, result, 0, left));
            splat(b, 23, 0x3f800000u);
            word(b, vec(0x20, 1, result, fp->form == FP_RECIPROCAL ? left : result, 23));
            break;
        }
        if (replicate) replicated = result;
    }
    if (in->Instruction.Saturate) {
        splat(b, 22, 0);
        splat(b, 23, 0x3f800000u);
        for (unsigned c = 0; c < 4; ++c) if (dst->WriteMask & (1u << c)) {
            const unsigned result = 26 + c;
            word(b, vec(0x06, 1, result, 22, result));
            word(b, vec(0x04, 1, result, 23, result));
        }
    }
    /* destination clears shared address provenance for every written component. */
    return destination(b, dst);
}

static void storage(struct build *b, unsigned fn, unsigned rd, unsigned a, unsigned z)
{
    word(b, fn << 26 | 1u << 25 | z << 20 | a << 15 | rd << 7 | 0x2bu);
}

static void resource_word(struct build *b, unsigned fn, unsigned f3,
                          unsigned rd, unsigned a, unsigned z)
{
    word(b, fn << 26 | 1u << 25 | z << 20 | a << 15 | f3 << 12 | rd << 7 | 0x2bu);
}

static int shared_memory(struct build *b, const struct tgsi_full_instruction *in)
{
    const struct tgsi_instruction *i = &in->Instruction;
    const struct tgsi_dst_register *d = &in->Dst[0].Register;
    unsigned store = i->Opcode == TGSI_OPCODE_STORE;
    unsigned value_reg = 22, load_reg = 26, temp = (unsigned)d->Index;
    unsigned binding = (unsigned)(store ? d->Index : in->Src[0].Register.Index);
    struct shared_expr address = expression(b, &in->Src[store ? 0 : 1], 0);
    uint64_t end = (uint64_t)address.offset + 4ull * b->p.fixed_block[0];
    if (!b->shared || !b->shared_declared || b->cf_depth || !i->Memory || i->Texture ||
        i->NumDstRegs != 1 || i->NumSrcRegs != 2 || binding != TGSI_MEMORY_TYPE_SHARED || d->WriteMask != 1 ||
        in->Memory.Qualifier || in->Memory.Format || in->Memory.Padding ||
        in->Memory.Texture != TGSI_TEXTURE_BUFFER ||
        (address.kind != EXPR_LOCAL && address.kind != EXPR_PEER) || address.scale != 4 ||
        (address.offset & 3) || end > b->shared->required_bytes ||
        (store && address.kind != EXPR_LOCAL) ||
        (!store && end > b->shared_visible &&
         !(address.kind == EXPR_LOCAL &&
           opengpu_shared_own_contains(&b->shared_own, address.offset, 4u * b->p.fixed_block[0])))) return -1;
    if (store && source_register(b, &in->Src[1], 0, 22, &value_reg)) return -1;
    /* A scalar load has no parallel components to preserve. Its address is
     * already captured above; an existing TEMP can receive the value directly
     * even when it previously held that address expression. */
    if (!store && d->File == TGSI_FILE_TEMPORARY && d->Index >= 0 &&
        temp < CS_TEMPS && (b->declared[temp] & 1u) &&
        b->reg[temp][0] >= 2 && b->reg[temp][0] <= 21) {
        if (resident_destination(b, temp, 0)) return -1;
        load_reg = b->reg[temp][0];
    }
    unsigned peer = address.kind == EXPR_PEER, reg = 11 + peer;
    int64_t delta = (int64_t)address.offset - b->shared_address_offset[peer];
    if (!b->shared_address_valid[peer]) {
        word(b, 2u << 20 | 8u << 15 | 1u << 12 | reg << 7 | 0x13u);
        if (peer) word(b, 64u << 20 | reg << 15 | 4u << 12 | reg << 7 | 0x13u);
        scalar(b, b->shared->base);
        word(b, 10u << 20 | reg << 15 | reg << 7 | 0x33u);
        delta = address.offset;
    }
    if (delta >= -2048 && delta <= 2047) {
        if (delta) word(b, ((uint32_t)delta & 0xfffu) << 20 | reg << 15 | reg << 7 | 0x13u);
    } else {
        scalar(b, (uint32_t)delta);
        word(b, 10u << 20 | reg << 15 | reg << 7 | 0x33u);
    }
    b->shared_address_valid[peer] = 1; b->shared_address_offset[peer] = address.offset;
    word(b, 1u << 25 | reg << 15 | 6u << 12 | (store ? value_reg : load_reg) << 7 |
            (store ? 0x27u : 0x07u));
    b->shared_used = 1;
    if (!store) {
        if (load_reg == 26) return destination(b, d);
        b->expr[temp][0] = (struct shared_expr){0};
        return 0;
    }
    if (address.offset <= b->shared_written && end > b->shared_written) b->shared_written = (unsigned)end;
    if (!opengpu_shared_own_store(&b->shared_own, address.offset,
            4u * b->p.fixed_block[0])) return -1;
    return 0;
}

static int shared_symbolic(struct build *b, const struct tgsi_full_instruction *in)
{
    const struct tgsi_dst_register *d = &in->Dst[0].Register;
    struct shared_expr values[4] = {{0}};
    if (!b->shared || b->loop_depth || d->File != TGSI_FILE_TEMPORARY || d->Index < 0 ||
        (unsigned)d->Index >= CS_TEMPS || (d->WriteMask & ~b->declared[d->Index])) return 0;
    for (unsigned c = 0; c < 4; c++) if (d->WriteMask & (1u << c)) {
        values[c] = expression_op(in->Instruction.Opcode, expression(b, &in->Src[0], c),
            expression(b, &in->Src[1], c), b->p.fixed_block[0], b->shared->lanes);
        if (!values[c].kind) return 0;
    }
    for (unsigned c = 0; c < 4; c++) if (d->WriteMask & (1u << c)) {
        b->expr[d->Index][c] = values[c];
    }
    return 1;
}

static void texture_unit(struct build *b, unsigned operand, bool indirect)
{
    if (indirect) {
        splat(b, 25, operand);
        resource_word(b, OPENGPU_SIX_STAGE_TEXTURE_ARRAY_SELECT_FUNCTION, 0, 24, b->resource_address, 25);
    } else splat(b, 24, operand);
}

static int texture_gather(struct build *b, const struct tgsi_full_instruction *in)
{
    const struct tgsi_dst_register *d = &in->Dst[0].Register;
    const struct tgsi_full_src_register *sampler = &in->Src[2];
    const unsigned target = in->Texture.Texture, slot = (unsigned)sampler->Register.Index;
    struct opengpu_checked_gather plan;
    unsigned operand;
    if ((b->cf && (!b->texture_link || b->cf_depth)) ||
        !in->Instruction.Texture || in->Instruction.NumSrcRegs != 3 ||
        d->File != TGSI_FILE_TEMPORARY || (unsigned)d->Index >= CS_TEMPS ||
        (d->WriteMask & ~b->declared[d->Index]) ||
        !opengpu_checked_texture_operand(sampler, b->texture_link, &b->sampler_views,
            b->samplers & b->sampler_views.declared, target, &operand) ||
        !opengpu_checked_gather_plan(in, b->imm, b->nimm, &plan)) return -1;

    const bool indirect = sampler->Register.Indirect;
    const unsigned length = indirect ? operand >> 7 : 1u;
    if (indirect && (!(b->address_defined & 4u) || !b->resource_address)) return -1;
    const unsigned kind = in->Texture.ReturnType == TGSI_RETURN_TYPE_UINT ? 1u :
        in->Texture.ReturnType == TGSI_RETURN_TYPE_SINT ? 2u : 0u;
    for (unsigned i = 0; i < length; ++i)
        if (b->p.texture_kind[slot + i] != kind) return -1;
    const uint32_t units = ((UINT32_C(1) << length) - 1u) << slot;
    b->mip_units |= units;
    if (indirect) b->array_units |= units;
    else b->p.textures |= units;

    splat(b, 25, 0);
    for (unsigned pair = 0; pair < 3; ++pair) {
        unsigned regs[2] = {25, 25};
        for (unsigned component = 0; component < 2; ++component) {
            const unsigned index = pair * 2 + component;
            const unsigned channel = plan.channels[index];
            if (channel == OPENGPU_TEXTURE_UNUSED_CHANNEL)
                continue;
            regs[component] = 22 + component;
            if (source(b, &in->Src[index == 4 ? plan.reference_source : 0], channel, regs[component]))
                return -1;
        }
        resource_word(b, 3, pair, 0, regs[0], regs[1]);
    }
    for (unsigned pair = 3; pair < 6; ++pair)
        resource_word(b, 3, pair, 0, 25, 25);
    if (plan.runtime_offset.Register.File != TGSI_FILE_NULL) {
        if (source(b, &plan.runtime_offset, 0, 22) || source(b, &plan.runtime_offset, 1, 23)) return -1;
        word(b, vec(9, 3, 22, 15, 22));  /* vand.vi */
        word(b, vec(9, 3, 23, 15, 23));
        word(b, vec(0x25, 3, 23, 4, 23)); /* vsll.vi */
        word(b, vec(10, 0, 23, 22, 23)); /* vor.vv */
    } else splat(b, 23, plan.offset_words[0]);
    resource_word(b, 3, 6, 0, 25, 23);
    splat(b, 23, plan.offset_words[1]);
    resource_word(b, 3, 7, 0, 23, 25);
    texture_unit(b, operand, indirect);
    splat(b, 25, plan.control);
    for (unsigned c = 0; c < 4; ++c)
        if (d->WriteMask & (1u << c)) resource_word(b, OPENGPU_CHECKED_GATHER, c, 26 + c, 24, 25);
    b->texture_coordinate_temp = -1;
    return destination(b, d);
}

static int multisample_parameters(struct build *b, const struct tgsi_full_src_register *coord, unsigned target)
{
    if (source(b, coord, 0, 22) || source(b, coord, 1, 23))
        return -1;
    resource_word(b, 3, 0, 0, 22, 23);
    splat(b, 25, 0);
    const bool array = opengpu_checked_texture_array(target);
    if (array && source(b, coord, opengpu_checked_texture_layer_channel(target), 23))
        return -1;
    resource_word(b, 3, 1, 0, 25, array ? 23 : 25);
    resource_word(b, 3, 2, 0, 25, 25);
    if (source(b, coord, 3, 22))
        return -1;
    resource_word(b, 3, 3, 0, 22, 25);
    for (unsigned pair = 4; pair < 8; ++pair)
        resource_word(b, 3, pair, 0, 25, 25);
    b->texture_coordinate_temp = -1;
    return 0;
}

static int filtered_texture_parameters(struct build *b, const struct tgsi_full_instruction *in)
{
    const struct tgsi_full_src_register *coord = &in->Src[0];
    const unsigned target = in->Texture.Texture;
    const bool cube = opengpu_checked_texture_cube(target), array = opengpu_checked_texture_array(target);
    const bool explicit_lod = in->Instruction.Opcode != TGSI_OPCODE_TEX;
    const bool separate_lod = in->Instruction.Opcode == TGSI_OPCODE_TXL2;
    if (source(b, coord, 0, 22) || source(b, coord, 1, 23))
        return -1;
    resource_word(b, 3, 0, 0, 22, 23);
    splat(b, 25, 0);
    if ((cube && source(b, coord, 2, 22)) ||
        (array && source(b, coord, opengpu_checked_texture_layer_channel(target), 23)))
        return -1;
    resource_word(b, 3, 1, 0, cube ? 22 : 25, array ? 23 : 25);
    if (explicit_lod && source(b, coord + separate_lod, separate_lod ? 0 : 3, 22))
        return -1;
    resource_word(b, 3, 2, 0, 25, explicit_lod ? 22 : 25);
    uint32_t offset;
    if (!opengpu_checked_texel_offset(in, b->imm, b->nimm, &offset))
        return -1;
    if (offset) splat(b, 22, offset);
    for (unsigned pair = 3; pair < 8; ++pair)
        resource_word(b, 3, pair, 0, 25, pair == 6 && offset ? 22 : 25);
    b->texture_coordinate_temp = -1;
    splat(b, 23, explicit_lod ? 1u : 0u);
    return 0;
}

static int texture(struct build *b, const struct tgsi_full_instruction *in)
{
    const struct tgsi_instruction *i = &in->Instruction;
    const struct tgsi_dst_register *d = &in->Dst[0].Register;
    const unsigned sources = opengpu_checked_texture_sources(i->Opcode);
    const struct tgsi_full_src_register *sampler = &in->Src[sources - 1];
    const struct tgsi_src_register *unit = &sampler->Register;
    const unsigned op = i->Opcode, index = (unsigned)unit->Index, target = in->Texture.Texture;
    const bool multisample = opengpu_checked_texture_multisample(target);
    const bool filtered = filtered_texture_opcode(op);
    unsigned operand = index;
    struct tgsi_dst_register used_destination = *d;
    if ((b->cf && (!b->texture_link || b->cf_depth || target != TGSI_TEXTURE_BUFFER)) ||
        !i->Texture || i->Memory || i->NumDstRegs != 1 || i->NumSrcRegs != sources ||
        d->File != TGSI_FILE_TEMPORARY || d->Index < 0 || (unsigned)d->Index >= CS_TEMPS ||
        !d->WriteMask || (d->WriteMask & ~b->declared[d->Index]) ||
        unit->File != TGSI_FILE_SAMPLER || index >= 32 ||
        !(b->samplers & b->sampler_views.declared & (UINT32_C(1) << index))) return -1;
    if (b->texture_link && !opengpu_checked_texture_operand(sampler, b->texture_link,
        &b->sampler_views, b->samplers, target, &operand)) return -1;
    uint32_t units = UINT32_C(1) << index;
    if (unit->Indirect) {
        if (!b->texture_link || !(b->address_defined & 4u) || !b->resource_address) return -1;
        const unsigned length = operand >> 7;
        for (unsigned i = 1; i < length; i++)
            if (b->p.texture_kind[index + i] != b->p.texture_kind[index]) return -1;
        units = ((UINT32_C(1) << length) - 1) << index;
        b->array_units |= units;
    } else b->p.textures |= units;
    if (multisample)
        b->multisample_units |= units;
    if (filtered)
        b->mip_units |= units;
    /* TGSI size has an integer return type independently of the sampled type;
     * the declaration still retains the sampler's return-class contract. */
    if (op != TGSI_OPCODE_TXQ && in->Texture.ReturnType !=
        (b->p.texture_kind[index] == 1 ? TGSI_RETURN_TYPE_UINT :
         b->p.texture_kind[index] == 2 ? TGSI_RETURN_TYPE_SINT : TGSI_RETURN_TYPE_FLOAT)) return -1;
    if (op == TGSI_OPCODE_TXQ) {
        /* These targets have no LOD. The query must supply a scalar zero. */
        const struct tgsi_src_register *s = &in->Src[0].Register;
        if (s->File != TGSI_FILE_IMMEDIATE || s->Index < 0 || (unsigned)s->Index >= b->nimm ||
            b->imm[s->Index][swizzle(s, 0)]) return -1;
        /* Even a levels-only query validates the selected descriptor. */
        if (multisample) {
            if (d->WriteMask & ~opengpu_checked_texture_size_mask(target)) return -1;
            texture_unit(b, operand, unit->Indirect);
            splat(b, 23, 0);
            for (unsigned c = 0; c < 3; ++c)
                if (d->WriteMask & (1u << c)) resource_word(b, 6, c, 26 + c, 24, 23);
            return destination(b, d);
        }
        if (unit->Indirect) {
            texture_unit(b, operand, true);
            splat(b, 23, 0);
            resource_word(b, 6, 0, 26, 24, 23);
        } else {
            scalar(b, operand);
            word(b, 6u << 25 | 10u << 15 | 10u << 7 | 0x0bu);
            word(b, vec(0x17, 4, 26, 10, 0));
        }
        if (d->WriteMask & 2) splat(b, 27, 0);
        if (d->WriteMask & 4) splat(b, 28, 0);
        if (d->WriteMask & 8) splat(b, 29, 1);
    } else {
        /* NTT writes a vec4 even when GLSL consumes only .x. Keep every
         * component read before its next overwrite, conservatively treating
         * all four source swizzles as reads. A dead result still performs
         * one checked fetch, retaining descriptor/data fault semantics. */
        if (!filtered && b->texture_observed && d->File == TGSI_FILE_TEMPORARY && d->Index >= 0 &&
            (unsigned)d->Index < CS_TEMPS && d->WriteMask == 15 &&
            (b->declared[d->Index] & 15) == 15)
            used_destination.WriteMask = b->texture_observed[b->texture_position];
        const struct tgsi_src_register *coordinate = &in->Src[0].Register;
        int coordinate_temp = coordinate->File == TGSI_FILE_TEMPORARY ? coordinate->Index : -1;
        unsigned component = swizzle(coordinate, 0);
        if (filtered) {
            if (filtered_texture_parameters(b, in)) return -1;
        } else if (multisample) {
            if (multisample_parameters(b, &in->Src[0], target)) return -1;
            splat(b, 23, 0);
        } else {
            /* Only buffer fetches can reuse a single unchanged coordinate. */
            const bool reuse = !b->cf && coordinate_temp >= 0 && coordinate_temp == b->texture_coordinate_temp &&
                component == b->texture_coordinate_component;
            if (!reuse && source(b, &in->Src[0], 0, 22)) return -1;
            splat(b, 23, 0);
            if (!reuse) {
                resource_word(b, 3, 0, 0, 22, 23);
                for (unsigned pair = 1; pair < 8; pair++) resource_word(b, 3, pair, 0, 23, 23);
                b->texture_coordinate_temp = coordinate_temp;
                b->texture_coordinate_component = component;
            }
        }
        texture_unit(b, operand, unit->Indirect);
        const unsigned function = opengpu_checked_texture_emit_function(op, target);
        unsigned fetched = used_destination.WriteMask ? used_destination.WriteMask : 1u;
        for (unsigned c = 0; c < 4; c++) if (fetched & (1u << c))
            resource_word(b, function, c, 26 + c, 24, 23);
    }
    return used_destination.WriteMask ? destination(b, &used_destination) : 0;
}

static int image(struct build *b, const struct tgsi_full_instruction *in)
{
    const struct tgsi_instruction *i = &in->Instruction;
    const struct tgsi_dst_register *d = &in->Dst[0].Register;
    unsigned op = i->Opcode, store = op == TGSI_OPCODE_STORE, query = op == TGSI_OPCODE_RESQ;
    unsigned index = (unsigned)(store ? d->Index : in->Src[0].Register.Index);
    if (b->cf || !i->Memory || i->Texture || i->NumDstRegs != 1 ||
        i->NumSrcRegs != (query ? 1u : 2u) || index >= 4 || !(b->images & (1u << index)) ||
        /* Coherent buffer images use the same uncached, acknowledged typed
         * access and shared-L2 invalidation path. Other qualifier contracts
         * remain unsupported; do not erase them during lowering. */
        (in->Memory.Qualifier & ~TGSI_MEMORY_COHERENT) || in->Memory.Padding ||
        in->Memory.Texture != (b->image_target[index] == 0 ? TGSI_TEXTURE_2D :
            b->image_target[index] == 1 ? TGSI_TEXTURE_2D_ARRAY :
            b->image_target[index] == 2 ? TGSI_TEXTURE_CUBE :
            b->image_target[index] == 3 ? TGSI_TEXTURE_3D : TGSI_TEXTURE_BUFFER) ||
        opengpu_buffer_image_format(in->Memory.Format) != (int)b->p.image_format[index] ||
        (store && (!(b->image_writable & (1u << index)) || d->WriteMask != 15))) return -1;
    unsigned format = b->p.image_format[index];
    unsigned target = b->image_target[index];
    unsigned controls = target | opengpu_buffer_native_kind(format) << 3 | 1u << 5 | format << 6;
    if (query) {
        if (target != 5 || d->WriteMask != 1) return -1; /* function27 is the versioned buffer query */
        splat(b, 24, index); splat(b, 23, controls);
        resource_word(b, 27, 0, 26, 24, 23);
        b->p.image_queries |= 1u << index;
        return destination(b, d);
    }
    /* Capture the coordinate before loading other sources; source() may use
     * scratch v22..25/v31 but cannot overwrite this reserved staged v26. */
    if (source(b, &in->Src[store ? 0 : 1], 0, 26)) return -1;
    if (target != 5 && source(b, &in->Src[store ? 0 : 1], 1, 27)) return -1;
    if (target != 0 && target != 5 && source(b, &in->Src[store ? 0 : 1], 2, 28)) return -1;
    splat(b, 24, index); splat(b, 23, controls);
    resource_word(b, 8, 0, 0, 24, 23);
    splat(b, 24, 0); resource_word(b, 8, 1, 0, target != 0 && target != 5 ? 28 : 24, 24);
    if (store) {
        /* Capture each pair immediately. No output-register copy can clobber
         * an aliased TGSI source before all source components are consumed. */
        for (unsigned pair = 0; pair < 2; pair++) {
            if (source(b, &in->Src[1], pair * 2, 22) ||
                source(b, &in->Src[1], pair * 2 + 1, 23)) return -1;
            resource_word(b, 8, pair + 2, 0, 22, 23);
        }
        splat(b, 24, 0); resource_word(b, 10, 0, 0, 26, target == 5 ? 24 : 27);
        b->p.image_writes |= 1u << index;
        word(b, 0x0330000fu);
        return 0;
    }
    resource_word(b, 9, 0, 26, 26, target == 5 ? 24 : 27);
    for (unsigned c = 1; c < 4; c++) if (d->WriteMask & (1u << c))
        resource_word(b, 11, c, 26 + c, 0, 0);
    b->p.image_reads |= 1u << index;
    return destination(b, d);
}

static int image_atomic(struct build *b, const struct tgsi_full_instruction *in, unsigned operation)
{
    const struct tgsi_instruction *i = &in->Instruction;
    const struct tgsi_dst_register *d = &in->Dst[0].Register;
    const struct tgsi_src_register *resource = &in->Src[0].Register;
    unsigned index = (unsigned)resource->Index;
    if (b->cf || i->NumDstRegs != 1 || i->NumSrcRegs != (operation == 9 ? 4u : 3u) ||
        d->File != TGSI_FILE_TEMPORARY || d->WriteMask != 1 || !i->Memory || i->Texture || i->Label ||
        resource->File != TGSI_FILE_IMAGE || resource->Index < 0 || index >= 4 ||
        !(b->images & b->image_writable & (1u << index)) ||
        (in->Memory.Qualifier & ~TGSI_MEMORY_COHERENT) || in->Memory.Padding ||
        opengpu_buffer_image_format(in->Memory.Format) != (int)b->p.image_format[index]) return -1;
    unsigned format = b->p.image_format[index], target = b->image_target[index];
    if ((format != OPENGPU_TEXTURE_FORMAT_R32I && format != OPENGPU_TEXTURE_FORMAT_R32UI &&
            !(format == OPENGPU_TEXTURE_FORMAT_R32F && operation == 0)) ||
        ((operation == 5 || operation == 6) && format != OPENGPU_TEXTURE_FORMAT_R32I) ||
        ((operation == 7 || operation == 8) && format != OPENGPU_TEXTURE_FORMAT_R32UI) ||
        in->Memory.Texture != (target == 0 ? TGSI_TEXTURE_2D : target == 1 ? TGSI_TEXTURE_2D_ARRAY :
            target == 2 ? TGSI_TEXTURE_CUBE : target == 3 ? TGSI_TEXTURE_3D : TGSI_TEXTURE_BUFFER)) return -1;
    /* Capture coordinates before staging parameters. v30 is persistent ADDR0;
     * after pair1 captures Z, v28/v29 retain value/compare across uniform loads. */
    if (source(b, &in->Src[1], 0, 26) ||
        (target != 5 && source(b, &in->Src[1], 1, 27)) ||
        (target != 0 && target != 5 && source(b, &in->Src[1], 2, 28))) return -1;
    splat(b,24,index);
    splat(b,23,target | opengpu_buffer_native_kind(format) << 3 | 1u << 5 | format << 6);
    resource_word(b,8,0,0,24,23);
    splat(b,24,0);resource_word(b,8,1,0,target != 0 && target != 5 ? 28 : 24,24);
    /* TGSI CAS operands are compare,replacement. The native tuple is value,compare. */
    if (source(b,&in->Src[operation == 9 ? 3 : 2],0,28)) return -1;
    if (operation == 9) { if (source(b,&in->Src[2],0,29)) return -1; }
    else splat(b,29,0);
    resource_word(b,8,2,0,28,29);
    splat(b,24,0);
    unsigned native = operation == 9 ? 7 : operation >= 7 ? operation - 2 : operation;
    resource_word(b,23,native,26,26,target == 5 ? 24 : 27);
    b->image_atomics |= 1u << index;
    if(format == OPENGPU_TEXTURE_FORMAT_R32F)b->image_float_exchange |= 1u << index;
    b->p.image_reads |= 1u << index;b->p.image_writes |= 1u << index;
    return destination(b,d);
}

static int shared_atomic(struct build *b, const struct tgsi_full_instruction *in, unsigned operation)
{
    const struct tgsi_instruction *i = &in->Instruction;
    const struct tgsi_dst_register *d = &in->Dst[0].Register;
    const struct tgsi_src_register *resource = &in->Src[0].Register;
    struct shared_expr address = expression(b, &in->Src[1], 0);
    unsigned local = address.kind == EXPR_LOCAL && address.scale == 4;
    uint64_t end = (uint64_t)address.offset + (local ? 4ull * b->p.fixed_block[0] : 4u);
    struct opengpu_shared_range bound = source_range(b, &in->Src[1], 0);
    unsigned exact = local || address.kind == EXPR_CONSTANT;
    if (!exact) end = (uint64_t)bound.last + 4u;
    if (!b->shared || !b->shared_declared || i->NumDstRegs != 1 ||
        i->NumSrcRegs != (operation == 9 ? 4u : 3u) || d->File != TGSI_FILE_TEMPORARY ||
        d->WriteMask != 1 || !i->Memory || i->Texture ||
        in->Memory.Qualifier || in->Memory.Format || in->Memory.Padding ||
        in->Memory.Texture != TGSI_TEXTURE_BUFFER || resource->File != TGSI_FILE_MEMORY ||
        resource->Index != TGSI_MEMORY_TYPE_SHARED ||
        (!exact && (!bound.valid || (bound.zero & 3u) != 3u)) ||
        (exact && (address.offset & 3)) ||
        end > b->shared->required_bytes ||
        (end > b->shared_visible && !(local && !b->cf_depth && opengpu_shared_own_contains(
            &b->shared_own, address.offset, 4u * b->p.fixed_block[0])))) return -1;
    /* Capture all TGSI operands before touching an aliased destination or the
     * scalar address register. CAS source order is compare, replacement. */
    if (source(b, &in->Src[operation == 9 ? 3 : 2], 0, 22)) return -1;
    if (operation == 9) { if (source(b, &in->Src[2], 0, 23)) return -1; }
    else splat(b, 23, 0);
    resource_word(b, 30, 0, 0, 22, 23);
    if (!exact && source(b, &in->Src[1], 0, 25)) return -1;
    scalar(b, b->shared->base + (exact ? address.offset : 0));
    if (local) word(b, vec(0x25, 3, 25, 2, 1));
    resource_word(b, operation < 8 ? 31 : 32, operation % 8, 26, 10, (local || !exact) ? 25 : 0);
    b->shared_used = 1; b->p.shared_atomics = 1;
    return destination(b, d);
}

static int storage_atomic(struct build *b, const struct tgsi_full_instruction *in, unsigned operation)
{
    const struct tgsi_instruction *i=&in->Instruction;
    const struct tgsi_dst_register *d=&in->Dst[0].Register;
    const struct tgsi_src_register *resource=&in->Src[0].Register;
    unsigned binding=(unsigned)resource->Index;
    if(b->cf || i->NumDstRegs!=1 || i->NumSrcRegs!=(operation==9 ? 4u : 3u) ||
        d->File!=TGSI_FILE_TEMPORARY || d->WriteMask!=1 || !i->Memory || i->Texture ||
        /* Coherent word RMWs use the existing acknowledged uncached atomic
         * path and shared-cache invalidation. Keep every other qualifier
         * contract rejected; ordinary SSBO accesses remain unchanged. */
        (in->Memory.Qualifier & ~TGSI_MEMORY_COHERENT) || in->Memory.Format || in->Memory.Padding ||
        in->Memory.Texture!=TGSI_TEXTURE_BUFFER || resource->File!=TGSI_FILE_BUFFER ||
        resource->Index<0 || binding>=4 || !(b->buffers&(1u<<binding))) return -1;
    /* Preserve every operand before staging native state or overwriting a
     * destination that aliases a TGSI source. CAS sources are compare,value. */
    if(source(b,&in->Src[1],0,25) || source(b,&in->Src[operation==9 ? 3 : 2],0,22)) return -1;
    if(operation==9) { if(source(b,&in->Src[2],0,23))return -1; }
    else splat(b,23,0);
    resource_word(b,24,0,0,22,23);
    splat(b,24,binding);
    resource_word(b,operation<8 ? 25 : 26,operation%8,26,24,25);
    b->p.storage_atomics|=1u<<binding;
    b->p.reads|=1u<<binding;b->p.writes|=1u<<binding;
    return destination(b,d);
}

static int atomic_counter(struct build *b, const struct tgsi_full_instruction *in)
{
    const struct tgsi_instruction *i = &in->Instruction;
    const struct tgsi_dst_register *d = &in->Dst[0].Register;
    const struct tgsi_full_src_register *memory = &in->Src[0];
    const struct tgsi_src_register *s = &memory->Register;
    unsigned read = i->Opcode == TGSI_OPCODE_LOAD, function = 17;
    if (b->cf || i->Texture || i->Label || !i->Memory || i->NumDstRegs != 1 ||
        i->NumSrcRegs != (read ? 2u : 3u) || d->File != TGSI_FILE_TEMPORARY || d->WriteMask != 1 ||
        s->File != TGSI_FILE_HW_ATOMIC || !s->Dimension || memory->Dimension.Index ||
        s->Index < 0 || s->Index >= 8 || !(b->counters & (1u << s->Index)) ||
        in->Memory.Qualifier || in->Memory.Format || in->Memory.Padding || in->Memory.Texture)
        return -1;
    if (!read) {
        const struct tgsi_src_register *operand = &in->Src[2].Register;
        if (i->Opcode != TGSI_OPCODE_ATOMUADD || operand->File != TGSI_FILE_IMMEDIATE ||
            operand->Index < 0 || (unsigned)operand->Index >= b->nimm || operand->Indirect || operand->Dimension)
            return -1;
        uint32_t value = b->imm[operand->Index][swizzle(operand, 0)];
        if (value != 1 && value != UINT32_MAX) return -1;
        function = value == 1 ? 18 : 19;
    }
    /* NTT supplies a redundant byte-offset operand for HW_ATOMIC. Its actual
     * address is the dimensioned word index (plus canonical ADDR[2].x for indirect access),
     * as in Mesa's hardware-counter backend. Never add that byte offset twice. */
    const struct tgsi_src_register *offset = &in->Src[1].Register;
    if (offset->Indirect || offset->Dimension || offset->Index < 0 ||
        !((offset->File == TGSI_FILE_IMMEDIATE && (unsigned)offset->Index < b->nimm) ||
          (offset->File == TGSI_FILE_TEMPORARY && (unsigned)offset->Index < CS_TEMPS &&
           b->reg[offset->Index][swizzle(offset, 0)]))) return -1;
    unsigned last = (unsigned)s->Index;
    while (last < 7 && (b->counters & (1u << (last + 1)))) last++;
    splat(b, 25, (unsigned)s->Index);
    if (s->Indirect) {
        if (!(b->address_defined & 4) || !b->resource_address) return -1;
        word(b, vec(0, 0, 25, 25, b->resource_address));
        splat(b, 31, 8); scalar(b, last - (unsigned)s->Index);
        word(b, vec(0x1c, 4, 0, 10, b->resource_address));
        word(b, vec(0x17, 0, 25, 25, 31) & ~(1u << 25));
    }
    resource_word(b, function, 0, 26, 25, 0);
    if (function == 19) {
        /* Native decrement returns new; TGSI ATOMUADD(-1) returns old.
         * Mesa's later pre-decrement adjustment must see that genuine old. */
        scalar(b, 1); word(b, vec(0, 4, 26, 10, 26));
    }
    b->p.counter_reads = 1;
    if (!read) b->p.counter_writes = 1;
    unsigned bytes = (s->Indirect ? last + 1 : (unsigned)s->Index + 1) * 4;
    if (b->p.counter_bytes < bytes) b->p.counter_bytes = bytes;
    return destination(b, d);
}

static int instruction(struct build *b, const struct tgsi_full_instruction *in)
{
    const struct tgsi_instruction *i = &in->Instruction;
    const struct tgsi_dst_register *d = &in->Dst[0].Register;
    unsigned c, op = i->Opcode, fn = 0, f3 = 0, binding;
    int mem = op == TGSI_OPCODE_LOAD || op == TGSI_OPCODE_STORE;
    if (op == TGSI_OPCODE_END)
        return !i->NumSrcRegs && !i->NumDstRegs && !i->Memory ? 1 : -1;
    if (op == TGSI_OPCODE_MEMBAR) {
        const struct tgsi_src_register *s = &in->Src[0].Register;
        const unsigned allowed = TGSI_MEMBAR_SHADER_BUFFER | TGSI_MEMBAR_ATOMIC_BUFFER |
            TGSI_MEMBAR_SHADER_IMAGE | TGSI_MEMBAR_SHARED | TGSI_MEMBAR_THREAD_GROUP;
        if (i->NumDstRegs || i->NumSrcRegs != 1 || i->Memory || i->Texture || i->Label ||
            s->File != TGSI_FILE_IMMEDIATE || s->Index < 0 || (unsigned)s->Index >= b->nimm ||
            s->Indirect || s->Dimension || (b->imm[s->Index][swizzle(s, 0)] & ~allowed)) return -1;
        /* One unresolved instruction per warp: resource stores/AMOs retire
         * only after their acknowledgements, and texture/image loads retire
         * with their result. The full native fence orders every admitted
         * client, a conservative superset of the requested TGSI domains.
         * THREAD_GROUP scopes memory; it is not an execution rendezvous and
         * must not publish the initialized-shared proof below. */
        word(b, 0x0330000fu);
        return 0;
    }
    if (op == TGSI_OPCODE_BARRIER) {
        if (!b->shared || !b->shared_declared || i->NumDstRegs ||
            i->NumSrcRegs || i->Memory || i->Texture || i->Label) return -1;
        if (b->cf_depth) b->scoped_barrier = 1;
        word(b, 0x0330000fu);
        word(b, 0x0000000bu); b->shared_visible = b->shared_written;
        return 0;
    }
    if (i->NumDstRegs != 1 || !d->WriteMask) return -1;
    if (op == TGSI_OPCODE_TG4)
        return texture_gather(b, in);
    if (op == TGSI_OPCODE_TXF || op == TGSI_OPCODE_TXF_LZ || op == TGSI_OPCODE_TXQ || filtered_texture_opcode(op))
        return texture(b, in);
    if ((op == TGSI_OPCODE_LOAD || storage_atomic_operation(op) >= 0) &&
        in->Src[0].Register.File == TGSI_FILE_HW_ATOMIC)
        return atomic_counter(b, in);
    if ((mem || op == TGSI_OPCODE_RESQ) &&
        (op == TGSI_OPCODE_STORE ? d->File : in->Src[0].Register.File) == TGSI_FILE_IMAGE)
        return image(b, in);
    if(storage_atomic_operation(op)>=0 && in->Src[0].Register.File == TGSI_FILE_IMAGE)
        return image_atomic(b,in,(unsigned)storage_atomic_operation(op));
    if(storage_atomic_operation(op)>=0 && in->Src[0].Register.File == TGSI_FILE_MEMORY)
        return shared_atomic(b,in,(unsigned)storage_atomic_operation(op));
    if(storage_atomic_operation(op)>=0)
        return storage_atomic(b,in,(unsigned)storage_atomic_operation(op));
    if (i->Texture) return -1;
    if (mem) {
        if ((op == TGSI_OPCODE_LOAD ? in->Src[0].Register.File : d->File) == TGSI_FILE_MEMORY)
            return shared_memory(b, in);
        const struct tgsi_full_src_register *a = &in->Src[op == TGSI_OPCODE_LOAD ? 1 : 0];
        if (i->NumSrcRegs != 2 || (i->Memory &&
            (in->Memory.Qualifier || in->Memory.Format || in->Memory.Padding ||
             in->Memory.Texture != TGSI_TEXTURE_BUFFER))) return -1;
        binding = (unsigned)(op == TGSI_OPCODE_LOAD ? in->Src[0].Register.Index : d->Index);
        if ((op == TGSI_OPCODE_LOAD ? in->Src[0].Register.File : d->File) != TGSI_FILE_BUFFER ||
            binding >= 4 || !(b->buffers & (1u << binding))) return -1;
        if (source(b, a, 0, 25)) return -1;
        splat(b, 24, binding);
        for (c = 0; c < 4; c++) if (d->WriteMask & (1u << c)) {
            scalar(b, 4 * c);
            word(b, vec(0, 4, 23, 10, 25));
            if (op == TGSI_OPCODE_LOAD) storage(b, 15, 26 + c, 24, 23);
            else {
                if (source(b, &in->Src[1], c, 22)) return -1;
                storage(b, 14, 0, 22, 0);
                storage(b, 16, 0, 24, 23);
            }
        }
        if (op == TGSI_OPCODE_LOAD) {
            b->p.reads |= 1u << binding;
            return destination(b, d);
        }
        b->p.writes |= 1u << binding;
        word(b, 0x0330000fu); /* complete preceding stores before later reads */
        return 0;
    }
    if (i->Memory) return -1;
    const struct fp_operation *fp = compute_fp_operation(op);
    if (fp && (op != TGSI_OPCODE_MOV || i->Saturate || in->Src[0].Register.Absolute ||
        in->Src[0].Register.Negate))
        return fp_instruction(b, in, fp);
    if (op == TGSI_OPCODE_UARL) {
        if ((d->Index != 0 && d->Index != 2) || !(b->address_declared & (1u << d->Index)) ||
            i->NumSrcRegs != 1 || d->File != TGSI_FILE_ADDRESS || d->WriteMask != 1 ||
            source(b, &in->Src[0], 0, 22)) return -1;
        if (d->Index == 2 && !b->resource_address) {
            b->resource_address = temporary_register(b, 0);
            if (!b->resource_address) return -1;
        }
        copy(b, d->Index == 2 ? b->resource_address : 30, 22);
        b->address_defined |= 1u << d->Index;
        return 0;
    }
    switch (op) {
    case TGSI_OPCODE_MOV: case TGSI_OPCODE_INEG: break;
    case TGSI_OPCODE_UADD: fn = 0; break;
    case TGSI_OPCODE_UMIN: fn = 4; break;
    case TGSI_OPCODE_IMIN: fn = 5; break;
    case TGSI_OPCODE_UMAX: fn = 6; break;
    case TGSI_OPCODE_IMAX: fn = 7; break;
    case TGSI_OPCODE_UMUL: fn = 0x25; f3 = 2; break;
    case TGSI_OPCODE_IMUL_HI: fn = 0x27; f3 = 2; break;
    case TGSI_OPCODE_UMUL_HI: fn = 0x24; f3 = 2; break;
    case TGSI_OPCODE_AND: fn = 9; break;
    case TGSI_OPCODE_OR: fn = 10; break;
    case TGSI_OPCODE_XOR: fn = 11; break;
    case TGSI_OPCODE_SHL: fn = 0x25; break;
    case TGSI_OPCODE_USHR: fn = 0x28; break;
    case TGSI_OPCODE_USEQ: fn = 0x18; break;
    case TGSI_OPCODE_USNE: fn = 0x19; break;
    case TGSI_OPCODE_USLT: fn = 0x1a; break;
    case TGSI_OPCODE_USGE: fn = 0x1c; break;
    case TGSI_OPCODE_UCMP: break;
    default: return -1;
    }
    const bool unary = op == TGSI_OPCODE_MOV || op == TGSI_OPCODE_INEG;
    if (i->NumSrcRegs != (unary ? 1u : op == TGSI_OPCODE_UCMP ? 3u : 2u)) return -1;
    struct opengpu_shared_range ranges[4] = {{0}};
    if (b->shared) for (c = 0; c < 4; ++c) if (d->WriteMask & (1u << c))
        ranges[c] = range_op(op, source_range(b, &in->Src[0], c),
            source_range(b, &in->Src[1], c));
    if (shared_symbolic(b, in)) {
        for (c = 0; c < 4; ++c) if (d->WriteMask & (1u << c)) b->ranges[d->Index][c] = ranges[c];
        return 0;
    }
    if (b->shared && op==TGSI_OPCODE_MOV && d->File==TGSI_FILE_TEMPORARY && d->Index>=0 &&
        (unsigned)d->Index<CS_TEMPS && !(d->WriteMask&(d->WriteMask-1u)) &&
        !(d->WriteMask&~b->declared[d->Index])) {
        /* A single component cannot clobber another parallel MOV source.
         * Capture its source register before assigning the destination, then
         * copy directly under the same SIMT mask. Mesa's scalarized shared
         * stores otherwise spend two words via v26 for every such MOV. */
        for(c=0;c<4;c++)if(d->WriteMask&(1u<<c)) {
            unsigned from;
            if(source_register(b,&in->Src[0],c,22,&from) || resident_destination(b,(unsigned)d->Index,c))return -1;
            if(b->reg[d->Index][c]!=from)copy(b,b->reg[d->Index][c],from);
            b->ranges[d->Index][c]=ranges[c];
        }
        return 0;
    }
    for (c = 0; c < 4; c++) if (d->WriteMask & (1u << c)) {
        unsigned left, right, third;
        if (source_register(b, &in->Src[0], c, 22, &left)) return -1;
        if (op == TGSI_OPCODE_MOV) copy(b, 26 + c, left);
        else if (op == TGSI_OPCODE_INEG) {
            splat(b, 26 + c, 0);
            word(b, vec(0x02, 0, 26 + c, left, 26 + c)); /* vsub.vv */
        }
        else if (op == TGSI_OPCODE_UCMP) {
            if (source_register(b, &in->Src[1], c, 23, &right) ||
                source_register(b, &in->Src[2], c, 24, &third)) return -1;
            /* v0 is a packed lane mask. Any nonzero bit pattern is true.
             * Define old vd before masked merge, as the sandbox requires. */
            copy(b, 26 + c, third);
            word(b, vec(0x19, 4, 0, 0, left));
            word(b, vec(0x17, 0, 26 + c, right, third) & ~(1u << 25));
        }
        else {
            if (source_register(b, &in->Src[1], c, 23, &right)) return -1;
            if (op == TGSI_OPCODE_USEQ || op == TGSI_OPCODE_USNE ||
                op == TGSI_OPCODE_USLT || op == TGSI_OPCODE_USGE) {
                /* USGE(a,b) is b<=a. Materialize TGSI's per-component
                 * all-ones/zero result from the native packed predicate. */
                word(b, vec(fn, 0, 0, op == TGSI_OPCODE_USGE ? left : right,
                    op == TGSI_OPCODE_USGE ? right : left));
                splat(b, 26 + c, 0);
                word(b, vec(0x17, 3, 26 + c, 31, 26 + c) & ~(1u << 25));
            } else word(b, vec(fn, f3, 26 + c, right, left));
        }
    }
    if (destination(b, d)) return -1;
    if (b->shared) for (c = 0; c < 4; ++c) if (d->WriteMask & (1u << c))
        b->ranges[d->Index][c] = ranges[c];
    return 0;
}

#define CS_IF_DEPTH 4u /* two physical stack entries/scope, native depth eight */
struct cf_instruction {
    struct tgsi_full_instruction in;
    unsigned alternative, end;
};

static uint32_t branch_word(unsigned f, unsigned a, unsigned z, unsigned bytes)
{
    return ((bytes >> 12) & 1u) << 31 | ((bytes >> 5) & 63u) << 25 |
        z << 20 | a << 15 | f << 12 | ((bytes >> 1) & 15u) << 8 |
        ((bytes >> 11) & 1u) << 7 | 0x5bu;
}

/* A symbolic expression is rematerialized from immutable LOCAL, not from its
 * old register hint. At an arm boundary publish every live expression into
 * its stable planned slot before snapshotting/merging the register file. A
 * later arm/definition can then neither change its meaning nor reuse its
 * slot. Straight-line shared programs retain their existing rematerializer. */
static int materialize_control_temporaries(struct build *b,
    const struct cf_instruction *ir, unsigned future)
{
    if (!b->shared) return 0;
    unsigned used[CS_TEMPS] = {0};
    /* An overapproximation of every remaining arm and join. Do not retain
     * the 32 dead symbolic initialization addresses just because Mesa CSE
     * assigned distinct TEMP names to them. Definitions never kill this
     * conservative future-use set; unknown reuse only retains extra values. */
    for (unsigned i = future; i < b->cf_count; ++i)
        for (unsigned s = 0; s < ir[i].in.Instruction.NumSrcRegs; ++s) {
            const struct tgsi_src_register *src = &ir[i].in.Src[s].Register;
            if (src->File == TGSI_FILE_TEMPORARY && src->Index >= 0 && (unsigned)src->Index < CS_TEMPS)
                for (unsigned c = 0; c < 4; ++c) used[src->Index] |= 1u << swizzle(src,c);
        }
    for (unsigned t = 0; t < CS_TEMPS; ++t) for (unsigned c = 0; c < 4; ++c)
        if (b->expr[t][c].kind) {
            if (!(used[t] & (1u << c))) {
                b->expr[t][c] = (struct shared_expr){0}; b->reg[t][c] = 0;
                b->ranges[t][c] = (struct opengpu_shared_range){0};
                continue;
            }
            struct tgsi_full_src_register src = {0};
            src.Register.File = TGSI_FILE_TEMPORARY; src.Register.Index = t;
            src.Register.SwizzleX = src.Register.SwizzleY =
                src.Register.SwizzleZ = src.Register.SwizzleW = c;
            b->ranges[t][c] = source_range(b, &src, 0);
            if (!b->planned[t][c] && b->next_reg <= 21) b->planned[t][c] = b->next_reg++;
            if (!b->planned[t][c]) return -1;
            materialize(b, b->expr[t][c], b->planned[t][c]);
            b->reg[t][c] = b->planned[t][c];
            /* The resident copy is needed if the arms later disagree. Keep
             * the immutable LOCAL/PEER/constant identity as well: a later
             * shared LOAD needs exact stripe provenance, not just a numeric
             * range. span snapshots it and retains only identical arms. */
        }
    return b->failed ? -1 : 0;
}

static int span(struct build *b, const struct cf_instruction *ir, unsigned first, unsigned last);

static void forget_loop_ranges(struct build *b, const unsigned written[CS_TEMPS])
{
    for (unsigned t = 0; t < CS_TEMPS; ++t)
        for (unsigned c = 0; c < 4; ++c) if (written[t] & (1u << c)) {
            b->expr[t][c] = (struct shared_expr){0};
            b->ranges[t][c] = (struct opengpu_shared_range){0};
        }
}

static int emit_loop(struct build *b, const struct cf_instruction *ir,
                     unsigned first, unsigned last)
{
    unsigned exits[512], exit_count = 0;
    unsigned exit_registers[CS_TEMPS][4];
    unsigned written[CS_TEMPS] = {0};
    unsigned visible = b->shared_visible;
    if (last <= first) return -1;
    if (b->shared) {
        if (materialize_control_temporaries(b, ir, first + 1u)) return -1;
        for (unsigned i = first + 1u; i < last; ++i) {
            const struct tgsi_full_instruction *in = &ir[i].in;
            const struct tgsi_dst_register *dest = &in->Dst[0].Register;
            if (in->Instruction.NumDstRegs && dest->File == TGSI_FILE_TEMPORARY)
                written[dest->Index] |= dest->WriteMask;
        }
        /* Materialized slots carry the actual next-iteration values across
         * the backedge. The first visit's symbolic ranges do not. */
        forget_loop_ranges(b, written);
    }
    unsigned sync = b->p.words;
    word(b, 0);
    ++b->cf_depth;
    ++b->loop_depth;
    for (unsigned i = first + 1; i < last; ++i) {
        const struct cf_instruction *node = &ir[i];
        unsigned op = node->in.Instruction.Opcode;
        if (op == TGSI_OPCODE_BGNLOOP) {
            if (node->end >= last || emit_loop(b, ir, i, node->end)) return -1;
            i = node->end;
        } else if (op == TGSI_OPCODE_UIF) {
            if (node->end >= last) return -1;
            if (node->alternative != 512 || node->end != i + 2 ||
                ir[i + 1].in.Instruction.Opcode != TGSI_OPCODE_BRK) {
                if (span(b, ir, i, node->end + 1)) return -1;
                i = node->end;
                continue;
            }
            if (source(b, &node->in.Src[0], 0, 22)) return -1;
            splat(b, 23, 0);
            if (!exit_count) memcpy(exit_registers, b->reg, sizeof(exit_registers));
            else
                for (unsigned t = 0; t < CS_TEMPS; ++t)
                    for (unsigned c = 0; c < 4; ++c)
                        if (exit_registers[t][c] != b->reg[t][c])
                            exit_registers[t][c] = 0;
            exits[exit_count++] = b->p.words;
            word(b, 0);
            i = node->end;
        } else if (instruction(b, &node->in)) {
            return -1;
        }
    }
    --b->loop_depth;
    --b->cf_depth;
    if (!exit_count || b->failed) return -1;
    unsigned displacement = ((sync + 1u - b->p.words) * 4u) & 0x1fffffu;
    word(b, ((displacement >> 20) & 1u) << 31 |
         ((displacement >> 1) & 1023u) << 21 |
         ((displacement >> 11) & 1u) << 20 |
         ((displacement >> 12) & 255u) << 12 | 0x6fu);
    unsigned marker = b->p.words;
    word(b, 0x205bu);
    if (b->failed) return -1;
    b->p.code[sync] = branch_word(3, 0, 0, (marker - sync) * 4u);
    for (unsigned i = 0; i < exit_count; ++i)
        b->p.code[exits[i]] = branch_word(1, 22, 23, (marker - exits[i]) * 4u);
    memcpy(b->reg, exit_registers, sizeof(exit_registers));
    if (b->shared) {
        forget_loop_ranges(b, written);
        b->shared_visible = visible;
    }
    b->address_defined = 0;
    return 0;
}

static int span(struct build *b, const struct cf_instruction *ir, unsigned first, unsigned last)
{
    for (unsigned i = first; i < last; i++) {
        const struct cf_instruction *node = &ir[i];
        if (node->in.Instruction.Opcode == TGSI_OPCODE_BGNLOOP) {
            if (node->end >= last || emit_loop(b, ir, i, node->end)) return -1;
            i = node->end;
            continue;
        }
        if (node->in.Instruction.Opcode != TGSI_OPCODE_UIF) {
            if (instruction(b, &node->in)) return -1;
            continue;
        }
        unsigned before[CS_TEMPS][4], yes[CS_TEMPS][4];
        struct shared_expr expr_before[CS_TEMPS][4], expr_yes[CS_TEMPS][4];
        struct opengpu_shared_range range_before[CS_TEMPS][4], range_yes[CS_TEMPS][4];
        unsigned address_before = b->address_defined, address_yes;
        unsigned visible_before = b->shared_visible, visible_yes;
        if (materialize_control_temporaries(b, ir, i)) return -1;
        if (source(b, &node->in.Src[0], 0, 22)) return -1;
        splat(b, 23, 0);
        unsigned sync = b->p.words; word(b, 0); word(b, 0);
        memcpy(before, b->reg, sizeof(before));
        memcpy(expr_before, b->expr, sizeof(expr_before));
        memcpy(range_before, b->ranges, sizeof(range_before));
        unsigned yes_end = node->alternative < node->end ? node->alternative : node->end;
        ++b->cf_depth;
        if (span(b, ir, i + 1, yes_end) || materialize_control_temporaries(b, ir, yes_end)) return -1;
        --b->cf_depth;
        word(b, 0x205bu);
        unsigned taken = b->p.words;
        memcpy(yes, b->reg, sizeof(yes)); address_yes = b->address_defined;
        visible_yes = b->shared_visible;
        memcpy(expr_yes, b->expr, sizeof(expr_yes));
        memcpy(range_yes, b->ranges, sizeof(range_yes));
        memcpy(b->reg, before, sizeof(before)); b->address_defined = address_before;
        b->shared_visible = visible_before;
        memcpy(b->expr, expr_before, sizeof(expr_before));
        memcpy(b->ranges, range_before, sizeof(range_before));
        ++b->cf_depth;
        if (node->alternative < node->end && span(b, ir, node->alternative + 1, node->end)) return -1;
        if (materialize_control_temporaries(b, ir, node->end)) return -1;
        --b->cf_depth;
        word(b, 0x205bu);
        unsigned marker = b->p.words; word(b, 0x205bu);
        if (b->failed || sync >= 512 || sync + 1 >= 512) return -1;
        b->p.code[sync] = branch_word(3, 0, 0, (marker - sync) * 4);
        /* Zero condition takes the textual else; neither VL nor v0 qualifies
         * SIMT comparison. Hardware retains each path's warp active mask. */
        b->p.code[sync + 1] = branch_word(0, 22, 23, (taken - sync - 1) * 4);
        for (unsigned t = 0; t < CS_TEMPS; t++) for (unsigned c = 0; c < 4; c++) {
            if (!yes[t][c]) {
                b->reg[t][c] = 0; b->expr[t][c] = (struct shared_expr){0};
                b->ranges[t][c] = (struct opengpu_shared_range){0};
            } else {
                b->ranges[t][c] = opengpu_range_join(b->ranges[t][c], range_yes[t][c]);
                struct shared_expr a = b->expr[t][c], z = expr_yes[t][c];
                if (a.kind != z.kind || a.scale != z.scale || a.offset != z.offset)
                    b->expr[t][c] = (struct shared_expr){0};
            }
        }
        b->address_defined &= address_yes;
        if (b->shared_visible > visible_yes) b->shared_visible = visible_yes;
        i = node->end;
    }
    return b->failed ? -1 : 0;
}

static void image_info(const struct build *b,struct opengpu_cs_image_info *images)
{
    if(images){
        memcpy(images->targets,b->image_target,sizeof(b->image_target));
        images->atomics=b->image_atomics;
        images->float_exchange=b->image_float_exchange;
    }
}

static void texture_usage(const struct build *b, struct opengpu_cs_texture_info *info)
{
    if (!info) return;
    /* The linker has already populated the targets and shadow mask. */
    info->array_units = b->array_units;
    info->mip_units = b->mip_units;
    info->multisample_units = b->multisample_units;
}

static int control_program(const void *tokens, const struct opengpu_cs_shared *shared,
                           const struct opengpu_native_tess_texture_link *textures,
                           struct opengpu_cs_program *out, struct opengpu_cs_image_info *images,
                           struct opengpu_cs_texture_info *texture_info)
{
    struct build b;
    struct tgsi_parse_context p;
    struct cf_instruction *ir = calloc(512, sizeof(*ir));
    unsigned count = 0, depth = 0, stack[CS_IF_DEPTH], ended = 0;
    bool saw_control = false;
    int result = -1;
    if (!ir) return -1;
    memset(&b, 0, sizeof(b)); b.cf = 1; b.next_reg = 2;
    b.shared = shared;
    /* Direct linked fetches and gathers can feed structured control flow.
     * Rebuild the parameters at each use and retain all destination channels.
     * Straight-line texture liveness cannot be reused across a join. */
    b.texture_link = textures;
    b.texture_coordinate_temp = -1;
    if (tgsi_parse_init(&p, tokens) != TGSI_PARSE_OK) goto done;
    while (!tgsi_parse_end_of_tokens(&p)) {
        tgsi_parse_token(&p);
        if (ended) goto parsed;
        switch (p.FullToken.Token.Type) {
        case TGSI_TOKEN_TYPE_DECLARATION:
            if (count || declaration(&b, &p.FullToken.FullDeclaration)) goto parsed;
            break;
        case TGSI_TOKEN_TYPE_IMMEDIATE:
            if (count || b.nimm == (shared ? CS_IMMS : CS_LEGACY_IMMS)) goto parsed;
            for (unsigned c = 0; c < 4; c++) b.imm[b.nimm][c] = p.FullToken.FullImmediate.u[c].Uint;
            b.nimm++;
            break;
        case TGSI_TOKEN_TYPE_PROPERTY: {
            const struct tgsi_full_property *v = &p.FullToken.FullProperty;
            unsigned n = v->Property.PropertyName;
            if (count || n < TGSI_PROPERTY_CS_FIXED_BLOCK_WIDTH || n > TGSI_PROPERTY_CS_FIXED_BLOCK_DEPTH ||
                !v->u[0].Data || b.p.fixed_block[n - TGSI_PROPERTY_CS_FIXED_BLOCK_WIDTH]) goto parsed;
            b.p.fixed_block[n - TGSI_PROPERTY_CS_FIXED_BLOCK_WIDTH] = v->u[0].Data;
            break;
        }
        case TGSI_TOKEN_TYPE_INSTRUCTION: {
            if (count == 512) goto parsed;
            struct cf_instruction *node = &ir[count];
            node->in = p.FullToken.FullInstruction; node->alternative = node->end = 512;
            const struct tgsi_instruction *in = &node->in.Instruction;
            unsigned op = in->Opcode;
            if (in->Texture && saw_control) goto parsed;
            if (op == TGSI_OPCODE_BGNLOOP || op == TGSI_OPCODE_UIF) saw_control = true;
            if (op == TGSI_OPCODE_BGNLOOP || op == TGSI_OPCODE_ENDLOOP) {
                if (in->Memory || in->NumDstRegs || in->NumSrcRegs) goto parsed;
                if (op == TGSI_OPCODE_BGNLOOP) {
                    if (depth == CS_IF_DEPTH) goto parsed;
                    stack[depth++] = count;
                } else {
                    if (!depth) goto parsed;
                    struct cf_instruction *owner = &ir[stack[depth - 1]];
                    if (owner->in.Instruction.Opcode != TGSI_OPCODE_BGNLOOP) goto parsed;
                    owner->end = count;
                    depth--;
                }
            } else if (op == TGSI_OPCODE_UIF || op == TGSI_OPCODE_ELSE || op == TGSI_OPCODE_ENDIF) {
                if (in->Memory || in->NumDstRegs || in->NumSrcRegs != (op == TGSI_OPCODE_UIF ? 1u : 0u)) goto parsed;
                if (op == TGSI_OPCODE_UIF) {
                    if (depth == CS_IF_DEPTH) goto parsed;
                    stack[depth++] = count;
                } else {
                    if (!depth) goto parsed;
                    struct cf_instruction *owner = &ir[stack[depth - 1]];
                    if (owner->in.Instruction.Opcode != TGSI_OPCODE_UIF) goto parsed;
                    if (op == TGSI_OPCODE_ELSE) {
                        if (owner->alternative != 512) goto parsed;
                        owner->alternative = count;
                    } else {
                        owner->end = count; depth--;
                        unsigned target = owner->alternative < count ? owner->alternative : count;
                        if (owner->in.Instruction.Label && owner->in.Label.Label != target) goto parsed;
                        if (owner->alternative < count) {
                            struct cf_instruction *alt = &ir[owner->alternative];
                            if (alt->in.Instruction.Label && alt->in.Label.Label != count) goto parsed;
                        }
                    }
                }
            } else if (op == TGSI_OPCODE_BRK) {
                if (in->Memory || in->NumDstRegs || in->NumSrcRegs) goto parsed;
            } else if (op == TGSI_OPCODE_END) {
                if (depth || in->NumDstRegs || in->NumSrcRegs || in->Memory) goto parsed;
                ended = 1;
            } else if (in->NumDstRegs && node->in.Dst[0].Register.File == TGSI_FILE_TEMPORARY) {
                const struct tgsi_dst_register *d = &node->in.Dst[0].Register;
                if (d->Index < 0 || (unsigned)d->Index >= CS_TEMPS || !d->WriteMask ||
                    (d->WriteMask & ~b.declared[d->Index])) goto parsed;
                for (unsigned c = 0; c < 4; c++) if (!shared && (d->WriteMask & (1u << c)) && !b.planned[d->Index][c]) {
                    if (b.next_reg > 21) goto parsed;
                    b.planned[d->Index][c] = b.next_reg++;
                }
            }
            count++;
            break;
        }
        default: goto parsed;
        }
    }
    if (!ended || !count || depth) goto parsed;
    b.cf_count = count;
    word(&b, 0x01007557u);
    if (shared) word(&b, 0xc1007057u | shared->lanes << 15);
    if (span(&b, ir, 0, count - 1)) goto parsed;
    word(&b, 0x0330000fu); word(&b, 0x30500073u);
    if (!b.failed &&
        (!b.scoped_barrier || opengpu_shader_uniform_barriers(b.p.code, b.p.words - 1u)) &&
        (!shared || (b.shared_used && (b.p.shared_atomics || b.scoped_barrier) && b.p.fixed_block[0] &&
        b.p.fixed_block[0] <= 128 && b.p.fixed_block[1] == 1 && b.p.fixed_block[2] == 1 &&
        !(b.p.fixed_block[0] % shared->lanes)))) {
        *out = b.p;
        image_info(&b, images);
        texture_usage(&b, texture_info);
        result = 0;
    }
parsed:
    tgsi_parse_free(&p);
done:
    free(ir);
    return result;
}

static int emit_program(const void *tokens, const struct opengpu_cs_shared *shared,
                        const struct opengpu_native_tess_texture_link *textures,
                        struct opengpu_cs_program *out, struct opengpu_cs_image_info *images,
                        struct opengpu_cs_texture_info *texture_info)
{
    struct build b;
    struct tgsi_parse_context p;
    unsigned observed[CS_TOKENS + 2] = {0}, pending[CS_TEMPS][4] = {{0}};
    unsigned last_use[CS_TEMPS][4] = {{0}};
    int ended = 0;unsigned compact_images=0,float_images=0;
    bool sampler_array = false, checked_sample = false;
    if (!tokens || !out || (textures && !opengpu_checked_texture_link(textures)) ||
        packets(tokens, textures != NULL, &sampler_array, &checked_sample)) return -1;
    if (tgsi_parse_init(&p, tokens) != TGSI_PARSE_OK) return -1;
    while (!tgsi_parse_end_of_tokens(&p)) {
        tgsi_parse_token(&p);
        if (p.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION) {
            const struct tgsi_full_instruction *full = &p.FullToken.FullInstruction;
            const struct tgsi_instruction *in = &full->Instruction;
            unsigned position = p.Position - in->NrTokens - 1;
            if(in->NumSrcRegs && storage_atomic_operation(in->Opcode)>=0 &&
                full->Src[0].Register.File==TGSI_FILE_IMAGE)compact_images=1;
            if(in->Opcode==TGSI_OPCODE_ATOMXCHG && in->Memory && in->NumSrcRegs &&
                full->Src[0].Register.File==TGSI_FILE_IMAGE && full->Memory.Format==PIPE_FORMAT_R32_FLOAT)
                float_images=1;
            for (unsigned s = 0; s < in->NumSrcRegs; s++) {
                const struct tgsi_src_register *src = &full->Src[s].Register;
                if (src->File != TGSI_FILE_TEMPORARY || src->Index < 0 ||
                    (unsigned)src->Index >= CS_TEMPS) continue;
                for (unsigned c = 0; c < 4; c++) {
                    unsigned component = swizzle(src, c), definition = pending[src->Index][component];
                    last_use[src->Index][component]=position;
                    if (definition) observed[definition] |= 1u << component;
                }
            }
            if (in->Texture && in->Opcode == TGSI_OPCODE_TG4 && full->Texture.NumOffsets == 1) {
                const struct tgsi_texture_offset *offset = &full->TexOffsets[0];
                if (offset->File == TGSI_FILE_TEMPORARY && (unsigned)offset->Index < CS_TEMPS) {
                    const unsigned components[] = {offset->SwizzleX, offset->SwizzleY};
                    for (unsigned c = 0; c < 2; ++c) {
                        const unsigned component = components[c], temporary = (unsigned)offset->Index;
                        const unsigned definition = pending[temporary][component];
                        last_use[temporary][component] = position;
                        if (definition) observed[definition] |= 1u << component;
                    }
                }
            }
            if (in->NumDstRegs) {
                const struct tgsi_dst_register *dst = &full->Dst[0].Register;
                if (dst->File == TGSI_FILE_TEMPORARY && dst->Index >= 0 &&
                    (unsigned)dst->Index < CS_TEMPS)
                    for (unsigned c = 0; c < 4; c++) if (dst->WriteMask & (1u << c))
                        pending[dst->Index][c] = in->Texture &&
                            (in->Opcode == TGSI_OPCODE_TXF || in->Opcode == TGSI_OPCODE_TXF_LZ) ? position : 0;
            }
        }
        if (p.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION &&
            (p.FullToken.FullInstruction.Instruction.Opcode == TGSI_OPCODE_UIF ||
             p.FullToken.FullInstruction.Instruction.Opcode == TGSI_OPCODE_ELSE ||
             p.FullToken.FullInstruction.Instruction.Opcode == TGSI_OPCODE_ENDIF ||
             p.FullToken.FullInstruction.Instruction.Opcode == TGSI_OPCODE_BGNLOOP ||
             p.FullToken.FullInstruction.Instruction.Opcode == TGSI_OPCODE_ENDLOOP)) {
            tgsi_parse_free(&p);
            if (sampler_array || (shared && checked_sample)) return -1;
            return control_program(tokens, shared, checked_sample ? textures : NULL,
                                   out, images, texture_info);
        }
    }
    tgsi_parse_free(&p);
    memset(&b, 0, sizeof(b));
    b.texture_observed = observed;
    b.texture_coordinate_temp = -1;
    b.shared = shared;
    b.texture_link = sampler_array || checked_sample ? textures : NULL;
    b.compact_image_atomics=compact_images;
    b.recycle_temporaries=float_images;
    b.next_reg = 2;
    if (tgsi_parse_init(&p, tokens) != TGSI_PARSE_OK) return -1;
    word(&b, 0x01007557u); /* VLMAX e32,m1,tu,mu -> scratch x10; preserve x5..7 */
    /* Shared admission proves full physical warps, rather than treating VLMAX
     * as the entire workgroup. Keep the scratch result and legacy prologue. */
    if (shared) word(&b, 0xc1007057u | shared->lanes << 15);
    while (!tgsi_parse_end_of_tokens(&p)) {
        int ret = 0;
        if (ended) { b.failed = 1; break; }
        tgsi_parse_token(&p);
        switch (p.FullToken.Token.Type) {
        case TGSI_TOKEN_TYPE_DECLARATION:
            ret = declaration(&b, &p.FullToken.FullDeclaration); break;
        case TGSI_TOKEN_TYPE_IMMEDIATE: {
            unsigned c;
            if (b.nimm == (shared ? CS_IMMS : CS_LEGACY_IMMS)) { ret = -1; break; }
            for (c = 0; c < 4; c++) b.imm[b.nimm][c] = p.FullToken.FullImmediate.u[c].Uint;
            b.nimm++;
            break;
        }
        case TGSI_TOKEN_TYPE_PROPERTY: {
            const struct tgsi_full_property *v = &p.FullToken.FullProperty;
            unsigned n = v->Property.PropertyName;
            if (n < TGSI_PROPERTY_CS_FIXED_BLOCK_WIDTH || n > TGSI_PROPERTY_CS_FIXED_BLOCK_DEPTH ||
                !v->u[0].Data || b.p.fixed_block[n - TGSI_PROPERTY_CS_FIXED_BLOCK_WIDTH]) ret = -1;
            else b.p.fixed_block[n - TGSI_PROPERTY_CS_FIXED_BLOCK_WIDTH] = v->u[0].Data;
            break;
        }
        case TGSI_TOKEN_TYPE_INSTRUCTION: {
            const struct tgsi_full_instruction *in = &p.FullToken.FullInstruction;
            b.texture_position = p.Position - in->Instruction.NrTokens - 1;
            ret = instruction(&b, in);
            if (in->Instruction.NumDstRegs &&
                in->Dst[0].Register.File == TGSI_FILE_TEMPORARY &&
                in->Dst[0].Register.Index == b.texture_coordinate_temp &&
                (in->Dst[0].Register.WriteMask & (1u << b.texture_coordinate_component)))
                b.texture_coordinate_temp = -1;
            if (ret == 1) { ended = 1; ret = 0; }
            /* A float exchange sequence can write more than twenty distinct
             * TGSI components while keeping fewer than twenty live. Recycle
             * only after the complete instruction has consumed its inputs.
             * Last-use includes every source swizzle conservatively. Programs
             * without float exchange retain their register assignment. */
            if (b.recycle_temporaries) for (unsigned t=0;t<CS_TEMPS;t++)
                for (unsigned c=0;c<4;c++) if (last_use[t][c]<=b.texture_position)
                    b.reg[t][c]=0;
            break;
        }
        default: ret = -1;
        }
        if (ret < 0) { b.failed = 1; break; }
    }
    tgsi_parse_free(&p);
    word(&b, 0x0330000fu);
    word(&b, 0x30500073u);
    if (!ended || b.failed || (shared && (!b.shared_used || !b.p.fixed_block[0] || b.p.fixed_block[0] > 128 ||
        b.p.fixed_block[1] != 1 || b.p.fixed_block[2] != 1 ||
        b.p.fixed_block[0] % shared->lanes))) return -1;
    *out = b.p;
    image_info(&b,images);
    texture_usage(&b, texture_info);
    return 0;
}

int opengpu_cs_emit(const void *tokens, struct opengpu_cs_program *out)
{
    return emit_program(tokens, NULL, NULL, out, NULL, NULL);
}

int opengpu_cs_emit_shared(const void *tokens, const struct opengpu_cs_shared *shared,
                          struct opengpu_cs_program *out)
{
    if (!shared) return -1;
    return opengpu_cs_emit_resources(tokens,shared,out,NULL);
}

int opengpu_cs_emit_resources(const void *tokens, const struct opengpu_cs_shared *shared,
                             struct opengpu_cs_program *out, unsigned image_targets[4])
{
    struct opengpu_cs_image_info images;
    int result=opengpu_cs_emit_image_info(tokens,shared,out,image_targets?&images:NULL);
    if (!result && image_targets) memcpy(image_targets,images.targets,sizeof(images.targets));
    return result;
}

int opengpu_cs_emit_image_info(const void *tokens, const struct opengpu_cs_shared *shared,
                             struct opengpu_cs_program *out, struct opengpu_cs_image_info *images)
{
    return opengpu_cs_emit_linked_textures(tokens, shared, NULL, out, images, NULL);
}

int opengpu_cs_emit_linked_textures(const void *tokens, const struct opengpu_cs_shared *shared,
    const struct opengpu_native_tess_texture_link *textures,
    struct opengpu_cs_program *out, struct opengpu_cs_image_info *images,
    struct opengpu_cs_texture_info *texture_info)
{
    if (textures && !texture_info) return -1;
    if (shared && (!shared->bytes || !shared->lanes || shared->lanes > 31 ||
        (shared->lanes & (shared->lanes - 1)) || !shared->required_bytes ||
        ((shared->base | shared->bytes | shared->required_bytes) & 3u) ||
        shared->required_bytes > shared->bytes ||
        (uint64_t)shared->base + shared->bytes > UINT64_C(0x100000000))) return -1;
    return emit_program(tokens, shared, textures, out, images, texture_info);
}
