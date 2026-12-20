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
    d.words[4] = 95;
    assert(opengpu_native_compressed_texture_formats_supported(true, 0x240, &d, read_formats));
    d.words[4] = 129;
    assert(!opengpu_native_compressed_texture_formats_supported(true, 0x240, &d, read_formats));
}

static u32 read_indexed_blend(void *context, u32 address)
{
    assert(address >= 0x400u && address < 0x420u);
    return read_register(context, address - 0x400u + 0x4e0u);
}

static void test_indexed_blend(void)
{
    struct device d = {{0x47444201u, 8u, 6u, 4u, 0x7fffu, 0x1fu, 0x7fu, 0u}, 0};
    assert(!opengpu_native_indexed_blend_supported(false, 0x420, &d, read_indexed_blend));
    assert(!opengpu_native_indexed_blend_supported(true, 0x41f, &d, read_indexed_blend));
    assert(!d.reads);
    assert(opengpu_native_indexed_blend_supported(true, 0x420, &d, read_indexed_blend));
    assert(d.reads == 8);
    for (unsigned i = 0; i < 8; ++i) {
        for (unsigned bit = 0; bit < 32; ++bit) {
            d.words[i] ^= 1u << bit;
            d.reads = 0;
            assert(!opengpu_native_indexed_blend_supported(true, 0x420, &d, read_indexed_blend));
            assert(d.reads == i + 1);
            d.words[i] ^= 1u << bit;
        }
    }
}

struct texture_operations {
    u32 texture[8];
    u32 operations[16];
    unsigned int operation_reads;
};

static u32 read_texture_operations(void *context, u32 address)
{
    struct texture_operations *d = context;
    assert(!(address & 3u));
    if (address >= 0x200u && address < 0x220u)
        return d->texture[(address - 0x200u) / 4u];
    assert(address >= 0x2c0u && address < 0x300u);
    ++d->operation_reads;
    return d->operations[(address - 0x2c0u) / 4u];
}

