/* Host-side decoding of the immutable GRI1 line-width range.
 *
 * GRI1 word 7 packs integer minima, maxima, granularity and flags. Software
 * converts the integer bounds to float for ALIASED_LINE_WIDTH_RANGE and the
 * matching multisample query; this header is not a GPU register interface.
 */
#ifndef OPENGPU_RASTER_CAPABILITIES_H
#define OPENGPU_RASTER_CAPABILITIES_H

#ifndef __KERNEL__
#include <stdbool.h>
#endif
#include "gpu_abi.h"
#include "opengpu_native_binned_abi.h"

#define OPENGPU_RASTER_LINE_WIDTH_MIN_SHIFT 0u
#define OPENGPU_RASTER_LINE_WIDTH_MIN_MASK 0xffu
#define OPENGPU_RASTER_LINE_WIDTH_MAX_SHIFT 8u
#define OPENGPU_RASTER_LINE_WIDTH_MAX_MASK 0xff00u
#define OPENGPU_RASTER_LINE_WIDTH_GRANULARITY_SHIFT 16u
#define OPENGPU_RASTER_LINE_WIDTH_GRANULARITY_MASK 0xff0000u
#define OPENGPU_RASTER_LINE_WIDTH_FLAGS_SHIFT 24u
#define OPENGPU_RASTER_LINE_WIDTH_FLAGS_MASK 0xff000000u
#define OPENGPU_RASTER_LINE_WIDTH_MULTISAMPLE_SAME 1u

struct opengpu_line_width_range {
    u32 minimum;
    u32 maximum;
    u32 granularity;
    int multisample_same;
};

static inline int opengpu_decode_line_width_range(
    u32 word, struct opengpu_line_width_range *out)
{
    const struct opengpu_line_width_range range = {
        .minimum = (word & OPENGPU_RASTER_LINE_WIDTH_MIN_MASK) >> OPENGPU_RASTER_LINE_WIDTH_MIN_SHIFT,
        .maximum = (word & OPENGPU_RASTER_LINE_WIDTH_MAX_MASK) >> OPENGPU_RASTER_LINE_WIDTH_MAX_SHIFT,
        .granularity = (word & OPENGPU_RASTER_LINE_WIDTH_GRANULARITY_MASK) >> OPENGPU_RASTER_LINE_WIDTH_GRANULARITY_SHIFT,
        .multisample_same = !!(word & (OPENGPU_RASTER_LINE_WIDTH_MULTISAMPLE_SAME << OPENGPU_RASTER_LINE_WIDTH_FLAGS_SHIFT)),
    };

    if (!out || !range.minimum || range.minimum > range.maximum || !range.granularity ||
        ((word >> OPENGPU_RASTER_LINE_WIDTH_FLAGS_SHIFT) & ~OPENGPU_RASTER_LINE_WIDTH_MULTISAMPLE_SAME))
        return -1;
    *out = range;
    return 0;
}

/* Native descriptor preflight requires the native vertex input registers,
 * which expose GRI1. Legacy hosts may leave this address unmapped. */
static inline bool opengpu_read_native_raster_line_width(
    bool descriptor_preflight, unsigned long long mmio_bytes, void *context,
    u32 (*read_reg)(void *, u32), u32 *line_width)
{
    const u32 base = OPENGPU_NATIVE_BINNED_RASTER_CAPABILITIES;
    struct opengpu_line_width_range range;
    u32 word;

    if (!line_width)
        return false;
    *line_width = 0;
    if (!descriptor_preflight)
        return true;
    if (!read_reg || mmio_bytes < base + 4u * OPENGPU_NATIVE_BINNED_RASTER_CAPABILITY_WORDS ||
        read_reg(context, base) != OPENGPU_NATIVE_BINNED_RASTER_CAPABILITY_MAGIC ||
        read_reg(context, base + 4u) != OPENGPU_NATIVE_BINNED_RASTER_CAPABILITY_WORDS)
        return false;
    word = read_reg(context, base + 4u * OPENGPU_NATIVE_BINNED_RASTER_CAPABILITY_LINE_WIDTH_WORD);
    if (opengpu_decode_line_width_range(word, &range))
        return false;
    *line_width = word;
    return true;
}

#ifndef __KERNEL__
static inline float opengpu_line_width_as_float(u32 width)
{
    return (float)width;
}
#endif

#endif
