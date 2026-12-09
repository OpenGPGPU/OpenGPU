/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_NIR_TO_TGSI_H
#define OPENGPU_NATIVE_NIR_TO_TGSI_H

#include "compiler/nir/nir_builder.h"
#ifdef __cplusplus
extern "C" {
#endif
#include "nir/nir_to_tgsi.h"
#ifdef __cplusplus
}
#endif

static inline nir_ssa_def *opengpu_pack_half(nir_builder *b, nir_ssa_def *source)
{
    nir_ssa_def *magnitude = nir_iand_imm(b, source, 0x7fffffff);
    nir_ssa_def *sign = nir_iand_imm(b, nir_ushr_imm(b, source, 16), 0x8000);

    /* The retained bit supplies the extra increment at ties with an odd
     * result. Subtract the exponent bias before narrowing to ten bits. */
    nir_ssa_def *odd = nir_iand_imm(b, nir_ushr_imm(b, magnitude, 13), 1);
    nir_ssa_def *rounded = nir_iadd(b, nir_iadd_imm(b, magnitude, 0xfff - 0x38000000), odd);
    nir_ssa_def *normal = nir_ushr_imm(b, rounded, 13);

    /* FP32 spacing at 0.5 equals the half subnormal step, 2^-24.
     * This sum rounds to the desired number of steps, including ties. */
    const bool exact = b->exact;
    b->exact = true;
    nir_ssa_def *biased = nir_fadd(b, magnitude, nir_imm_float(b, 0.5f));
    b->exact = exact;
    nir_ssa_def *subnormal = nir_iadd_imm(b, biased, -0x3f000000);
    nir_ssa_def *finite = nir_bcsel(b, nir_ult(b, magnitude, nir_imm_int(b, 0x38800000)), subnormal, normal);

    /* Preserve the leading NaN payload, including the quiet bit. A payload
     * lost by truncation must still produce a NaN. */
    nir_ssa_def *payload = nir_iand_imm(b, nir_ushr_imm(b, magnitude, 13), 0x3ff);
    nir_ssa_def *nan = nir_ior_imm(b, nir_ior(b, payload, nir_b2i32(b, nir_ieq_imm(b, payload, 0))), 0x7c00);
    nir_ssa_def *special = nir_bcsel(b, nir_ult(b, nir_imm_int(b, 0x7f800000), magnitude),
                                    nan, nir_imm_int(b, 0x7c00));
    nir_ssa_def *bits = nir_bcsel(b, nir_ult(b, magnitude, nir_imm_int(b, 0x47800000)), finite, special);
    return nir_ior(b, sign, bits);
}

static inline nir_ssa_def *opengpu_unpack_half(nir_builder *b, nir_ssa_def *source)
{
    nir_ssa_def *magnitude = nir_iand_imm(b, source, 0x7fff);
    nir_ssa_def *sign = nir_ishl_imm(b, nir_iand_imm(b, source, 0x8000), 16);
    nir_ssa_def *shifted = nir_ishl_imm(b, magnitude, 13);
    nir_ssa_def *normal = nir_iadd_imm(b, shifted, 0x38000000);
    nir_ssa_def *special = nir_iadd_imm(b, shifted, 0x70000000);

    /* Build 0.5 plus the half subnormal magnitude as FP32 bits. Removing
     * the bias in FP32 is exact, including when the magnitude is zero. */
    nir_ssa_def *biased = nir_iadd_imm(b, magnitude, 0x3f000000);
    const bool exact = b->exact;
    b->exact = true;
    nir_ssa_def *subnormal = nir_fadd(b, biased, nir_imm_float(b, -0.5f));
    b->exact = exact;
    nir_ssa_def *bits = nir_bcsel(b, nir_ult(b, magnitude, nir_imm_int(b, 0x7c00)), normal, special);
    bits = nir_bcsel(b, nir_ult(b, magnitude, nir_imm_int(b, 0x0400)), subnormal, bits);
    return nir_ior(b, sign, bits);
}

