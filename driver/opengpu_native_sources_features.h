/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_SOURCES_FEATURES_H
#define OPENGPU_NATIVE_SOURCES_FEATURES_H
#ifndef __KERNEL__
#include <stdbool.h>
#endif
#include "gpu_abi.h"
#include "opengpu_compute_resource_abi.h"
#include "opengpu_native_binned_abi.h"
#include "opengpu_native_binned_host_abi.h"
#include "opengpu_native_preflight_features.h"
#include "opengpu_uniform_abi.h"

/* Compare the native transport profile independently of optional
 * compute and image capabilities. Keep unsupported combinations visible to the exact
 * profile checks. Discovery and GET_PARAM retain the original GCR1 word. */
static inline u32 opengpu_native_profile_flags(u32 flags)
{
    const u32 buffers = OPENGPU_COMPUTE_RESOURCE_STORAGE_COMMANDS |
        OPENGPU_COMPUTE_RESOURCE_ATOMIC_COUNTER_COMMANDS | OPENGPU_COMPUTE_RESOURCE_UNIFORM_COMMANDS;
    if ((flags & buffers) == buffers)
        flags &= ~OPENGPU_COMPUTE_RESOURCE_BUFFER_BOUNDS_V1;
    if (flags & OPENGPU_COMPUTE_RESOURCE_TEXTURE_COMMANDS)
        flags &= ~OPENGPU_COMPUTE_RESOURCE_TEXEL_FETCH_BOUNDS_V1;
    if (flags & OPENGPU_COMPUTE_RESOURCE_IMAGE_COMMANDS)
        flags &= ~OPENGPU_COMPUTE_RESOURCE_IMAGE_DIMENSIONS_V1;
    return flags;
}

struct opengpu_native_source_limits {
    struct opengpu_native_binned_host_caps frame;
    u32 geometry_words[8]; /* Zero for the legacy VS/FS-only source profile. */
    u32 sample_words[8]; /* Validated sample record, zero if absent. */
    u32 capacity, engines, lanes, warps;
    bool available, uniform_bounds, fragment_buffers, vertex_bounds, texel_fetch_bounds;
};

/* Read each GUC1 word once. Only bit 7 of the complete feature word is
 * optional. Keep all capacities, ISA encodings and required bits exact. */
static inline bool opengpu_native_uniform_limits(void *context,u32 (*read_reg)(void *,u32),
    struct opengpu_native_source_limits *value)
{
    const u32 uniform[]={0x47554301,16,1,0x7f,3,12,24,16384,1024,1024,256,64,
        0x0e00000b,0x1c00002b,0x1e00002b,31};
    u32 i;
    bool bounded=false;
    for(i=0;i<OPENGPU_UNIFORM_CAPABILITY_WORDS;++i) {
        u32 actual=read_reg(context,OPENGPU_UNIFORM_CAPABILITIES+4*i);
        if(i==OPENGPU_UNIFORM_CAPABILITY_FEATURES_WORD) {
            bounded=!!(actual&OPENGPU_UNIFORM_CAP_GRAPHICS_BLOCK_BOUNDS);
            actual&=~OPENGPU_UNIFORM_CAP_GRAPHICS_BLOCK_BOUNDS;
        }
        if(actual!=uniform[i])return false;
    }
    value->uniform_bounds=bounded;
    return true;
}

static inline bool opengpu_native_fragment_buffers_supported(
    const struct opengpu_native_source_limits *limits, bool preflight, bool mmu)
{
    return limits && limits->available && preflight && limits->fragment_buffers && mmu;
}

static inline bool opengpu_graphics_texel_fetch_bounds_supported(
    const struct opengpu_native_source_limits *limits, bool preflight, bool mmu)
{
    return limits && limits->available && preflight && limits->texel_fetch_bounds && mmu;
}

static inline bool opengpu_vertex_attribute_bounds_supported(
    const struct opengpu_native_source_limits *limits, bool preflight, bool mmu)
{
    return limits && limits->available && preflight && limits->vertex_bounds && mmu;
}

static inline bool opengpu_graphics_uniform_bounds_supported(
    const struct opengpu_native_source_limits *limits,bool preflight,bool mmu)
{
    return mmu && preflight && limits->available && limits->uniform_bounds;
}

