/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_SAMPLE_TRANSPORT_FEATURES_H
#define OPENGPU_NATIVE_SAMPLE_TRANSPORT_FEATURES_H
#include "opengpu_native_geometry_transport_features.h"
#include "opengpu_native_sample_transport_abi.h"

#define OPENGPU_NATIVE_SAMPLE_RESOURCE_FLAGS 0x1fffffu
#define OPENGPU_NATIVE_SAMPLE_JOINT_GEOMETRY_FLAGS \
    ((OPENGPU_NATIVE_SAMPLE_RESOURCE_FLAGS & \
      ~(OPENGPU_COMPUTE_RESOURCE_TESSELLATION_COMMANDS | OPENGPU_COMPUTE_RESOURCE_TESSELLATION_FEEDBACK)) | \
     OPENGPU_COMPUTE_RESOURCE_IMAGE_FLOAT_EXCHANGE | OPENGPU_COMPUTE_RESOURCE_JOINT_TESSELLATION_GEOMETRY_V1 | \
     OPENGPU_COMPUTE_RESOURCE_CHECKED_TEXTURE_NAMESPACE_V1)

#define OPENGPU_NATIVE_SAMPLE_DISCOVERY_WORDS 112u
#define OPENGPU_NATIVE_SAMPLE_AUXILIARY_WORDS 5u

static inline u32 opengpu_native_sample_discovery_register(u32 index)
{
    static const u32 banks[] = {
        0x360, 0x380, GPU_REG_BIN_CAPABILITIES, 0x340, 0x240, 0x260, 0x280,
        0x3a0, 0x3c0, 0x4c0, 0x4e0, 0x300, 0x500, 0x520,
    };
    static const u32 auxiliary[] = {
        GPU_REG_ID, GPU_REG_CAPABILITIES, GPU_REG_BIN_CAPABILITY_PTR, 0x320, GPU_REG_SHADER_CONFIG,
    };
    if (index < OPENGPU_NATIVE_SAMPLE_DISCOVERY_WORDS)
        return banks[index / 8] + 4 * (index % 8);
    return auxiliary[index - OPENGPU_NATIVE_SAMPLE_DISCOVERY_WORDS];
}

/* Sample discovery composes GGS1 with the exact record for the sample stage.
 * Every error leaves all three caller outputs unchanged.
 */
