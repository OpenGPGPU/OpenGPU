/* Internal ABI10: actual validator/RX owner/MMU, literal test programs.
 * This tests memory/permission boundaries, not shader values or discovery. */
static void geometry_pixel_mask_original_program(struct opengpu_device *gpu,
    struct opengpu_render_context *context,const char *path)
{
    /* Raw code only: no compiler artifact reader or reflected permission.
     * This fixed offline test profile is not a discovered hardware profile. */
    FILE *file=fopen(path,"rb");assert(file);
    assert(!fseek(file,0,SEEK_END));long length=ftell(file);
    assert(length>0 && length<=2048 && !(length%4));assert(!fseek(file,0,SEEK_SET));
    unsigned char code[2048];assert(fread(code,1,(size_t)length,file)==(size_t)length);
    assert(fgetc(file)==EOF && !fclose(file));
    struct drm_opengpu_native_program_view view={.handle=71,.offset=64,.bytes=(u32)length};
    struct opengpu_native_program_profile profile={.stage=1,.version=10,.capacity=128,
        .varyings=16,.colors=4,.staging_bytes=47104,.scalar_fpu=true,
        .owned_uniforms=true,.geometry_inputs=true,.geometry_pixel_mask=true};
    memcpy(original_code+64,code,(size_t)length);accepted(gpu,context,view,profile);
    memcpy(original_code+64,code,(size_t)length);
    for(unsigned kind=0;kind<6;kind++){
        struct opengpu_native_program_profile bad=profile;
        switch(kind){
        case 0:bad.geometry_pixel_mask=false;break;
        case 1:bad.geometry_inputs=false;break;
        case 2:bad.primitive_inputs=true;break;
        case 3:bad.owned_uniforms=false;break;
        case 4:bad.staging_bytes--;break;
        case 5:bad.version=5;break;
        }
        struct opengpu_private_snapshot *owner=opengpu_private_snapshot_create(gpu,context);assert(!IS_ERR(owner));
        reject(owner,view,bad,-EINVAL);assert(!opengpu_private_snapshot_retire(owner));
    }
    /* The original suffix is copied without rewriting its bytes or entry. */
    if(length+4<=2048){
        memmove(original_code+68,code,(size_t)length);literal_word(64,0xffffffffu);
        view.bytes=(u32)length+4;view.entry_offset=4;
        accepted(gpu,context,view,profile);
    }
    printf("original GS pixel-mask FS: %ld words, ABI10/128/16vary/4MRT, actual private RX/MMU PASS (CPU only)\n",length/4);
}

static void geometry_pixel_mask_program_tests(struct opengpu_device *gpu,
    struct opengpu_render_context *context)
{
    const u32 cease[]={OPENGPU_SHADER_CEASE};
    struct opengpu_native_program_profile p={.stage=1,.version=10,.capacity=128,
        .varyings=16,.colors=4,.staging_bytes=92u*512,
        .scalar_fpu=true,.owned_uniforms=true,.geometry_inputs=true,
        .geometry_pixel_mask=true};
    for(unsigned geometry=0;geometry<2;geometry++)
    for(unsigned mask=0;mask<2;mask++)
    for(unsigned sample=0;sample<2;sample++)
    for(unsigned ordinary=0;ordinary<2;ordinary++) {
        bool valid=opengpu_native_shader_validate_words_geometry_pixel_mask(cease,1,
            92u*512,128,1,10,0,16,4,true,true,geometry,sample,ordinary,mask);
        assert(valid==(geometry&&mask&&!ordinary));
    }
    assert(!opengpu_native_shader_validate_words(cease,1,92u*512,128,1,10,0,16,4,true,true,true));
    assert(!opengpu_native_shader_validate_words_sample_inputs(cease,1,92u*512,128,1,10,0,16,4,true,true,true,true));
    assert(!opengpu_native_shader_validate_words_primitive_inputs(cease,1,92u*512,128,1,10,0,16,4,true,true,true,true,true));
    /* The full physical prefix is kept. Every input, including original GS
     * PrimitiveID/layer, and the first tail slice must stay read-only. */
    for(unsigned slice=0;slice<=92;slice++){
        struct drm_opengpu_native_program_view view={.handle=71,.offset=64,
            .bytes=primitive_store_program(slice)};
        p.staging_bytes=96u*512;
        if(slice>=74&&slice<92)accepted(gpu,context,view,p);
        else {
            struct opengpu_private_snapshot *owner=opengpu_private_snapshot_create(gpu,context);assert(!IS_ERR(owner));
            struct opengpu_native_program_snapshot output={0x55aa,0xaa55},saved=output;
            void *before=owner->segments;
            int ret=opengpu_native_program_snapshot_append(owner,&view,&p,copy_original_code,original_code,&output);
            assert(ret==-EINVAL && "GS pixel-mask input/tail slice admitted for writing");
            assert(!memcmp(&output,&saved,sizeof(output))&&owner->segments==before);
            assert(!opengpu_private_snapshot_retire(owner));
        }
    }
    p.staging_bytes=92u*512;
    for(unsigned field=0;field<9;field++){
        struct opengpu_native_program_profile bad=p;
        switch(field){
        case 0:bad.geometry_pixel_mask=false;break;
        case 1:bad.geometry_inputs=false;break;
        case 2:bad.primitive_inputs=true;break;
        case 3:bad.version=5;break;
        case 4:bad.version=7;bad.sample_inputs=true;break;
        case 5:bad.stage=0;break;
        case 6:bad.capacity=256;break;
        case 7:bad.varyings=17;break;
        case 8:bad.colors=5;break;
        }
        literal_word(64,OPENGPU_SHADER_CEASE);
        struct drm_opengpu_native_program_view view={.handle=71,.offset=64,.bytes=4};
        struct opengpu_private_snapshot *owner=opengpu_private_snapshot_create(gpu,context);assert(!IS_ERR(owner));
        unsigned before=code_copies;reject(owner,view,bad,-EINVAL);assert(code_copies==before);
        assert(!opengpu_private_snapshot_retire(owner));
    }
    literal_word(64,0xffffffffu);literal_word(68,OPENGPU_SHADER_CEASE);
    struct drm_opengpu_native_program_view view={.handle=71,.offset=64,.bytes=8,.entry_offset=4};
    accepted(gpu,context,view,p);
    p.staging_bytes--;
    struct opengpu_private_snapshot *owner=opengpu_private_snapshot_create(gpu,context);assert(!IS_ERR(owner));
    literal_word(64,OPENGPU_SHADER_CEASE);view.bytes=4;view.entry_offset=0;
    reject(owner,view,p,-EINVAL);assert(!opengpu_private_snapshot_retire(owner));
    puts("GS pixel mask ABI10: independent permissions, input/tail readonly, RX/MMU and retirement PASS (CPU only)");
}