static inline nir_ssa_def *opengpu_pack_normalized(nir_builder *b, nir_ssa_def *source,
                                                   unsigned bits, bool is_signed)
{
    const unsigned mask = (1u << bits) - 1;
    const unsigned scale = mask >> is_signed;
    nir_ssa_def *magnitude;
    if (is_signed) {
        magnitude = nir_iand_imm(b, source, 0x7fffffff);
    } else {
        /* The unsigned conversion maps inputs with the sign bit set to zero. */
        nir_ssa_def *nonnegative = nir_iadd_imm(b, nir_ushr_imm(b, source, 31), -1);
        magnitude = nir_iand(b, source, nonnegative);
    }
    nir_ssa_def *one = nir_imm_float(b, 1.0f);
    nir_ssa_def *clamped = nir_bcsel(b, nir_ult(b, magnitude, one), magnitude, one);
    if (is_signed)
        clamped = nir_ior(b, clamped, nir_iand_imm(b, source, 0x80000000));

    /* FP32 spacing at 1.5 * 2^23 is one for the whole quantized range.
     * Preserve the rounding of the scale and the round-to-even addition. */
    const bool exact = b->exact;
    b->exact = true;
    nir_ssa_def *scaled = nir_fmul_imm(b, clamped, scale);
    nir_ssa_def *biased = nir_fadd_imm(b, scaled, 12582912.0f);
    b->exact = exact;
    nir_ssa_def *quantized = nir_iadd_imm(b, biased, -0x4b400000);
    nir_ssa_def *values = nir_iand_imm(b, quantized, mask);
    nir_ssa_def *packed = nir_imm_int(b, 0);
    for (unsigned i = 0; i < 32 / bits; ++i)
        packed = nir_ior(b, packed, nir_ishl_imm(b, nir_channel(b, values, i), i * bits));
    return packed;
}

static inline nir_ssa_def *opengpu_unpack_normalized(nir_builder *b, nir_ssa_def *source,
                                                     unsigned bits, bool is_signed)
{
    const unsigned mask = (1u << bits) - 1;
    const unsigned count = 32 / bits;
    nir_ssa_def *components[4];
    for (unsigned i = 0; i < count; ++i)
        components[i] = nir_iand_imm(b, nir_ushr_imm(b, source, i * bits), mask);
    nir_ssa_def *values = nir_vec(b, components, count);
    if (!is_signed)
        return nir_fmul_imm(b, nir_u2f32(b, values), 1.0 / mask);

    /* Sign-extend each field and clamp its most negative encoding to -1. */
    const int sign = 1 << (bits - 1);
    nir_ssa_def *extended = nir_iadd_imm(b, nir_ixor(b, values, nir_imm_int(b, sign)), -sign);
    nir_ssa_def *clamped = nir_bcsel(b, nir_ieq_imm(b, extended, -sign), nir_imm_int(b, 1 - sign), extended);
    return nir_fmul_imm(b, nir_i2f32(b, clamped), 1.0 / (sign - 1));
}

static inline nir_ssa_def *opengpu_low_bits(nir_builder *b, nir_ssa_def *width)
{
    /* The shift count for widths 1 through 32 is 32 - width. */
    nir_ssa_def *ones = nir_imm_int(b, -1);
    nir_ssa_def *last = nir_iadd_imm(b, width, -1);
    nir_ssa_def *shift = nir_ixor(b, nir_iand_imm(b, last, 31), nir_imm_int(b, 31));
    return nir_bcsel(b, nir_ieq_imm(b, width, 0), nir_imm_int(b, 0), nir_ushr(b, ones, shift));
}

static inline nir_ssa_def *opengpu_high_bits(nir_builder *b, nir_ssa_def *offset)
{
    nir_ssa_def *shift = nir_iand_imm(b, offset, 31);
    return nir_bcsel(b, nir_ieq_imm(b, offset, 32), nir_imm_int(b, 0),
                     nir_ishl(b, nir_imm_int(b, -1), shift));
}

static inline nir_ssa_def *opengpu_extract_bits(nir_builder *b, nir_ssa_def *source, nir_ssa_def *offset,
                                                nir_ssa_def *width, bool is_signed)
{
    nir_ssa_def *shifted = nir_ushr(b, source, nir_iand_imm(b, offset, 31));
    nir_ssa_def *extracted = nir_iand(b, shifted, opengpu_low_bits(b, width));
    if (!is_signed)
        return extracted;

    nir_ssa_def *last = nir_iand_imm(b, nir_iadd_imm(b, width, -1), 31);
    nir_ssa_def *sign = nir_ishl(b, nir_imm_int(b, 1), last);
    nir_ssa_def *negative = nir_ine_imm(b, nir_iand(b, extracted, sign), 0);
    nir_ssa_def *extension = nir_bcsel(b, negative, opengpu_high_bits(b, width), nir_imm_int(b, 0));
    return nir_ior(b, extracted, extension);
}