static inline bool opengpu_read_native_sample_transport_limits(u32 id,u32 flags,u32 caps,
    unsigned long long mmio_bytes,void *context,u32 (*read_reg)(void *,u32),
    struct opengpu_native_source_limits *limits,bool *layered,bool *sample)
{
    u32 expected[]={OPENGPU_NATIVE_SAMPLE_TRANSPORT_MAGIC,OPENGPU_NATIVE_SAMPLE_TRANSPORT_WORDS,
        OPENGPU_NATIVE_SAMPLE_TRANSPORT_VERSION,OPENGPU_NATIVE_SAMPLE_TRANSPORT_FEATURES,
        OPENGPU_NATIVE_SAMPLE_TRANSPORT_INPUT_VERSIONS,OPENGPU_NATIVE_SAMPLE_TRANSPORT_LIMITS,
        OPENGPU_NATIVE_SAMPLE_TRANSPORT_OUTPUT_CONTROL_MASK,OPENGPU_NATIVE_SAMPLE_TRANSPORT_SAMPLE_MODES};
    const u32 frame[]={0x474e4305,8,0x474e4a02,0x08000200,0xc2100800,0x08000800,0xe4908000,0x8813db02};
    const u32 required=GPU_CAP_UNIFIED_COMMANDS|GPU_CAP_PROTECTED_VM_STATE|
        GPU_CAP_COMPUTE_SCALAR_FPU|GPU_CAP_SHADER_CONFIG_INFO|GPU_CAP_NATIVE_PIXEL_FORMATS;
    struct opengpu_native_source_limits value={0};
    bool geometry=false;
    u32 words[8],i,shader;
    const u32 float_flags=OPENGPU_NATIVE_SAMPLE_RESOURCE_FLAGS|OPENGPU_COMPUTE_RESOURCE_IMAGE_FLOAT_EXCHANGE;
    const u32 profile=opengpu_native_profile_flags(flags);
    const bool joint_geometry=profile==OPENGPU_NATIVE_SAMPLE_JOINT_GEOMETRY_FLAGS;
    if(!limits || !layered || !sample)return false;
    if(!(flags&OPENGPU_NATIVE_SAMPLE_TRANSPORT_PRESENCE)){
        if(!opengpu_read_native_geometry_transport_limits(id,flags,caps,mmio_bytes,context,read_reg,
                &value,&geometry))return false;
        *limits=value;*layered=geometry;*sample=false;return true;
    }
    if((id&0xffffu)<GPU_ABI_COMPUTE_RESOURCE_VERSION ||
        (profile!=OPENGPU_NATIVE_SAMPLE_RESOURCE_FLAGS && profile!=float_flags && !joint_geometry) ||
        (caps&required)!=required ||
        ((caps&GPU_CAP_FRAGMENT_BATCH_MASK)>>GPU_CAP_FRAGMENT_BATCH_SHIFT)!=128 ||
        !read_reg || mmio_bytes<0x540)return false;
    words[0]=read_reg(context,OPENGPU_NATIVE_SAMPLE_TRANSPORT_CAPABILITIES);
    if(joint_geometry && words[0]!=OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_MAGIC &&
       words[0]!=OPENGPU_NATIVE_SAMPLE_TRANSPORT_ORDERED_DITHER_MAGIC)return false;
    if(words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_ORDERED_DITHER_MAGIC){
        expected[2]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_ORDERED_DITHER_VERSION;
        expected[3]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_ORDERED_DITHER_FEATURES;
        expected[4]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_INPUT_VERSIONS;
    }else if(words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_MAGIC){
        expected[2]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_VERSION;
        expected[3]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_FEATURES;
        expected[4]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_INPUT_VERSIONS;
    }else if(words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_MAGIC){
        expected[2]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_VERSION;
        expected[3]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_FEATURES;
        expected[4]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_INPUT_VERSIONS;
    }else if(words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_RASTER_MASK_MAGIC){
        expected[2]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_RASTER_MASK_VERSION;
        expected[3]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_RASTER_MASK_FEATURES;
    }else if(words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_MAGIC){
        expected[2]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_VERSION;
        expected[3]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_FEATURES;
    }else if(words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_COVERAGE_MAGIC){
        expected[2]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_COVERAGE_VERSION;
        expected[3]=OPENGPU_NATIVE_SAMPLE_TRANSPORT_COVERAGE_FEATURES;
    }else if(words[0]!=expected[0])return false;
    for(i=1;i<8;++i){
        words[i]=read_reg(context,OPENGPU_NATIVE_SAMPLE_TRANSPORT_CAPABILITIES+4*i);
        if(words[i]!=expected[i])return false;
    }
    if(!opengpu_native_geometry_transport_limits_impl(id,flags,caps,flags,
            mmio_bytes,context,read_reg,&value,&geometry) || !geometry ||
        value.lanes!=16 || value.warps!=8 || value.capacity!=128 || value.engines!=4)return false;
    for(i=0;i<8;++i)if(value.frame.words[i]!=frame[i])return false;
    shader=read_reg(context,GPU_REG_SHADER_CONFIG);
    if((shader&255u)!=16 || ((shader>>8)&255u)!=8 || (shader>>24)!=2 ||
        ((shader>>16)&255u)<2 || (((shader>>16)&255u)&1))return false;
    for(i=0;i<8;++i)value.sample_words[i]=words[i];
    *limits=value;*layered=true;*sample=true;return true;
}

/* The capability words come from the successful kernel probe above. */
static inline bool opengpu_native_sample_ordered_dither(const struct opengpu_native_source_limits *limits)
{
    return limits->sample_words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_ORDERED_DITHER_MAGIC;
}

static inline bool opengpu_native_sample_center_coverage(const struct opengpu_native_source_limits *limits)
{
    return limits->sample_words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_MAGIC ||
           opengpu_native_sample_ordered_dither(limits);
}

static inline bool opengpu_native_sample_pixel_mask(const struct opengpu_native_source_limits *limits)
{
    return limits->sample_words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_PIXEL_MASK_MAGIC ||
           opengpu_native_sample_center_coverage(limits);
}