#define OPENGPU_NATIVE_FIELD(c, name) (((c)->words[OPENGPU_NATIVE_BINNED_HOST_##name##_WORD] & \
    OPENGPU_NATIVE_BINNED_HOST_##name##_MASK) >> OPENGPU_NATIVE_BINNED_HOST_##name##_SHIFT)
static inline bool opengpu_native_source_frame_valid_profile(const struct opengpu_native_binned_host_caps *c,
    bool layered)
{
    const u32 storage=OPENGPU_NATIVE_FIELD(c,STORAGE_BYTES),samples=OPENGPU_NATIVE_FIELD(c,SAMPLES);
    const u32 engines=OPENGPU_NATIVE_FIELD(c,ENGINES),owners=OPENGPU_NATIVE_FIELD(c,PAYLOAD_OWNERS);
    const u32 log2=OPENGPU_NATIVE_FIELD(c,PAYLOAD_CAPACITY_LOG2),lines=OPENGPU_NATIVE_FIELD(c,PAYLOAD_SLOT_LINES);
    if ((layered ? c->words[0]!=0x474e4305u :
         (c->words[0]!=OPENGPU_NATIVE_BINNED_HOST_MAGIC && c->words[0]!=OPENGPU_NATIVE_BINNED_HOST_WIDE_MAGIC)) ||
        c->words[1]!=8 || c->words[2]!=(layered?0x474e4a02u:OPENGPU_NATIVE_BINNED_JOB_MAGIC) ||
        OPENGPU_NATIVE_FIELD(c,JOB_BYTES)!=512 || OPENGPU_NATIVE_FIELD(c,FRAME_BYTES)!=2048 ||
        OPENGPU_NATIVE_FIELD(c,DRAW_BYTES)!=2048 ||
        !OPENGPU_NATIVE_FIELD(c,ATTRIBUTES) || OPENGPU_NATIVE_FIELD(c,ATTRIBUTES)>16 ||
        !OPENGPU_NATIVE_FIELD(c,BINDINGS) || OPENGPU_NATIVE_FIELD(c,BINDINGS)>16 ||
        !OPENGPU_NATIVE_FIELD(c,VARYINGS) || OPENGPU_NATIVE_FIELD(c,VARYINGS)>16 ||
        !OPENGPU_NATIVE_FIELD(c,COLORS) || OPENGPU_NATIVE_FIELD(c,COLORS)>4 ||
        !OPENGPU_NATIVE_FIELD(c,COMPLETION_INFO) ||
        !OPENGPU_NATIVE_FIELD(c,FRAME_WIDTH) || !OPENGPU_NATIVE_FIELD(c,FRAME_HEIGHT) ||
        !OPENGPU_NATIVE_FIELD(c,CUS) || !OPENGPU_NATIVE_FIELD(c,NATIVE_ID_BITS) ||
        !engines || engines>4 || (!OPENGPU_NATIVE_FIELD(c,TILE8) && !OPENGPU_NATIVE_FIELD(c,TILE16)) ||
        storage<1024 || storage>65536 || (storage&(storage-1)) ||
        (samples!=1 && samples!=2 && samples!=4))return false;
    if(OPENGPU_NATIVE_FIELD(c,LOCAL_PAYLOAD)){
        if(owners<engines+1 || log2<6 || log2>30 || !lines ||
            (unsigned long long)lines*64>(1ull<<log2))return false;
    }else if(owners || log2 || lines)return false;
    return true;
}
static inline bool opengpu_native_source_frame_valid(const struct opengpu_native_binned_host_caps *c)
{ return opengpu_native_source_frame_valid_profile(c,false); }

/* Bit17 guarantees these optional records together, not a Linux ioctl or API
 * capability. GNP alone and compute uniform transport do not guarantee GUC/GSL.
 * No optional register is read without bit17. Malformed combinations fail
 * closed and leave the caller's cached limits unchanged. */