static inline nir_ssa_def *opengpu_insert_bits(nir_builder *b, nir_ssa_def *base, nir_ssa_def *insert,
                                               nir_ssa_def *offset, nir_ssa_def *width)
{
    nir_ssa_def *end = nir_iadd(b, offset, width);
    nir_ssa_def *keep = nir_ior(b, opengpu_low_bits(b, offset), opengpu_high_bits(b, end));
    nir_ssa_def *field = nir_iand(b, insert, opengpu_low_bits(b, width));
    nir_ssa_def *shifted = nir_ishl(b, field, nir_iand_imm(b, offset, 31));
    return nir_ior(b, nir_iand(b, base, keep), shifted);
}

static inline nir_ssa_def *opengpu_count_bits(nir_builder *b, nir_ssa_def *source)
{
    nir_ssa_def *pairs = nir_iadd(b, nir_iand_imm(b, source, 0x55555555),
        nir_iand_imm(b, nir_ushr_imm(b, source, 1), 0x55555555));
    nir_ssa_def *nibbles = nir_iadd(b, nir_iand_imm(b, pairs, 0x33333333),
        nir_iand_imm(b, nir_ushr_imm(b, pairs, 2), 0x33333333));
    nir_ssa_def *bytes = nir_iand_imm(b, nir_iadd(b, nibbles, nir_ushr_imm(b, nibbles, 4)), 0x0f0f0f0f);
    return nir_ushr_imm(b, nir_imul_imm(b, bytes, 0x01010101), 24);
}

static inline nir_ssa_def *opengpu_find_msb(nir_builder *b, nir_ssa_def *source, bool is_signed)
{
    if (is_signed) {
        /* Signed findMSB locates the first zero below a negative sign bit. */
        nir_ssa_def *negative = nir_ult(b, nir_imm_int(b, INT32_MAX), source);
        source = nir_ixor(b, source, nir_b2b32(b, negative));
    }

    /* Fill every bit below the highest one. The population minus one is
     * its index, including -1 when the original word had no set bits. */
    for (unsigned shift = 1; shift < 32; shift <<= 1)
        source = nir_ior(b, source, nir_ushr_imm(b, source, shift));
    return nir_iadd_imm(b, opengpu_count_bits(b, source), -1);
}

static inline nir_ssa_def *opengpu_find_lsb(nir_builder *b, nir_ssa_def *source)
{
    nir_ssa_def *zero = nir_imm_int(b, 0);
    nir_ssa_def *value = source;
    nir_ssa_def *index = zero;
    for (unsigned span = 16; span; span >>= 1) {
        const unsigned mask = (1u << span) - 1;
        nir_ssa_def *empty = nir_ieq_imm(b, nir_iand_imm(b, value, mask), 0);
        nir_ssa_def *shift = nir_bcsel(b, empty, nir_imm_int(b, span), zero);
        index = nir_ior(b, index, shift);
        if (span > 1)
            value = nir_ushr(b, value, shift);
    }
    return nir_bcsel(b, nir_ieq_imm(b, source, 0), nir_imm_int(b, -1), index);
}

static inline bool opengpu_lowered_alu(const nir_instr *instruction, const void *unused)
{
    (void)unused;
    if (instruction->type != nir_instr_type_alu)
        return false;
    const nir_alu_instr *alu = nir_instr_as_alu(instruction);
    switch (alu->op) {
    case nir_op_bitfield_insert: case nir_op_ibitfield_extract: case nir_op_ubitfield_extract:
    case nir_op_bit_count: case nir_op_find_lsb: case nir_op_ufind_msb: case nir_op_ifind_msb:
        return nir_src_bit_size(alu->src[0].src) == 32;
    case nir_op_pack_half_2x16: case nir_op_pack_half_2x16_split:
    case nir_op_unpack_half_2x16: case nir_op_unpack_half_2x16_split_x: case nir_op_unpack_half_2x16_split_y:
    case nir_op_pack_unorm_2x16: case nir_op_pack_unorm_4x8:
    case nir_op_pack_snorm_2x16: case nir_op_pack_snorm_4x8:
    case nir_op_unpack_unorm_2x16: case nir_op_unpack_unorm_4x8:
    case nir_op_unpack_snorm_2x16: case nir_op_unpack_snorm_4x8:
        return true;
    default: return false;
    }
}

