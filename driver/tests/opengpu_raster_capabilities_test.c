#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "opengpu_raster_capabilities.h"

static void test_line_width_range(void)
{
    struct opengpu_line_width_range range;
    const uint32_t gri1_word = 0x01014001u;

    assert(opengpu_decode_line_width_range(gri1_word, &range) == 0);
    assert(range.minimum == 1u);
    assert(range.maximum == 64u);
    assert(range.granularity == 1u);
    assert(range.multisample_same == 1);
    assert(opengpu_line_width_as_float(range.minimum) == 1.0f);
    assert(opengpu_line_width_as_float(range.maximum) == 64.0f);

    assert(opengpu_decode_line_width_range(0x01014000u, &range) == -1);
    assert(opengpu_decode_line_width_range(0x01000101u, &range) == -1);
    assert(opengpu_decode_line_width_range(0x01000001u, &range) == -1);
    assert(opengpu_decode_line_width_range(0x00004001u, &range) == -1);
    assert(opengpu_decode_line_width_range(gri1_word, NULL) == -1);

    assert(opengpu_decode_line_width_range(0x00020001u, &range) == -1);
    assert(opengpu_decode_line_width_range(0x00020201u, &range) == 0);
    assert(range.minimum == 1u);
    assert(range.maximum == 2u);
    assert(range.granularity == 2u);
}

struct raster_fixture {
    u32 words[8];
    unsigned int reads;
};

static u32 read_raster_word(void *opaque, u32 reg)
{
    struct raster_fixture *fixture = opaque;
    const u32 offset = reg - OPENGPU_NATIVE_BINNED_RASTER_CAPABILITIES;
    assert(offset < sizeof(fixture->words) && !(offset & 3));
    fixture->reads++;
    return fixture->words[offset / 4u];
}

static void test_line_width_discovery(void)
{
    struct raster_fixture fixture = {.words = {0x47524901u, 8u, [7] = 0x01014001u}};
    const u32 end = OPENGPU_NATIVE_BINNED_RASTER_CAPABILITIES + sizeof(fixture.words);
    u32 width = ~0u;

    assert(opengpu_read_native_raster_line_width(false, 0, &fixture, read_raster_word, &width));
    assert(!width && !fixture.reads);
    assert(!opengpu_read_native_raster_line_width(true, end - 1, &fixture, read_raster_word, &width));
    assert(!width && !fixture.reads);
    assert(opengpu_read_native_raster_line_width(true, end, &fixture, read_raster_word, &width));
    assert(width == 0x01014001u && fixture.reads == 3);
    fixture.words[7] |= 0x02000000u;
    assert(!opengpu_read_native_raster_line_width(true, end, &fixture, read_raster_word, &width));
    assert(!width);
    fixture.words[1] = 7u;
    assert(!opengpu_read_native_raster_line_width(true, end, &fixture, read_raster_word, &width));
    assert(!width);
}

int main(void)
{
    test_line_width_range();
    test_line_width_discovery();
    return 0;
}
