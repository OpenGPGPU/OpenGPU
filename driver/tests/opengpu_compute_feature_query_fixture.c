/* Actual compute feature-query ioctl under a small hardware-capability matrix. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include "opengpu_drm.h"
#include "gpu_abi.h"
#include "opengpu_compute_resource_abi.h"
#include "opengpu_compute_features.h"
#include "opengpu_native_sample_transport_features.h"
#include "opengpu_tessellation_joint_host.h"
#include "opengpu_visibility_query_abi.h"
struct opengpu_device { struct { bool clip_depth,sampler_nearest,pixel_center,sampler_axis_wrap,sampler_biased_clamp,sampler_mirrored_repeat,viewport,depth_range,constant_blend,compute_texture_transport,compute_storage_transport,compute_image_transport,compute_counter_transport,compute_uniform_transport,compute_indirect_transport; u32 capabilities,shader_config,compute_resource_flags,native_raster_line_width; struct opengpu_compute_local_limits compute_local_limits; struct opengpu_compute_shared_limits compute_shared_limits;
    struct opengpu_protected_tessellation_joint_profile joint_tessellation;
    struct opengpu_protected_tessellation_joint_geometry_profile joint_geometry;
    struct opengpu_native_source_limits native_sources;
    u32 native_sample_discovery[OPENGPU_PARAM_NATIVE_SAMPLE_WORDS];
    bool native_compressed_texture_formats;
    bool native_fixed_depth_filtering;
    bool native_fp32_filtering;
    bool native_fragment_sampler_arrays;
    bool native_interleaved_multisample;
    bool native_packed_stencil;
    bool native_texture_gather;
    bool native_texture_multisample;
    u32 native_visibility_features;
    bool native_sample_transport, native_descriptor_preflight, native_screen_linear, native_indexed_blend;
    bool native_layered_transport;
} hw; struct { bool enabled; } mmu; };
struct drm_device { struct opengpu_device *dev; };
struct drm_file { int unused; };
static struct opengpu_device *dev_get_drvdata(struct opengpu_device *d) { return d; }
static int opengpu_hw_protected_tessellation_joint_geometry_profile(const struct opengpu_device *gpu,
    struct opengpu_protected_tessellation_joint_geometry_profile *profile)
{
    if (!gpu->hw.joint_geometry.available)
        return -EOPNOTSUPP;
    *profile = gpu->hw.joint_geometry;
    return 0;
}
#include "feature_query_under_test.inc"
int main(void)
{
    struct opengpu_device gpu={0};struct drm_device drm={.dev=&gpu};struct drm_file file={0};
    struct drm_opengpu_param p={.param=OPENGPU_PARAM_DRIVER_FEATURES};
    _Static_assert(OPENGPU_COMPUTE_RESOURCE_BUFFER_BOUNDS_V1 == (1u << 25), "GCR1 bounds");
    _Static_assert(OPENGPU_PARAM_GRAPHICS_UNIFORM_BOUNDS==13 && OPENGPU_GRAPHICS_UNIFORM_BOUNDS==1,
        "graphics uniform bounds ABI");
    _Static_assert(OPENGPU_PARAM_NATIVE_FRAGMENT_BUFFERS==14 && OPENGPU_FRAGMENT_BUFFER_BOUNDS==2,
        "native fragment buffer ABI");
    _Static_assert(OPENGPU_PARAM_VERTEX_ATTRIBUTE_BOUNDS==16 && OPENGPU_VERTEX_ATTRIBUTE_BOUNDS==4,
        "vertex attribute bounds ABI");
    _Static_assert(OPENGPU_PARAM_GRAPHICS_TEXEL_FETCH_BOUNDS==18 && OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS==8,
        "graphics texel fetch bounds ABI");
    for(unsigned bits=0;bits<128;bits++){
        p.param=OPENGPU_PARAM_VERTEX_ATTRIBUTE_BOUNDS;
        gpu.mmu.enabled=!!(bits&1);
        gpu.hw.native_descriptor_preflight=!!(bits&2);
        gpu.hw.native_sources.available=!!(bits&4);
        gpu.hw.native_sources.vertex_bounds=!!(bits&8);
        gpu.hw.native_sources.fragment_buffers=!!(bits&16);
        gpu.hw.native_sources.uniform_bounds=!!(bits&32);
        gpu.hw.native_sources.texel_fetch_bounds=!!(bits&64);
        p.value=99;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file) && p.value==((bits&15)==15));
        p.param=OPENGPU_PARAM_GRAPHICS_TEXEL_FETCH_BOUNDS;
        p.value=99;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file) && p.value==((bits&71)==71));
    }
    gpu=(struct opengpu_device){0};
    p.param=OPENGPU_PARAM_NATIVE_FRAGMENT_BUFFERS;
    for(unsigned bits=0;bits<16;bits++){
        gpu.mmu.enabled=!!(bits&1);
        gpu.hw.native_descriptor_preflight=!!(bits&2);
        gpu.hw.native_sources.available=!!(bits&4);
        gpu.hw.native_sources.fragment_buffers=!!(bits&8);
        p.value=99;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file) && p.value==(bits==15));
    }
    gpu.hw.native_sources.fragment_buffers=false;
    p.param=OPENGPU_PARAM_GRAPHICS_UNIFORM_BOUNDS;
    for(unsigned bits=0;bits<16;bits++){
        gpu.mmu.enabled=!!(bits&1);
        gpu.hw.native_descriptor_preflight=!!(bits&2);
        gpu.hw.native_sources.available=!!(bits&4);
        gpu.hw.native_sources.uniform_bounds=!!(bits&8);
        p.value=99;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file) && p.value==(bits==15));
    }
    gpu=(struct opengpu_device){0};
    _Static_assert(OPENGPU_COMPUTE_RESOURCE_IMAGE_DIMENSIONS_V1 == (1u << 27) &&
        OPENGPU_PARAM_IMAGE_DIMENSIONS == 19,
        "typed image dimensions ABI");
    p.param=OPENGPU_PARAM_IMAGE_DIMENSIONS;
    for (unsigned bits=0;bits<32;bits++) {
        gpu.hw.compute_resource_flags =
            (bits&1 ? OPENGPU_COMPUTE_RESOURCE_IMAGE_DIMENSIONS_V1 : 0) |
            (bits&2 ? OPENGPU_COMPUTE_RESOURCE_IMAGE_COMMANDS : 0);
        gpu.hw.capabilities = (bits&4 ? GPU_CAP_PROTECTED_VM_STATE : 0) |
            (bits&8 ? GPU_CAP_UNIFIED_COMMANDS : 0);
        gpu.hw.compute_image_transport = bits&16;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(p.value == (bits == 31));
    }
    gpu=(struct opengpu_device){0};
    _Static_assert(OPENGPU_COMPUTE_RESOURCE_TEXEL_FETCH_BOUNDS_V1 == (1u << 26) &&
        OPENGPU_PARAM_COMPUTE_TEXEL_FETCH_BOUNDS == 17 && OPENGPU_COMPUTE_TEXEL_FETCH_BOUNDS == 8,
        "bounded compute texel fetch ABI");
    p.param=OPENGPU_PARAM_COMPUTE_TEXEL_FETCH_BOUNDS;
    for (unsigned bits=0;bits<32;bits++) {
        gpu.hw.compute_resource_flags =
            (bits&1 ? OPENGPU_COMPUTE_RESOURCE_TEXEL_FETCH_BOUNDS_V1 : 0) |
            (bits&2 ? OPENGPU_COMPUTE_RESOURCE_TEXTURE_COMMANDS : 0);
        gpu.hw.capabilities = (bits&4 ? GPU_CAP_PROTECTED_VM_STATE : 0) |
            (bits&8 ? GPU_CAP_UNIFIED_COMMANDS : 0);
        gpu.hw.compute_texture_transport = bits&16;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(p.value == (bits == 31));
    }
    gpu=(struct opengpu_device){0};
    p.param=OPENGPU_PARAM_COMPUTE_BUFFER_BOUNDS;
    for (unsigned bits=0;bits<512;bits++) {
        gpu.hw.compute_resource_flags =
            (bits&1 ? OPENGPU_COMPUTE_RESOURCE_BUFFER_BOUNDS_V1 : 0) |
            (bits&2 ? OPENGPU_COMPUTE_RESOURCE_STORAGE_COMMANDS : 0) |
            (bits&4 ? OPENGPU_COMPUTE_RESOURCE_ATOMIC_COUNTER_COMMANDS : 0) |
            (bits&8 ? OPENGPU_COMPUTE_RESOURCE_UNIFORM_COMMANDS : 0);
        gpu.hw.capabilities = (bits&16 ? GPU_CAP_PROTECTED_VM_STATE : 0) |
            (bits&32 ? GPU_CAP_UNIFIED_COMMANDS : 0);
        gpu.hw.compute_storage_transport = bits&64;
        gpu.hw.compute_counter_transport = bits&128;
        gpu.hw.compute_uniform_transport = bits&256;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(p.value == (bits == 511));
    }
    gpu=(struct opengpu_device){0};
    p.param=OPENGPU_PARAM_DRIVER_FEATURES;
    gpu.hw.native_interleaved_multisample = true;
    gpu.hw.native_packed_stencil = true;
    for (unsigned sample = 0; sample < 2; ++sample)
        for (unsigned preflight = 0; preflight < 2; ++preflight)
            for (unsigned arrays = 0; arrays < 2; ++arrays) {
                gpu.hw.native_sample_transport = sample;
                gpu.hw.native_descriptor_preflight = preflight;
                gpu.hw.native_fragment_sampler_arrays = arrays;
                assert(!opengpu_compute_get_param_ioctl(&drm, &p, &file));
                assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_FRAGMENT_TEXTURES) == (sample && preflight));
                assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_FRAGMENT_SAMPLER_ARRAYS) ==
                    (sample && preflight && arrays));
                assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_INTERLEAVED_MULTISAMPLE) == (sample && preflight));
                assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_PACKED_STENCIL) == (sample && preflight));
            }
    gpu.hw.native_sample_transport = false;
    gpu.hw.native_descriptor_preflight = false;
    gpu.hw.native_fragment_sampler_arrays = false;
    gpu.hw.native_interleaved_multisample = false;
    {
        struct drm_opengpu_param vertex = {.param = OPENGPU_PARAM_NATIVE_VERTEX_TEXTURES, .value = ~0ull};
        assert(!opengpu_compute_get_param_ioctl(&drm, &vertex, &file) && !vertex.value);
        gpu.mmu.enabled = true;
        gpu.hw.native_sources.available = true;
        gpu.hw.native_layered_transport = true;
        gpu.hw.native_sample_transport = true;
        gpu.hw.native_descriptor_preflight = true;
        gpu.hw.native_sources.sample_words[0] = OPENGPU_NATIVE_SAMPLE_TRANSPORT_RASTER_MASK_MAGIC;
        assert(!opengpu_compute_get_param_ioctl(&drm, &vertex, &file) && !vertex.value);
        gpu.hw.native_sources.sample_words[0] = OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_MAGIC;
        assert(!opengpu_compute_get_param_ioctl(&drm, &vertex, &file) && vertex.value == 1);
        gpu.hw.native_descriptor_preflight = false;
        assert(!opengpu_compute_get_param_ioctl(&drm, &vertex, &file) && !vertex.value);
        gpu.hw.native_sample_transport = false;
        gpu.hw.native_layered_transport = false;
        gpu.hw.native_sources = (struct opengpu_native_source_limits){0};
        gpu.mmu.enabled = false;
    }
    gpu.hw.capabilities = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE;
    gpu.hw.compute_texture_transport = true;
    gpu.hw.compute_resource_flags = OPENGPU_COMPUTE_RESOURCE_TEXTURE_COMMANDS |
        OPENGPU_COMPUTE_RESOURCE_NATIVE_PROTECTED_SOURCES_V1;
    for (unsigned checked = 0; checked < 2; ++checked) {
        if (checked)
            gpu.hw.compute_resource_flags |= OPENGPU_COMPUTE_RESOURCE_CHECKED_TEXTURE_NAMESPACE_V1;
        for (unsigned gather = 0; gather < 2; ++gather)
            for (unsigned multisample = 0; multisample < 2; ++multisample) {
                gpu.hw.native_texture_gather = gather;
                gpu.hw.native_texture_multisample = multisample;
                assert(!opengpu_compute_get_param_ioctl(&drm, &p, &file));
                assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_GATHER) == (checked && gather));
                assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_TEXTURE_BORDER) == (checked && gather));
                assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_MULTISAMPLE_TEXTURES) == (checked && multisample));
            }
    }
    gpu.hw.capabilities = 0;
    gpu.hw.compute_resource_flags = 0;
    gpu.hw.compute_texture_transport = false;
    gpu.hw.native_texture_gather = false;
    gpu.hw.native_texture_multisample = false;
    for (unsigned fixed = 0; fixed < 2; ++fixed)
        for (unsigned fp32 = 0; fp32 < 2; ++fp32) {
            gpu.hw.native_fixed_depth_filtering = fixed;
            gpu.hw.native_fp32_filtering = fp32;
            assert(!opengpu_compute_get_param_ioctl(&drm, &p, &file));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_FIXED_DEPTH_FILTERING) == fixed);
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_FP32_FILTERING) == fp32);
        }
    gpu.hw.native_fixed_depth_filtering = false;
    gpu.hw.native_fp32_filtering = false;
    for (unsigned mmu = 0; mmu < 2; ++mmu)
        for (unsigned sample = 0; sample < 2; ++sample)
            for (unsigned indexed = 0; indexed < 2; ++indexed) {
                gpu.mmu.enabled = mmu;
                gpu.hw.native_sample_transport = sample;
                gpu.hw.native_indexed_blend = indexed;
                assert(!opengpu_compute_get_param_ioctl(&drm, &p, &file));
                assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_INDEXED_BLEND) == (mmu && sample && indexed));
            }
    gpu.hw.native_sample_transport = false;
    gpu.hw.native_indexed_blend = false;
    for (unsigned mmu = 0; mmu < 2; ++mmu) {
        gpu.mmu.enabled = mmu;
        for (unsigned target = 0; target < 3; ++target) {
            gpu.hw.native_visibility_features = target == 2 ? 63u : target == 1 ? 31u : 0u;
            assert(!opengpu_compute_get_param_ioctl(&drm, &p, &file));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_VISIBILITY_QUERY) == (mmu && target));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_COUNTED_VISIBILITY_QUERY) == (mmu && target == 2));
        }
    }
    gpu.hw.native_visibility_features = 0;
    struct drm_opengpu_param line_width = {.param = OPENGPU_PARAM_NATIVE_RASTER_LINE_WIDTH, .value = ~0ull};
    assert(!opengpu_compute_get_param_ioctl(&drm, &line_width, &file) && !line_width.value);
    gpu.hw.native_raster_line_width = 0x01014001u;
    assert(!opengpu_compute_get_param_ioctl(&drm, &line_width, &file) &&
        line_width.value == gpu.hw.native_raster_line_width);
    line_width.pad = 1;
    assert(opengpu_compute_get_param_ioctl(&drm, &line_width, &file) == -EINVAL);
    {
        struct drm_opengpu_param sample = {.param = OPENGPU_PARAM_NATIVE_SAMPLE_BASE};
        for (unsigned i = 0; i < OPENGPU_PARAM_NATIVE_SAMPLE_WORDS; ++i) {
            sample.param = OPENGPU_PARAM_NATIVE_SAMPLE_BASE + i;
            sample.value = ~0ull;
            assert(!opengpu_compute_get_param_ioctl(&drm, &sample, &file) && !sample.value);
            gpu.hw.native_sample_discovery[i] = 0x81000000u + i;
            assert(!opengpu_compute_get_param_ioctl(&drm, &sample, &file) &&
                sample.value == gpu.hw.native_sample_discovery[i]);
        }
        sample.param++;
        assert(opengpu_compute_get_param_ioctl(&drm, &sample, &file) == -EINVAL);
        sample.param = OPENGPU_PARAM_NATIVE_SAMPLE_BASE;
        sample.pad = 1;
        assert(opengpu_compute_get_param_ioctl(&drm, &sample, &file) == -EINVAL);
    }
    {
        struct drm_opengpu_param native={.param=OPENGPU_PARAM_NATIVE_LAYOUT,.value=~0ull};
        assert(!opengpu_compute_get_param_ioctl(&drm,&native,&file) && !native.value);
        for(unsigned i=0;i<OPENGPU_PARAM_NATIVE_CAPS_WORDS;++i){
            native.param=OPENGPU_PARAM_NATIVE_CAPS_BASE+i;native.value=~0ull;
            assert(!opengpu_compute_get_param_ioctl(&drm,&native,&file) && !native.value);
        }
        native.param=OPENGPU_PARAM_NATIVE_CAPS_BASE+OPENGPU_PARAM_NATIVE_CAPS_WORDS;
        assert(opengpu_compute_get_param_ioctl(&drm,&native,&file)==-EINVAL);
        native.param=OPENGPU_PARAM_NATIVE_CAPS_BASE;native.pad=1;
        assert(opengpu_compute_get_param_ioctl(&drm,&native,&file)==-EINVAL);
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!(p.value&OPENGPU_DRIVER_FEATURE_NATIVE_BINNED));
    }
    {
        const u32 expected[]={0x474a5001,0x4ff,0x08100207,4};
        const u32 frame[]={0x474e4303,8,0x474e4a01,0x08000200,0xc2100800,0x08000800,0xe4908000,0x8813d902};
        for(unsigned available=0;available<2;available++){
            gpu.hw.joint_tessellation=(struct opengpu_protected_tessellation_joint_profile){
                .available=!!available,.scalar_fpu=true,.transform_feedback=true,
                .domains=7,.compute_units=2,.lanes=16,.warps=8,.engines=4,
            };
            for(unsigned i=0;i<OPENGPU_PARAM_TESS_JOINT_PROFILE_WORDS;i++){
                struct drm_opengpu_param request={
                    .param=OPENGPU_PARAM_TESS_JOINT_PROFILE_BASE+i,.value=~0ull,
                };
                assert(!opengpu_compute_get_param_ioctl(&drm,&request,&file) &&
                    request.value==(available?expected[i]:0));
            }
            for(unsigned i=0;i<OPENGPU_PARAM_TESS_JOINT_FRAME_WORDS;i++){
                struct drm_opengpu_param request={.param=OPENGPU_PARAM_TESS_JOINT_FRAME_BASE+i,.value=~0ull};
                gpu.hw.native_sources.frame.words[i]=frame[i];
                assert(!opengpu_compute_get_param_ioctl(&drm,&request,&file) &&
                    request.value==(available?frame[i]:0));
            }
        }
    }
    {
        const u32 profile[3][4] = {
            {0x474a5002u, 0x8038ffu, 0x08100207u, 0x8ce58b2cu},
            {0x474a5003u, 0x8078ffu, 0x08100207u, 0x8ce58b2cu},
            {0x474a5004u, 0x807cffu, 0x08100207u, 0x8ce58b2cu},
        };
        const u32 frame[8] = {
            0x474e4305u, 8, 0x474e4a02u, 0x08000200u,
            0xc2100800u, 0x08000800u, 0xe4908000u, 0x8813db02u,
        };
        gpu.mmu.enabled = true;
        gpu.hw.native_sources.available = true;
        gpu.hw.native_descriptor_preflight = true;
        gpu.hw.native_sample_transport = true;
        for (unsigned mode = 0; mode < 4; ++mode) {
            gpu.hw.joint_geometry.available = mode != 0;
            gpu.hw.joint_geometry.version = mode;
            gpu.hw.joint_geometry.geometry_pixel_mask = mode >= 2;
            gpu.hw.joint_geometry.transform_feedback = mode == 3;
            struct drm_opengpu_param features = {.param = OPENGPU_PARAM_DRIVER_FEATURES, .value = ~0ull};
            for (unsigned layered = 0; layered < 2; ++layered)
                for (unsigned arrays = 0; arrays < 2; ++arrays) {
                    gpu.hw.native_layered_transport = layered;
                    gpu.hw.native_fragment_sampler_arrays = arrays;
                    assert(!opengpu_compute_get_param_ioctl(&drm, &features, &file));
                    assert(!!(features.value & OPENGPU_DRIVER_FEATURE_TESS_JOINT_GEOMETRY) == (mode != 0));
                    assert(!!(features.value & OPENGPU_DRIVER_FEATURE_NATIVE_VERTEX_FEEDBACK) == (mode == 3 && layered));
                    assert(!!(features.value & OPENGPU_DRIVER_FEATURE_NATIVE_FRAGMENT_SAMPLER_ARRAYS) == arrays);
                }
            for (unsigned i = 0; i < 4; ++i) {
                struct drm_opengpu_param request = {
                    .param = OPENGPU_PARAM_TESS_JOINT_GEOMETRY_PROFILE_BASE + i, .value = ~0ull,
                };
                assert(!opengpu_compute_get_param_ioctl(&drm, &request, &file) &&
                    request.value == (mode ? profile[mode - 1][i] : 0));
            }
            for (unsigned i = 0; i < 8; ++i) {
                struct drm_opengpu_param request = {
                    .param = OPENGPU_PARAM_TESS_JOINT_GEOMETRY_FRAME_BASE + i, .value = ~0ull,
                };
                gpu.hw.native_sources.frame.words[i] = frame[i];
                assert(!opengpu_compute_get_param_ioctl(&drm, &request, &file) &&
                    request.value == (mode ? frame[i] : 0));
            }
        }
        struct drm_opengpu_param end = {
            .param = OPENGPU_PARAM_TESS_JOINT_GEOMETRY_FRAME_BASE + OPENGPU_PARAM_TESS_JOINT_GEOMETRY_FRAME_WORDS,
        };
        assert(opengpu_compute_get_param_ioctl(&drm, &end, &file) == -EINVAL);
        gpu.hw.joint_geometry.available = false;
        gpu.hw.native_sources.available = false;
        gpu.hw.native_descriptor_preflight = false;
        gpu.hw.native_sample_transport = false;
        gpu.hw.native_fragment_sampler_arrays = false;
        gpu.hw.native_layered_transport = false;
    }
    for (unsigned native = 0; native < 2; ++native) {
        gpu.hw.native_compressed_texture_formats = native;
        gpu.hw.native_packed_stencil = native;
        gpu.hw.native_texture_gather = native;
        gpu.hw.joint_geometry.available = true;
        for (unsigned checked = 0; checked < 2; ++checked) {
            gpu.hw.joint_geometry.checked_textures = checked;
            assert(!opengpu_compute_get_param_ioctl(&drm, &p, &file));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_COMPRESSED_TEXTURES) == (native && checked));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_PACKED_STENCIL) == (native && checked));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_TEXTURE_GATHER) == (native && checked));
        }
    }
    gpu.hw.joint_geometry.available = false;
    assert(!opengpu_compute_get_param_ioctl(&drm, &p, &file));
    assert(!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_COMPRESSED_TEXTURES));
    assert(!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_PACKED_STENCIL));
    assert(!(p.value & OPENGPU_DRIVER_FEATURE_NATIVE_TEXTURE_GATHER));
    for (unsigned clip=0; clip<2; ++clip) {
        gpu.hw.clip_depth=clip;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value & OPENGPU_DRIVER_FEATURE_CLIP_DEPTH)==clip);
    }
    gpu.hw.clip_depth=false;
    for (unsigned nearest=0; nearest<2; ++nearest) {
        gpu.hw.sampler_nearest=nearest;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value & OPENGPU_DRIVER_FEATURE_SAMPLER_NEAREST)==nearest);
    }
    gpu.hw.sampler_nearest=false;
    for (unsigned center=0; center<2; ++center) {
        gpu.hw.pixel_center=center;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value & OPENGPU_DRIVER_FEATURE_PIXEL_CENTER)==center);
    }
    gpu.hw.pixel_center=false;
    for (unsigned axis=0; axis<2; ++axis) {
        gpu.hw.sampler_axis_wrap=axis;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value & OPENGPU_DRIVER_FEATURE_SAMPLER_AXIS_WRAP)==axis);
    }
    gpu.hw.sampler_axis_wrap=false;
    for (unsigned biased=0; biased<2; ++biased) {
        gpu.hw.sampler_biased_clamp=biased;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value & OPENGPU_DRIVER_FEATURE_BIASED_CLAMP)==biased);
    }
    gpu.hw.sampler_biased_clamp=false;
    for (unsigned mirror=0; mirror<2; ++mirror) {
        gpu.hw.sampler_mirrored_repeat=mirror;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value & OPENGPU_DRIVER_FEATURE_MIRRORED_REPEAT)==mirror);
    }
    gpu.hw.sampler_mirrored_repeat=false;
    for (unsigned viewport=0; viewport<2; ++viewport) {
        gpu.hw.viewport=viewport;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value & OPENGPU_DRIVER_FEATURE_VIEWPORT)==viewport);
    }
    gpu.hw.viewport=false;
    for (unsigned range=0; range<2; ++range) {
        gpu.hw.depth_range=range;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value & OPENGPU_DRIVER_FEATURE_DEPTH_RANGE)==range);
    }
    gpu.hw.depth_range=false;
    for (unsigned constant=0; constant<2; ++constant) {
        gpu.hw.constant_blend=constant;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value & OPENGPU_DRIVER_FEATURE_CONSTANT_BLEND)==constant);
    }
    gpu.hw.constant_blend=false;
    for(unsigned storage=0;storage<2;storage++)for(unsigned texture=0;texture<2;texture++)
        for(unsigned unified=0;unified<2;unified++)for(unsigned image=0;image<2;image++)
        for(unsigned atomic=0;atomic<2;atomic++) for(unsigned storage_atomic=0;storage_atomic<2;storage_atomic++)
        for(unsigned float_exchange=0;float_exchange<2;float_exchange++) {
            gpu.hw.compute_storage_transport=storage;gpu.hw.compute_texture_transport=texture;
            gpu.hw.compute_image_transport=image;
            gpu.hw.compute_resource_flags=(atomic?OPENGPU_COMPUTE_RESOURCE_IMAGE_ATOMICS:0) |
                (storage_atomic?OPENGPU_COMPUTE_RESOURCE_STORAGE_ATOMICS:0) |
                (float_exchange?OPENGPU_COMPUTE_RESOURCE_IMAGE_FLOAT_EXCHANGE:0);
            gpu.hw.capabilities=unified?GPU_CAP_UNIFIED_COMMANDS:0;
            p.value=~0u;assert(opengpu_compute_get_param_ioctl(&drm,&p,&file)==0);
            bool expected=storage && texture && unified;
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_RESOURCES)==expected);
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGES)==(image && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_VIEW_RANGE_ALIAS)==(image && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_STORAGE_BINDING_ALIAS)==(storage && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_STORAGE_BYTE_VIEWS)==(storage && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_ATOMICS)==(image && unified && atomic));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_FLOAT_EXCHANGE)==(image && unified && atomic && float_exchange));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_STORAGE_ATOMICS)==(storage && unified && storage_atomic));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_FENCE)==(image && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_BARRIER)==(image && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_VIEW_ALIAS)==(image && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_TEXTURED_IMAGES)==(image && texture && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_TEXTURE_ALIAS)==(image && texture && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_TEXTURE_RANGE_ALIAS)==(image && texture && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_TEXTURE_STORAGE_RANGE_ALIAS)==(storage && texture && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_STORAGE)==(image && storage && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_STORAGE_ALIAS)==(image && storage && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_STORAGE_RANGE_ALIAS)==(image && storage && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_STORAGE_TEXTURE)==(image && storage && texture && unified));
            assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_TEXTURE_STORAGE_ALIAS)==expected);
        }
    for (unsigned counter=0; counter<2; ++counter)
        for (unsigned unified=0; unified<2; ++unified)
            for (unsigned protected_vm=0; protected_vm<2; ++protected_vm) {
                gpu.hw.compute_counter_transport=counter;
                gpu.hw.capabilities=(unified?GPU_CAP_UNIFIED_COMMANDS:0) |
                    (protected_vm?GPU_CAP_PROTECTED_VM_STATE:0);
                assert(opengpu_compute_get_param_ioctl(&drm,&p,&file)==0);
                assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_ATOMIC_COUNTERS) ==
                       (counter && unified && protected_vm));
                assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_COUNTER_SOURCE) ==
                       (counter && unified && protected_vm));
            }
    for (unsigned uniform=0; uniform<2; ++uniform)
        for (unsigned unified=0; unified<2; ++unified)
            for (unsigned protected_vm=0; protected_vm<2; ++protected_vm) {
                gpu.hw.compute_uniform_transport=uniform;
                gpu.hw.capabilities=(unified?GPU_CAP_UNIFIED_COMMANDS:0) |
                    (protected_vm?GPU_CAP_PROTECTED_VM_STATE:0);
                assert(opengpu_compute_get_param_ioctl(&drm,&p,&file)==0);
                assert(!!(p.value & OPENGPU_DRIVER_FEATURE_COMPUTE_UNIFORMS) ==
                       (uniform && unified && protected_vm));
            }
    for(unsigned indirect=0;indirect<2;indirect++)for(unsigned counter=0;counter<2;counter++)
        for(unsigned unified=0;unified<2;unified++)for(unsigned protected_vm=0;protected_vm<2;protected_vm++) {
            gpu.hw.compute_indirect_transport=indirect;gpu.hw.compute_counter_transport=counter;
            gpu.hw.capabilities=(unified?GPU_CAP_UNIFIED_COMMANDS:0)|(protected_vm?GPU_CAP_PROTECTED_VM_STATE:0);
            assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
            assert(!!(p.value&OPENGPU_DRIVER_FEATURE_COMPUTE_INDIRECT_RESOURCES)==
                (indirect&&counter&&unified&&protected_vm));
            assert(!!(p.value&OPENGPU_DRIVER_FEATURE_COMPUTE_INDIRECT_RESOURCES_V2)==
                (indirect&&unified&&protected_vm));
        }
    /* Version bits alone, original service bits alone and missing transport
     * or VM ownership are all insufficient. Preserve the unrelated flags. */
    for(unsigned mask=0;mask<256;mask++) {
        bool texture=mask&1, image=mask&2, unified=mask&4, vm=mask&8;
        bool tex_commands=mask&16, img_commands=mask&32;
        bool tex_version=mask&64, img_version=mask&128;
        gpu.hw.compute_texture_transport=texture;gpu.hw.compute_image_transport=image;
        gpu.hw.capabilities=(unified?GPU_CAP_UNIFIED_COMMANDS:0)|(vm?GPU_CAP_PROTECTED_VM_STATE:0);
        gpu.hw.compute_resource_flags=(tex_commands?OPENGPU_COMPUTE_RESOURCE_TEXTURE_COMMANDS:0)|
            (img_commands?OPENGPU_COMPUTE_RESOURCE_IMAGE_COMMANDS:0)|
            (tex_version?OPENGPU_COMPUTE_RESOURCE_BUFFER_TEXTURE_V1:0)|
            (img_version?OPENGPU_COMPUTE_RESOURCE_BUFFER_IMAGE_SIZE_V1:0);
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value&OPENGPU_DRIVER_FEATURE_COMPUTE_BUFFER_TEXTURE)==
            (texture&&unified&&vm&&tex_commands&&tex_version));
        assert(!!(p.value&OPENGPU_DRIVER_FEATURE_COMPUTE_BUFFER_IMAGES)==
            (image&&unified&&vm&&img_commands&&img_version));
        assert(!!(p.value&OPENGPU_DRIVER_FEATURE_COMPUTE_TEXTURE)==(texture&&unified));
        assert(!!(p.value&OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGES)==(image&&unified));
    }
    for (unsigned mask=0; mask<16; ++mask) {
        bool storage=mask&1, image=mask&2, unified=mask&4, vm=mask&8;
        gpu.hw.compute_storage_transport=storage;
        gpu.hw.compute_image_transport=image;
        gpu.hw.capabilities=(unified?GPU_CAP_UNIFIED_COMMANDS:0)|(vm?GPU_CAP_PROTECTED_VM_STATE:0);
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value&OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_BACKINGS)==
            (storage&&image&&unified&&vm));
        assert(!!(p.value&OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_STORAGE)==
            (storage&&image&&unified));
    }
    /* A plain scalar-AMO bit never opts into per-invocation instructions.
     * New source lowering needs the versioned owner and checked shared tuple;
     * unrelated transport state must not turn either path on accidentally. */
    for (unsigned mask=0; mask<16; ++mask) {
        bool owner=mask&1, unified=mask&2, discovered=mask&4, scalar=mask&8;
        gpu.hw.capabilities=unified?GPU_CAP_UNIFIED_COMMANDS:0;
        gpu.hw.compute_shared_limits=(struct opengpu_compute_shared_limits){
            0x10000000,16384,16,discovered};
        gpu.hw.compute_resource_flags=(owner?OPENGPU_COMPUTE_RESOURCE_SHARED_VECTOR_ATOMICS_V1:0)|
            (scalar?OPENGPU_COMPUTE_RESOURCE_WORD_ATOMICS:0);
        p.param=OPENGPU_PARAM_DRIVER_FEATURES;p.value=~0ull;
        assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
        assert(!!(p.value&OPENGPU_DRIVER_FEATURE_COMPUTE_SHARED_ATOMICS)==
            (owner&&unified&&discovered));
        assert(!!(p.value&OPENGPU_DRIVER_FEATURE_COMPUTE_WORD_ATOMICS)==scalar);
    }
    gpu.hw.compute_local_limits=(struct opengpu_compute_local_limits){128,128,true};
    gpu.hw.capabilities=GPU_CAP_UNIFIED_COMMANDS;
    p.param=OPENGPU_PARAM_COMPUTE_LOCAL_ITEMS;
    assert(opengpu_compute_get_param_ioctl(&drm,&p,&file)==0 && p.value==128);
    p.param=OPENGPU_PARAM_COMPUTE_LOCAL_AXIS;
    assert(opengpu_compute_get_param_ioctl(&drm,&p,&file)==0 && p.value==128);
    gpu.hw.compute_local_limits=(struct opengpu_compute_local_limits){8,8,true};
    assert(opengpu_compute_get_param_ioctl(&drm,&p,&file)==0 && p.value==8);
    gpu.hw.compute_local_limits.discovered=false;
    assert(opengpu_compute_get_param_ioctl(&drm,&p,&file)==0 && p.value==0);
    gpu.hw.compute_local_limits.discovered=true;
    gpu.hw.capabilities=0;
    assert(opengpu_compute_get_param_ioctl(&drm,&p,&file)==0 && p.value==0);
    p.param=OPENGPU_PARAM_COMPUTE_LOCAL_ITEMS;
    assert(opengpu_compute_get_param_ioctl(&drm,&p,&file)==0 && p.value==0);
    /* Discovery, rather than any graphics lane/warp configuration, supplies
     * the entire shared range. Unavailable tuples are uniformly zero. */
    for (unsigned unified=0; unified<2; ++unified)
        for (unsigned discovered=0; discovered<2; ++discovered) {
            const u32 params[] = {OPENGPU_PARAM_COMPUTE_SHARED_BASE,
                OPENGPU_PARAM_COMPUTE_SHARED_BYTES, OPENGPU_PARAM_COMPUTE_SHARED_LANES};
            const u32 values[] = {0x10000000, 16384, 16};
            gpu.hw.capabilities=unified ? GPU_CAP_UNIFIED_COMMANDS : 0;
            gpu.hw.compute_shared_limits=(struct opengpu_compute_shared_limits){
                values[0], values[1], values[2], discovered};
            for (unsigned i=0; i<3; ++i) {
                p.param=params[i]; p.value=~0ull;
                assert(!opengpu_compute_get_param_ioctl(&drm,&p,&file));
                assert(p.value==(unified && discovered ? values[i] : 0));
            }
        }
    p.pad=1;assert(opengpu_compute_get_param_ioctl(&drm,&p,&file)==-EINVAL);
    p.pad=0;p.param=0xffffffffu;assert(opengpu_compute_get_param_ioctl(&drm,&p,&file)==-EINVAL);
    return 0;
}