static inline nir_ssa_def *opengpu_lower_alu(nir_builder *b, nir_instr *instruction, void *unused)
{
    (void)unused;
    nir_alu_instr *alu = nir_instr_as_alu(instruction);
    nir_ssa_def *src = nir_ssa_for_alu_src(b, alu, 0);
    switch (alu->op) {
    case nir_op_bitfield_insert:
        return opengpu_insert_bits(b, src, nir_ssa_for_alu_src(b, alu, 1),
            nir_ssa_for_alu_src(b, alu, 2), nir_ssa_for_alu_src(b, alu, 3));
    case nir_op_ibitfield_extract:
    case nir_op_ubitfield_extract:
        return opengpu_extract_bits(b, src, nir_ssa_for_alu_src(b, alu, 1),
            nir_ssa_for_alu_src(b, alu, 2), alu->op == nir_op_ibitfield_extract);
    case nir_op_bit_count: return opengpu_count_bits(b, src);
    case nir_op_find_lsb: return opengpu_find_lsb(b, src);
    case nir_op_ufind_msb: case nir_op_ifind_msb:
        return opengpu_find_msb(b, src, alu->op == nir_op_ifind_msb);
    case nir_op_pack_unorm_2x16: return opengpu_pack_normalized(b, src, 16, false);
    case nir_op_pack_unorm_4x8: return opengpu_pack_normalized(b, src, 8, false);
    case nir_op_pack_snorm_2x16: return opengpu_pack_normalized(b, src, 16, true);
    case nir_op_pack_snorm_4x8: return opengpu_pack_normalized(b, src, 8, true);
    case nir_op_unpack_unorm_2x16: return opengpu_unpack_normalized(b, src, 16, false);
    case nir_op_unpack_unorm_4x8: return opengpu_unpack_normalized(b, src, 8, false);
    case nir_op_unpack_snorm_2x16: return opengpu_unpack_normalized(b, src, 16, true);
    case nir_op_unpack_snorm_4x8: return opengpu_unpack_normalized(b, src, 8, true);
    default: break;
    }
    if (alu->op == nir_op_pack_half_2x16 || alu->op == nir_op_pack_half_2x16_split) {
        nir_ssa_def *low = alu->op == nir_op_pack_half_2x16 ? nir_channel(b, src, 0) : src;
        nir_ssa_def *high = alu->op == nir_op_pack_half_2x16 ? nir_channel(b, src, 1) : nir_ssa_for_alu_src(b, alu, 1);
        nir_ssa_def *packed_low = opengpu_pack_half(b, low);
        nir_ssa_def *packed_high = opengpu_pack_half(b, high);
        return nir_ior(b, packed_low, nir_ishl_imm(b, packed_high, 16));
    }
    if (alu->op == nir_op_unpack_half_2x16_split_x)
        return opengpu_unpack_half(b, src);
    nir_ssa_def *hi = opengpu_unpack_half(b, nir_ushr_imm(b, src, 16));
    return alu->op == nir_op_unpack_half_2x16_split_y ? hi : nir_vec2(b, opengpu_unpack_half(b, src), hi);
}

static inline const struct tgsi_token *opengpu_native_nir_to_tgsi(nir_shader *nir, struct pipe_screen *screen)
{
    nir_shader_compiler_options options = *nir->options;
    /* TGSI represents the two halves of extended multiplication separately. */
    options.lower_mul_2x32_64 = true;
    options.lower_bitfield_extract_to_shifts = true;
    options.lower_bitfield_insert_to_shifts = true;
    options.lower_bitfield_reverse = true;
    options.lower_bit_count = true;
    options.lower_uadd_carry = true;
    options.lower_usub_borrow = true;
    options.lower_iabs = true;
    options.lower_isign = true;
    /* nir_to_tgsi consumes the shader before the temporary options expire. */
    nir->options = &options;
    NIR_PASS_V(nir, nir_shader_lower_instructions, opengpu_lowered_alu, opengpu_lower_alu, NULL);
    NIR_PASS_V(nir, nir_lower_alu);
    return (const struct tgsi_token *)nir_to_tgsi(nir, screen);
}

#endif