static void test_fixed_depth_filtering(void)
{
    struct texture_operations d = {
        .texture = {0x47545801u, 8u, 3u, 0x7ffu, 7u, 16u, 16383u, 0x1fu},
        .operations = {0x47544f01u, 16u, 1u, 0x3000007cu, 0x3000007cu, 0xffu, 15u, 7u,
                       7u, 3u, 32u, 16u, 15u, 93u, 0x7fu, 0x0007fff8u},
    };
    assert(!opengpu_native_fixed_depth_filtering_supported(false, 0x300, &d, read_texture_operations));
    assert(!opengpu_native_fixed_depth_filtering_supported(true, 0x2ff, &d, read_texture_operations));
    d.texture[3] ^= 1024u;
    assert(!opengpu_native_fixed_depth_filtering_supported(true, 0x300, &d, read_texture_operations));
    assert(!d.operation_reads);
    d.texture[3] ^= 1024u;
    assert(opengpu_native_fixed_depth_filtering_supported(true, 0x300, &d, read_texture_operations));
    bool gather, multisample;
    opengpu_native_texture_operation_discovery(true, 0x300, &d, read_texture_operations, &gather, &multisample);
    assert(gather && multisample);
    d.operations[4] ^= 1u << OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_GATHER;
    opengpu_native_texture_operation_discovery(true, 0x300, &d, read_texture_operations, &gather, &multisample);
    assert(!gather && multisample);
    d.operations[4] ^= 1u << OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_GATHER;
    d.operations[5] ^= 1u;
    opengpu_native_texture_operation_discovery(true, 0x300, &d, read_texture_operations, &gather, &multisample);
    assert(!gather && !multisample);
    d.operations[5] ^= 1u;
    for (unsigned int i = 0; i < 3; ++i) {
        d.operations[i] ^= 1u;
        assert(!opengpu_native_fixed_depth_filtering_supported(true, 0x300, &d, read_texture_operations));
        d.operations[i] ^= 1u;
    }
    for (unsigned int i = 3; i < 5; ++i) {
        d.operations[i] ^= 1u << 4;
        assert(!opengpu_native_fixed_depth_filtering_supported(true, 0x300, &d, read_texture_operations));
        d.operations[i] ^= 1u << 4;
    }
    d.operations[14] = 0x3fu;
    assert(!opengpu_native_fixed_depth_filtering_supported(true, 0x300, &d, read_texture_operations));
    assert(!opengpu_native_texture_operation_features(true, 0x300, &d, read_texture_operations));
    for (unsigned int fixed = 0; fixed < 2; ++fixed)
        for (unsigned int fp32 = 0; fp32 < 2; ++fp32)
            for (unsigned int arrays = 0; arrays < 2; ++arrays) {
                const u32 features = (64u * fixed) | (128u * fp32) |
                    (OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_FRAGMENT_SAMPLER_ARRAYS * arrays);

                d.operations[14] = 0x8000003fu | features;
                assert(opengpu_native_texture_operation_features(true, 0x300, &d, read_texture_operations) == features);
                assert(opengpu_native_fixed_depth_filtering_supported(true, 0x300, &d, read_texture_operations) == fixed);
            }
    const u32 interleaved = OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_INTERLEAVED_MULTISAMPLE;
    const u32 fetch_samples = 1u << OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_MULTISAMPLE_FETCH;
    d.operations[14] = 64u | interleaved;
    assert(opengpu_native_texture_operation_features(true, 0x300, &d, read_texture_operations) == (64u | interleaved));
    for (unsigned int i = 3; i < 5; ++i) {
        d.operations[i] &= ~fetch_samples;
        assert(opengpu_native_texture_operation_discovery(true, 0x300, &d, read_texture_operations,
            &gather, &multisample) == 64u);
        assert(gather && !multisample);
        d.operations[i] |= fetch_samples;
    }
    const u32 packed = OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_PACKED_STENCIL;
    const u32 fetch = 1u << OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPTURED_FETCH;
    d.operations[14] |= packed;
    assert(opengpu_native_texture_operation_features(true, 0x300, &d, read_texture_operations) == (64u | interleaved));
    d.operations[13] = 95;
    assert(opengpu_native_texture_operation_features(true, 0x300, &d, read_texture_operations) ==
        (64u | interleaved | packed));
    for (unsigned int i = 3; i < 5; ++i) {
        d.operations[i] &= ~fetch;
        assert(opengpu_native_texture_operation_features(true, 0x300, &d, read_texture_operations) ==
            (64u | interleaved));
        d.operations[i] |= fetch;
    }
    assert(!opengpu_native_texture_operation_features(false, 0x300, &d, read_texture_operations));
}

int main(void)
{
    test_compressed_formats();
    test_indexed_blend();
    test_fixed_depth_filtering();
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

    /* GNP1 bit 4 requires each of the four independent GCR1 services.
     * Bits 5 and 6 each require protected source transport. */
    for (unsigned mask = 0; mask < 32; ++mask) {
        u32 resource = flags | ((mask & 16) << 13) | ((mask & 1) << 4) | ((mask & 2) << 4) |
            ((mask & 4) << 6) | ((mask & 8) << 7);
        for (unsigned feature = 0; feature < 256; ++feature) {
            bool buffers = true, bounded = true, texels = true;
            bool legal = (feature & ~0x70u) == 15 &&
                (!(feature & 16) || (mask & 15) == 15) && (!(feature & 96) || (mask & 16));
            d.words[6] = feature;
            d.reads = 0;
            assert(opengpu_read_native_preflight_features(2u, resource, caps,
                0x500u, &d, read_register, &transport, &buffers, &bounded, &texels) == legal);
            assert(transport == legal && buffers == (legal && (feature & 16)));
            assert(bounded == (legal && (feature & 32)));
            assert(texels == (legal && (feature & 64)));
            assert(d.reads == (legal ? 8u : 7u));
        }
    }
    d.words[6] = 127;
    d.words[7] = 1;
    d.reads = 0;
    bool buffers = true, bounded = true, texels = true;
    assert(!opengpu_read_native_preflight_features(2u, flags | 0x20530u, caps,
        0x500u, &d, read_register, &transport, &buffers, &bounded, &texels));
    assert(!transport && !buffers && !bounded && !texels && d.reads == 8);
    return 0;
}
