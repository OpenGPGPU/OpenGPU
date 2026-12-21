/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_IMAGE_TGSI_H
#define OPENGPU_IMAGE_TGSI_H
#include "opengpu_buffer_views.h"
#include "opengpu_image_usage.h"
#include "tgsi/tgsi_parse.h"

/* Both emitters reserve v26..v29 for the result. The caller checks the
 * stage's control-flow and destination rules and commits those registers. */
struct build;
struct opengpu_image_ops {
    int (*source)(struct build *, const struct tgsi_full_src_register *, unsigned, unsigned);
    void (*splat)(struct build *, unsigned, uint32_t);
    void (*resource)(struct build *, unsigned, unsigned, unsigned, unsigned, unsigned);
    void (*word)(struct build *, uint32_t);
};

static inline int opengpu_declare_image(struct opengpu_image_usage *images, const struct tgsi_full_declaration *d)
{
    const unsigned first = d->Range.First, last = d->Range.Last;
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
    for (unsigned i = first; i <= last; i++) {
        if (images->declared & (1u << i)) return -1;
        images->declared |= 1u << i;
        if (d->Image.Writable) images->writable |= 1u << i;
        images->formats[i] = (unsigned)format;
        images->targets[i] = target;
    }
    return 0;
}

static inline int opengpu_emit_image(struct build *b, const struct opengpu_image_ops *ops,
    struct opengpu_image_usage *images, const struct tgsi_full_instruction *in)
{
    const struct tgsi_instruction *i = &in->Instruction;
    const struct tgsi_dst_register *d = &in->Dst[0].Register;
    unsigned op = i->Opcode, store = op == TGSI_OPCODE_STORE, query = op == TGSI_OPCODE_RESQ;
    unsigned index = (unsigned)(store ? d->Index : in->Src[0].Register.Index);
    if (!i->Memory || i->Texture || i->NumDstRegs != 1 ||
        i->NumSrcRegs != (query ? 1u : 2u) || index >= 4 || !(images->declared & (1u << index)) ||
        /* Coherent buffer images use the same uncached, acknowledged typed
         * access and shared-L2 invalidation path. Other qualifier contracts
         * remain unsupported; do not erase them during lowering. */
        (in->Memory.Qualifier & ~TGSI_MEMORY_COHERENT) || in->Memory.Padding ||
        in->Memory.Texture != (images->targets[index] == 0 ? TGSI_TEXTURE_2D :
            images->targets[index] == 1 ? TGSI_TEXTURE_2D_ARRAY :
            images->targets[index] == 2 ? TGSI_TEXTURE_CUBE :
            images->targets[index] == 3 ? TGSI_TEXTURE_3D : TGSI_TEXTURE_BUFFER) ||
        opengpu_buffer_image_format(in->Memory.Format) != (int)images->formats[index] ||
        (store && (!(images->writable & (1u << index)) || d->WriteMask != 15))) return -1;
    unsigned format = images->formats[index];
    unsigned target = images->targets[index];
    unsigned controls = target | opengpu_buffer_native_kind(format) << 3 | 1u << 5 | format << 6;
    if (query) {
        const unsigned axes = target == 5 ? 1 : target == 1 || target == 3 ? 3 : 2;
        if (!d->WriteMask || d->WriteMask & ~((1u << axes) - 1)) return -1;
        ops->splat(b, 24, index); ops->splat(b, 23, controls);
        for (unsigned c = 0; c < axes; ++c)
            if (d->WriteMask & (1u << c))
                ops->resource(b, 27, target == 5 ? 0 : c + 1, 26 + c, 24, 23);
        images->queries |= 1u << index;
        return 0;
    }
    /* Capture the coordinate before loading other sources; source() may use
     * scratch v22..25/v31 but cannot overwrite this reserved staged v26. */
    if (ops->source(b, &in->Src[store ? 0 : 1], 0, 26)) return -1;
    if (target != 5 && ops->source(b, &in->Src[store ? 0 : 1], 1, 27)) return -1;
    if (target != 0 && target != 5 && ops->source(b, &in->Src[store ? 0 : 1], 2, 28)) return -1;
    ops->splat(b, 24, index); ops->splat(b, 23, controls);
    ops->resource(b, 8, 0, 0, 24, 23);
    ops->splat(b, 24, 0); ops->resource(b, 8, 1, 0, target != 0 && target != 5 ? 28 : 24, 24);
    if (store) {
        /* Capture each pair immediately. No output-register copy can clobber
         * an aliased TGSI source before all source components are consumed. */
        for (unsigned pair = 0; pair < 2; pair++) {
            if (ops->source(b, &in->Src[1], pair * 2, 22) ||
                ops->source(b, &in->Src[1], pair * 2 + 1, 23)) return -1;
            ops->resource(b, 8, pair + 2, 0, 22, 23);
        }
        ops->splat(b, 24, 0); ops->resource(b, 10, 0, 0, 26, target == 5 ? 24 : 27);
        images->writes |= 1u << index;
        ops->word(b, 0x0330000fu);
        return 0;
    }
    ops->resource(b, 9, 0, 26, 26, target == 5 ? 24 : 27);
    for (unsigned c = 1; c < 4; c++) if (d->WriteMask & (1u << c))
        ops->resource(b, 11, c, 26 + c, 0, 0);
    images->reads |= 1u << index;
    return 0;
}

