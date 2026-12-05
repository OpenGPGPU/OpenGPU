/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stddef.h>
#include "../opengpu_native_preflight_features.h"

struct device {
    u32 words[8];
    unsigned int reads;
};
static u32 read_register(void *context, u32 address)
{
    struct device *d = context;
    assert(address >= 0x4e0u && address < 0x500u && !(address & 3u));
    ++d->reads;
    return d->words[(address - 0x4e0u) / 4u];
}
static u32 read_formats(void *context, u32 address)
{
    assert(address >= 0x220u && address < 0x240u);
    return read_register(context, address - 0x220u + 0x4e0u);
}

static void test_compressed_formats(void)
{
    const u32 canonical[] = {0x47544601u, 8u, 1u, 7u, 93u, 0xffffffffu, 0xffffffffu, 3u};
    struct device d = { { 0 }, 0 };
    for (unsigned int i = 0; i < 8; ++i)
        d.words[i] = canonical[i];
    assert(!opengpu_native_compressed_texture_formats_supported(false, 0x1000, &d, read_formats));
    assert(!opengpu_native_compressed_texture_formats_supported(true, 0x23f, &d, read_formats));
    assert(!d.reads);
    assert(opengpu_native_compressed_texture_formats_supported(true, 0x240, &d, read_formats));
    assert(d.reads == 8);
    for (unsigned int i = 0; i < 8; ++i) {
        d.words[i] ^= 1u;
        assert(!opengpu_native_compressed_texture_formats_supported(true, 0x240, &d, read_formats));
        d.words[i] = canonical[i];
    }
    d.words[4] = 65;
    assert(!opengpu_native_compressed_texture_formats_supported(true, 0x240, &d, read_formats));
}

int main(void)
{
    test_compressed_formats();
    /* Literal software contract, independent of the generated encoder. */
    const u32 canonical[8] = { 0x474e5001u, 8u, 512u, 2048u,
                              2048u, 512u, 15u, 0u };
    const u32 flags = 1u << 16;
    const u32 caps = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE;
    struct device d = { { 0 }, 0 };
    bool transport;
    unsigned int i, bit;

    for (i = 0; i < 8; ++i)
        d.words[i] = canonical[i];
    for (i = 0; i < 2; ++i) {
        transport = true;
        assert(opengpu_read_native_preflight_support(1u + i, 0u, 0u,
                   0u, NULL, NULL, &transport));
        assert(!transport && d.reads == 0);
    }
    transport = true;
    assert(!opengpu_read_native_preflight_support(1u, flags, caps,
                0x1000u, &d, read_register, &transport));
    assert(!transport && d.reads == 0);
    assert(!opengpu_read_native_preflight_support(2u, flags, caps,
                0x4ffu, &d, read_register, &transport));
    assert(!transport && d.reads == 0);
    for (i = 0; i < 2; ++i) {
        const u32 missing = i ? GPU_CAP_PROTECTED_VM_STATE : GPU_CAP_UNIFIED_COMMANDS;
        assert(!opengpu_read_native_preflight_support(2u, flags, caps & ~missing,
                    0x500u, &d, read_register, &transport));
        assert(!transport && d.reads == 0);
    }
    assert(!opengpu_read_native_preflight_support(2u, flags, caps,
                0x500u, &d, NULL, &transport));
    assert(!transport && d.reads == 0);
    assert(!opengpu_read_native_preflight_support(2u, flags, caps,
                0x500u, &d, read_register, NULL));
    assert(d.reads == 0);
    assert(opengpu_read_native_preflight_support(2u, flags, caps,
                0x500u, &d, read_register, &transport));
    assert(transport && d.reads == 8);

    /* Includes all unknown/reserved bits, as well as missing required bits. */
    for (i = 0; i < 8; ++i) {
        for (bit = 0; bit < 32; ++bit) {
            d.words[i] = canonical[i] ^ (1u << bit);
            d.reads = 0;
            transport = true;
            assert(!opengpu_read_native_preflight_support(2u, flags, caps,
                        0x500u, &d, read_register, &transport));
            assert(!transport && d.reads == i + 1);
        }
        d.words[i] = canonical[i];
    }
    d.reads = 0;
    assert(opengpu_read_native_preflight_support(2u, flags, caps,
                0x500u, &d, read_register, &transport));
    assert(transport && d.reads == 8);
    return 0;
}