static inline bool opengpu_native_sample_raster_mask(const struct opengpu_native_source_limits *limits)
{
    return limits->sample_words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_RASTER_MASK_MAGIC ||
           opengpu_native_sample_pixel_mask(limits);
}

static inline bool opengpu_native_sample_alpha_to_coverage(const struct opengpu_native_source_limits *limits)
{
    return limits->sample_words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_COVERAGE_MAGIC ||
           limits->sample_words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_MAGIC ||
           opengpu_native_sample_raster_mask(limits);
}

static inline bool opengpu_native_sample_fragment_interpolation(const struct opengpu_native_source_limits *limits)
{
    return limits->sample_words[0]==OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_MAGIC ||
           opengpu_native_sample_raster_mask(limits);
}

/* GFI1 describes this additive draw feature without changing the GSS/GJP profiles. */
static inline bool opengpu_read_native_screen_linear(const struct opengpu_native_source_limits *limits,
    unsigned long long mmio_bytes, void *context, u32 (*read_reg)(void *, u32))
{
    const u32 base=OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITIES;
    return opengpu_native_sample_fragment_interpolation(limits) && read_reg &&
        mmio_bytes>=base+4u*OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITY_WORDS &&
        read_reg(context,base)==OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITY_MAGIC &&
        read_reg(context,base+4u)==OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITY_WORDS &&
        (read_reg(context,base+4u*OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITY_FEATURES_WORD) &
         OPENGPU_NATIVE_BINNED_FRAGMENT_CAP_SCREEN_LINEAR);
}

/* Bit 4 marks an explicit mask, including zero covered samples. A zero word
 * leaves coverage unchanged. GSS6 separately admits center coverage for a
 * multisample attachment. */
static inline bool opengpu_native_raster_mask_legal(u32 word, u32 mode, bool available, bool center_available)
{
    return !word || (available && mode <= 2 &&
        (((word & ~31u) == 0 && (word & 16u) && (word & 15u) < (1u << (1u << mode))) ||
         (center_available && mode && word == OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_WORD)));
}

/* Shader compiler/native assembler SoA interface. Array indices, not bytes:
 * offsets are multiplied by capacity*4. ABI6/7 use all covered sample planes,
 * including 1x center. Explicit interpolation uses a separate checked program
 * version in the protected fragment state.
 */
struct opengpu_native_sample_shader_layout {
    u32 version,capacity,input_arrays,depth_array,control_array,color_array;
    u32 sample_id_array,sample_position_x_array,sample_position_y_array;
    u32 sample_mask_in_array,prefix_bytes;
};
static inline bool opengpu_native_sample_shader_layout(u32 version,u32 varyings,u32 colors,u32 capacity,
    struct opengpu_native_sample_shader_layout *out)
{
    struct opengpu_native_sample_shader_layout value={0};
    unsigned long long bytes;
    if(!out || (version!=6 && version!=7) || varyings>16 || colors>4 ||
        !capacity || capacity>128)return false;
    value.version=version;value.capacity=capacity;value.sample_mask_in_array=5;
    value.sample_id_array=8+4*varyings+(version==7?2:0);
    value.sample_position_x_array=value.sample_id_array+1;
    value.sample_position_y_array=value.sample_id_array+2;
    value.input_arrays=value.sample_id_array+3;
    value.color_array=value.input_arrays;value.depth_array=value.input_arrays+4*colors;
    value.control_array=value.depth_array+1;
    bytes=(unsigned long long)(value.input_arrays+2+4*colors)*capacity*4;
    if(bytes>0xffffffffull)return false;
    value.prefix_bytes=(u32)bytes;*out=value;return true;
}
static inline bool opengpu_native_sample_control_word(u32 color_mask,bool depth_written,bool enabled,
    bool mask_written,u32 sample_mask,u32 *out)
{
    if(!out || color_mask>15 || sample_mask>15)return false;
    *out=(enabled?1u:0u)|(depth_written?2u:0u)|(color_mask<<2)|
        (mask_written?64u:0u)|(sample_mask<<7);return true;
}
#endif