static inline int opengpu_emit_image_atomic(struct build *b, const struct opengpu_image_ops *ops,
    struct opengpu_image_usage *images, const struct tgsi_full_instruction *in, unsigned operation)
{
    const struct tgsi_instruction *i = &in->Instruction;
    const struct tgsi_dst_register *d = &in->Dst[0].Register;
    const struct tgsi_src_register *resource = &in->Src[0].Register;
    unsigned index = (unsigned)resource->Index;
    if (i->NumDstRegs != 1 || i->NumSrcRegs != (operation == 9 ? 4u : 3u) ||
        d->File != TGSI_FILE_TEMPORARY || d->WriteMask != 1 || !i->Memory || i->Texture || i->Label ||
        resource->File != TGSI_FILE_IMAGE || resource->Index < 0 || index >= 4 ||
        !(images->declared & images->writable & (1u << index)) ||
        (in->Memory.Qualifier & ~TGSI_MEMORY_COHERENT) || in->Memory.Padding ||
        opengpu_buffer_image_format(in->Memory.Format) != (int)images->formats[index]) return -1;
    unsigned format = images->formats[index], target = images->targets[index];
    if ((format != OPENGPU_TEXTURE_FORMAT_R32I && format != OPENGPU_TEXTURE_FORMAT_R32UI &&
            !(format == OPENGPU_TEXTURE_FORMAT_R32F && operation == 0)) ||
        ((operation == 5 || operation == 6) && format != OPENGPU_TEXTURE_FORMAT_R32I) ||
        ((operation == 7 || operation == 8) && format != OPENGPU_TEXTURE_FORMAT_R32UI) ||
        in->Memory.Texture != (target == 0 ? TGSI_TEXTURE_2D : target == 1 ? TGSI_TEXTURE_2D_ARRAY :
            target == 2 ? TGSI_TEXTURE_CUBE : target == 3 ? TGSI_TEXTURE_3D : TGSI_TEXTURE_BUFFER)) return -1;
    /* Capture coordinates before staging parameters. v30 is persistent ADDR0;
     * after pair1 captures Z, v28/v29 retain value/compare across uniform loads. */
    if (ops->source(b, &in->Src[1], 0, 26) ||
        (target != 5 && ops->source(b, &in->Src[1], 1, 27)) ||
        (target != 0 && target != 5 && ops->source(b, &in->Src[1], 2, 28))) return -1;
    ops->splat(b,24,index);
    ops->splat(b,23,target | opengpu_buffer_native_kind(format) << 3 | 1u << 5 | format << 6);
    ops->resource(b,8,0,0,24,23);
    ops->splat(b,24,0);ops->resource(b,8,1,0,target != 0 && target != 5 ? 28 : 24,24);
    /* TGSI CAS operands are compare,replacement. The native tuple is value,compare. */
    if (ops->source(b,&in->Src[operation == 9 ? 3 : 2],0,28)) return -1;
    if (operation == 9) { if (ops->source(b,&in->Src[2],0,29)) return -1; }
    else ops->splat(b,29,0);
    ops->resource(b,8,2,0,28,29);
    ops->splat(b,24,0);
    unsigned native = operation == 9 ? 7 : operation >= 7 ? operation - 2 : operation;
    ops->resource(b,23,native,26,26,target == 5 ? 24 : 27);
    images->atomics |= 1u << index;
    if(format == OPENGPU_TEXTURE_FORMAT_R32F)images->float_exchange |= 1u << index;
    images->reads |= 1u << index;images->writes |= 1u << index;
    return 0;
}

#endif
