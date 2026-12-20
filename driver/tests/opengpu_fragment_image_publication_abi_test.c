#include <assert.h>
#include <string.h>
#include "../opengpu_fragment_publication.h"
#include "../opengpu_shader_image_publication_abi.h"
#include "../opengpu_typed_fragment_state_abi.h"

_Static_assert(sizeof(struct opengpu_shader_image_publication) == 64, "GIR1 size");
_Static_assert(OPENGPU_TYPED_FRAGMENT_STATE_IMAGE_VERSION_WORD == 13, "GFS1 image version");
_Static_assert(OPENGPU_TYPED_FRAGMENT_STATE_IMAGE_ADDRESS_WORD == 14, "GFS1 image address");
_Static_assert(OPENGPU_SHADER_IMAGE_PUBLICATION_TABLE_LIMIT_BITS == 33, "exclusive 4 GiB limit");
_Static_assert(OPENGPU_SHADER_IMAGE_PUBLICATION_TABLE_LIMIT_WORD == 9, "GIR1 limit position");
_Static_assert(OPENGPU_SHADER_IMAGE_PUBLICATION_STAGE_FRAGMENT == 1, "fragment stage");

_Static_assert(sizeof(struct opengpu_fragment_publication) == 64, "GIR2 size");
_Static_assert(OPENGPU_FRAGMENT_PUBLICATION_STORAGE_BYTES == 256, "four GSB1 records");
_Static_assert(OPENGPU_FRAGMENT_PUBLICATION_COUNTER_BYTES == 64, "one counter record");

static void reject(u32 address, struct opengpu_fragment_publication_desc d)
{
    struct opengpu_fragment_publication prior, out;
    memset(&prior, 0xa5, sizeof(prior));
    out = prior;
    assert(!opengpu_encode_fragment_publication(&out, address, &d));
    assert(!memcmp(&prior, &out, sizeof(out)));
}

int main(void)
{
    const u32 expected[] = {
        0x47495202, 64, 2, 7, 11, 13, 1, 1, 0x2000, 0x2400, 0,
        1, 0x3000, 2, 0x3100, 0
    };
    struct opengpu_fragment_publication out;
    struct opengpu_fragment_publication_desc d = {
        7, 11, 13, 1, 0x2000, 0x2400, 1, 0x3000, 2, 0x3100
    };
    memset(&out, 0xa5, sizeof(out));
    assert(opengpu_encode_fragment_publication(&out, 0x1000, &d));
    assert(!memcmp(out.words, expected, sizeof(expected)));
    assert(!opengpu_encode_fragment_publication(NULL, 0x1000, &d));
    assert(!opengpu_encode_fragment_publication(&out, 0x1000, NULL));
    reject(0x1001, d);
    reject(0x2000, d);
    reject(0x30c0, d);
    reject(0x3100, d);
#define INVALID(field, value) do { \
        struct opengpu_fragment_publication_desc bad = d; \
        bad.field = (value); \
        reject(0x1000, bad); \
    } while (0)
    INVALID(image_version, 0);
    INVALID(image_version, 2);
    INVALID(image_base, 0x2400);
    INVALID(image_limit, 0x2440);
    INVALID(image_limit, 0x100000100ULL);
    INVALID(storage_version, 0);
    INVALID(storage_version, 3);
    INVALID(storage_base, 0x1fc0);
    INVALID(storage_base, 0xffffff40);
    INVALID(storage_base, 0x3001);
    INVALID(counter_base, 0x23c0);
    INVALID(counter_base, 0x30c0);
    INVALID(counter_base, 0x3101);
    INVALID(counter_version, 0);
    INVALID(counter_version, 3);
#undef INVALID
    d.image_limit = 1ULL << 32;
    d.image_base = 0xffffff00;
    assert(opengpu_encode_fragment_publication(&out, 0x1000, &d));
    assert(out.words[9] == 0 && out.words[10] == 1);
    d.image_version = d.image_base = d.image_limit = 0;
    d.storage_base = 0xffffff00;
    d.counter_version = d.counter_base = 0;
    assert(opengpu_encode_fragment_publication(&out, 0x1000, &d));
    assert(out.words[12] == 0xffffff00 && !out.words[13] && !out.words[14]);
    d.storage_version = d.storage_base = 0;
    reject(0x1000, d);
    d.counter_base = 0xffffffc0;
    d.counter_version = 2;
    assert(opengpu_encode_fragment_publication(&out, 0x1000, &d));
    assert(out.words[14] == 0xffffffc0 && !out.words[11] && !out.words[12]);
    return 0;
}
