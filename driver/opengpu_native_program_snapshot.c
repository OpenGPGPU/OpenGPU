// SPDX-License-Identifier: GPL-2.0
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include "opengpu_native_program_snapshot.h"
#include "opengpu_private_snapshot.h"
#include "opengpu_shader_validator.h"

int opengpu_native_program_snapshot_append(struct opengpu_private_snapshot *owner,
    const struct drm_opengpu_native_program_view *view,
    const struct opengpu_native_program_profile *profile,
    int (*copy_source)(void *,const struct drm_opengpu_compute_uniform_view *,void *),
    void *copy_context,struct opengpu_native_program_snapshot *output)
{
    struct opengpu_native_program_snapshot result;
    struct drm_opengpu_native_program_view captured_view;
    struct opengpu_native_program_profile captured_profile;
    struct drm_opengpu_compute_uniform_view source;
    u32 *words;
    u8 *bytes;
    int ret;
    if(!owner || !view || !profile || !copy_source || !output)return -EINVAL;
    captured_view=*view;view=&captured_view;
    captured_profile=*profile;profile=&captured_profile;
    bool checked_textures = profile->texture_units[0] || profile->texture_units[1] || profile->texture_units[2];
    const struct opengpu_shader_fragment_buffers buffers={
        .readable=profile->fragment_readable, .writable=profile->fragment_writable,
        .counter=profile->fragment_counter,
        .image_readable=profile->fragment_image_readable, .image_writable=profile->fragment_image_writable,
        .image_atomics=profile->fragment_image_atomics, .image_float_exchange=profile->fragment_float_exchange,
        .buffer_images=profile->fragment_buffer_images, .image_dimensions=profile->fragment_image_dimensions
    };
    bool has_buffers=buffers.readable || buffers.writable || buffers.counter ||
        buffers.image_readable || buffers.image_writable;
    if(!view->handle || view->pad ||
        (has_buffers && profile->stage!=1) ||
        !view->bytes || view->bytes>4u*OPENGPU_SHADER_MAX_INSTRUCTIONS ||
        ((view->offset|view->bytes|view->entry_offset)&3u) ||
        view->entry_offset>=view->bytes || view->offset>~(u64)0-view->bytes ||
        !profile->capacity || profile->capacity>255 || profile->stage>1 ||
        (checked_textures && profile->stage == 1 && !profile->geometry_inputs && !profile->direct_texture_root) ||
        (profile->direct_texture_root && (profile->geometry_inputs ||
            !profile->texture_units[0] || profile->texture_units[1] || profile->texture_units[2])) ||
        (profile->fragment_sampler_arrays && (!profile->direct_texture_root || profile->stage != 1)) ||
        profile->attributes>16 || profile->varyings>16 || profile->colors>4 ||
        !profile->staging_bytes || profile->staging_bytes>0xffffffffu ||
        (!profile->stage && ((profile->version!=1 && profile->version!=2) || profile->colors)) ||
        (profile->geometry_inputs && profile->stage!=1) ||
        (profile->sample_inputs && profile->stage!=1) ||
        (profile->fragment_interpolation && (profile->stage!=1 || !profile->sample_inputs)) ||
        (profile->geometry_pixel_mask && (profile->stage!=1 || profile->version!=10u ||
            !profile->geometry_inputs || profile->primitive_inputs)) ||
        (profile->primitive_inputs && (profile->stage!=1 || profile->version<8u || profile->version>9u)) ||
        (profile->stage && (!profile->version ||
            (profile->version>9u && !(profile->version==10u && profile->geometry_pixel_mask)) || profile->attributes ||
            ((profile->version==5u || profile->version==7u || profile->version==10u) && !profile->geometry_inputs) ||
            ((profile->version==6u || profile->version==7u || profile->version==9u) && !profile->sample_inputs) ||
            ((profile->version==8u || profile->version==9u) && (!profile->primitive_inputs || profile->geometry_inputs)))))return -EINVAL;
    /* Keep original instruction bytes distinct from host-endian analysis.
     * Neither a nonzero entry nor a big-endian CPU may rewrite the RX copy. */
    bytes=kvzalloc(view->bytes*2u,GFP_KERNEL);if(!bytes)return -ENOMEM;
    words=(u32 *)(bytes+view->bytes);
    source=(struct drm_opengpu_compute_uniform_view){.offset=view->offset,.handle=view->handle,.bytes=view->bytes};
    ret=copy_source(copy_context,&source,bytes);
    if(ret)goto done;
    for(u32 i=0;i<view->bytes/4;++i){
        words[i]=(u32)bytes[4*i]|(u32)bytes[4*i+1]<<8|(u32)bytes[4*i+2]<<16|(u32)bytes[4*i+3]<<24;
        if(profile->direct_texture_root && !profile->fragment_sampler_arrays && i>=view->entry_offset/4){
            const u32 opcode=words[i]&127u;
            /* Direct vertex and older fragment owners accept static GXR1 slots. */
            if((opcode==0x0bu && (words[i]>>25)==OPENGPU_SIX_STAGE_TEXTURE_ARRAY_SELECT_FUNCTION) ||
               (opcode==0x2bu && (words[i]>>26)==OPENGPU_SIX_STAGE_TEXTURE_ARRAY_SELECT_FUNCTION)){
                ret=-EINVAL;goto done;
            }
        }
    }
    if(!opengpu_native_shader_validate_words_resources_checked(words+view->entry_offset/4,
        (view->bytes-view->entry_offset)/4,profile->staging_bytes,profile->capacity,
        profile->stage,profile->version,profile->attributes,profile->varyings,profile->colors,
        profile->scalar_fpu,profile->owned_uniforms,profile->geometry_inputs,
        profile->sample_inputs,profile->primitive_inputs,profile->geometry_pixel_mask,
        checked_textures ? profile->texture_units : NULL,profile->fragment_interpolation,
        has_buffers ? &buffers : NULL)) {ret=-EINVAL;goto done;}
    ret=opengpu_private_snapshot_append_code(owner,bytes,view->bytes,&result.segment);
    if(!ret){result.entry_offset=view->entry_offset;*output=result;}
done:
    kvfree(bytes);return ret;
}