static inline bool opengpu_read_native_source_limits(u32 id,u32 flags,u32 caps,
    unsigned long long mmio_bytes,void *context,u32 (*read_reg)(void *,u32),
    struct opengpu_native_source_limits *limits)
{
    const u32 required=GPU_CAP_UNIFIED_COMMANDS|GPU_CAP_PROTECTED_VM_STATE;
    const u32 execution[]={0x47534c01,8,31,32,1048576,0x04051918,0x320,0x138};
    struct opengpu_native_source_limits value={0};
    unsigned long long capacity;
    u32 i,lanes,warps;
    bool preflight=false;
    if(!limits)return false;
    if(!(flags&OPENGPU_COMPUTE_RESOURCE_NATIVE_PROTECTED_SOURCES_V1)){
        *limits=value;return true;
    }
    if((id&0xffffu)<GPU_ABI_COMPUTE_RESOURCE_VERSION || !read_reg ||
        (caps&required)!=required || (flags&~0x3ffffu) ||
        !(flags&OPENGPU_COMPUTE_RESOURCE_NATIVE_DESCRIPTOR_PREFLIGHT_V1) ||
        (flags&7u)!=7u || mmio_bytes<0x500 ||
        !opengpu_read_native_preflight_features(id,flags,caps,mmio_bytes,context,read_reg,&preflight,
            &value.fragment_buffers, &value.vertex_bounds, &value.texel_fetch_bounds) ||
        !preflight || read_reg(context,GPU_REG_BIN_CAPABILITY_PTR)!=GPU_REG_BIN_CAPABILITIES)return false;
    for(i=0;i<8;++i)value.frame.words[i]=read_reg(context,GPU_REG_BIN_CAPABILITIES+4*i);
    if(!opengpu_native_source_frame_valid(&value.frame))return false;
    lanes=read_reg(context,OPENGPU_COMPUTE_RESOURCE_REG_LANES);
    warps=read_reg(context,OPENGPU_COMPUTE_RESOURCE_REG_WARPS);
    capacity=(unsigned long long)lanes*warps;
    if(!lanes || !warps || capacity>0xffffffffull ||
        capacity!=read_reg(context,OPENGPU_COMPUTE_RESOURCE_REG_LOCAL_ITEMS) ||
        read_reg(context,OPENGPU_COMPUTE_RESOURCE_REG_LOCAL_AXIS)!=(capacity<65535u?(u32)capacity:65535u) ||
        read_reg(context,OPENGPU_COMPUTE_RESOURCE_REG_COMPUTE_UNITS)!=OPENGPU_NATIVE_FIELD(&value.frame,CUS))return false;
    if(!opengpu_native_uniform_limits(context,read_reg,&value))return false;
    for(i=0;i<8;++i)if(read_reg(context,0x300+4*i)!=execution[i])return false;
    if(!read_reg(context,0x320))return false;
    value.lanes=lanes;value.warps=warps;
    value.capacity=(u32)capacity;value.engines=OPENGPU_NATIVE_FIELD(&value.frame,ENGINES);value.available=true;
    *limits=value;return true;
}
/* The separate advertised shader record must describe the same physical CU.
 * Matching only the product would miss exchanged lane/warp dimensions. */
static inline bool opengpu_native_source_shader_config_valid(
    const struct opengpu_native_source_limits *limits,u32 capabilities,u32 shader)
{
    if(!limits)return false;
    if(!limits->available)return true;
    return (capabilities&GPU_CAP_SHADER_CONFIG_INFO) &&
        ((shader>>GPU_SHADER_CONFIG_LANES_SHIFT)&GPU_SHADER_CONFIG_FIELD_MASK)==limits->lanes &&
        ((shader>>GPU_SHADER_CONFIG_WARPS_SHIFT)&GPU_SHADER_CONFIG_FIELD_MASK)==limits->warps &&
        ((shader>>GPU_SHADER_CONFIG_BANKS_SHIFT)&GPU_SHADER_CONFIG_FIELD_MASK)!=0 &&
        ((shader>>GPU_SHADER_CONFIG_CUS_SHIFT)&GPU_SHADER_CONFIG_FIELD_MASK)==OPENGPU_NATIVE_FIELD(&limits->frame,CUS);
}
#undef OPENGPU_NATIVE_FIELD
#endif
