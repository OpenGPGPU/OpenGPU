/* Independent literal discovery/layout oracle. This is not a GPU execution. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../opengpu_native_sample_transport_features.h"
static u32 registers[0x540/4],reads,sample_reads;
static u32 read_word(void *context,u32 address)
{
    assert(context==registers && !(address&3) && address<sizeof(registers));
    ++reads;if(address>=0x520)++sample_reads;return registers[address/4];
}
static void valid(void)
{
    const u32 gnc[]={0x474e4305,8,0x474e4a02,0x08000200,0xc2100800,0x08000800,0xe4908000,0x8813db02};
    const u32 gnp[]={0x474e5001,8,512,2048,2048,512,15,0};
    const u32 guc[]={0x47554301,16,1,127,3,12,24,16384,1024,1024,256,64,0x0e00000b,0x1c00002b,0x1e00002b,31};
    const u32 gsl[]={0x47534c01,8,31,32,1048576,0x04051918,0x320,0x138};
    const u32 ggs[]={0x47475301,8,31,0x474e4a02,0x474e4603,0x474e5902,0xff840206,0x04001000};
    const u32 gss[]={0x47535301,8,1,31,192,0x4d041004,0x7ff,7};
    memset(registers,0,sizeof(registers));reads=sample_reads=0;
    registers[0x68/4]=0x160;registers[0x158/4]=0x02200810;
    memcpy(registers+0x160/4,gnc,sizeof(gnc));memcpy(registers+0x4e0/4,gnp,sizeof(gnp));
    memcpy(registers+0x3a0/4,guc,sizeof(guc));memcpy(registers+0x300/4,gsl,sizeof(gsl));
    memcpy(registers+0x500/4,ggs,sizeof(ggs));memcpy(registers+0x520/4,gss,sizeof(gss));
    registers[0x320/4]=1048576;registers[0x36c/4]=2;registers[0x370/4]=16;
    registers[0x374/4]=8;registers[0x378/4]=registers[0x37c/4]=128;
}
static bool probe(u32 id,u32 flags,u32 caps,unsigned long long bytes,
    struct opengpu_native_source_limits *out,bool *layered,bool *sample)
{return opengpu_read_native_sample_transport_limits(id,flags,caps,bytes,registers,read_word,out,layered,sample);}
int main(void)
{
    const u32 caps=GPU_CAP_UNIFIED_COMMANDS|GPU_CAP_PROTECTED_VM_STATE|
        GPU_CAP_COMPUTE_SCALAR_FPU|GPU_CAP_SHADER_CONFIG_INFO|GPU_CAP_NATIVE_PIXEL_FORMATS|
        (128u<<GPU_CAP_FRAGMENT_BATCH_SHIFT);
    struct opengpu_native_source_limits out,before;bool layered=false,sample=false;
    for(u32 features=0;features<256;features++){
        valid();registers[0x4f8/4]=features;memset(&out,0x5a,sizeof(out));before=out;
        bool ok=probe(2,0x1fffff,caps,0x540,&out,&layered,&sample);
        assert(ok==((features & ~0x70u)==15));
        if(ok)assert(out.available && layered && sample && out.fragment_buffers==!!(features&16) &&
            out.vertex_bounds==!!(features&32) && out.texel_fetch_bounds==!!(features&64));
        else assert(!memcmp(&before,&out,sizeof(out)));
    }
    for(u32 mask=0;mask<512;mask++){
        valid();registers[0x3ac/4]=mask;memset(&out,0x5a,sizeof(out));before=out;
        bool ok=probe(2,0x1fffff,caps,0x540,&out,&layered,&sample);
        assert(ok==(mask==127 || mask==255));
        if(ok)assert(out.available && layered && sample && out.uniform_bounds==(mask==255));
        else assert(!memcmp(&before,&out,sizeof(out)));
    }
    valid();assert(probe(2,0x1fffff,caps,0x540,&out,&layered,&sample));
    assert(layered && sample && out.available && out.capacity==128 && out.engines==4 && sample_reads==8);
    assert(!opengpu_native_sample_alpha_to_coverage(&out));
    for(unsigned i=0;i<8;++i)assert(out.sample_words[i]==registers[0x520/4+i]);
    valid();assert(probe(2,0x3fffff,caps,0x540,&out,&layered,&sample));
    assert(layered && sample && out.available && out.capacity==128 && out.engines==4 && sample_reads==8);
    for(unsigned i=0;i<8;++i)assert(out.sample_words[i]==registers[0x520/4+i]);
    for(unsigned word=0;word<8;++word)for(unsigned bit=0;bit<32;++bit){
        valid();registers[0x520/4+word]^=1u<<bit;memset(&out,0x5a,sizeof(out));before=out;
        layered=false;sample=true;
        assert(!probe(2,0x1fffff,caps,0x540,&out,&layered,&sample));
        assert(!memcmp(&before,&out,sizeof(out)) && !layered && sample);
    }
    const u32 coverage[]={0x47535302,8,2,63,192,0x4d041004,0x7ff,7};
    valid();memcpy(registers+0x520/4,coverage,sizeof(coverage));
    assert(probe(2,0x1fffff,caps,0x540,&out,&layered,&sample) && layered && sample && sample_reads==8);
    assert(opengpu_native_sample_alpha_to_coverage(&out));
    assert(!opengpu_native_sample_fragment_interpolation(&out));
    assert(!memcmp(out.sample_words,coverage,sizeof(coverage)));
    for(unsigned word=0;word<8;++word)for(unsigned bit=0;bit<32;++bit){
        valid();memcpy(registers+0x520/4,coverage,sizeof(coverage));registers[0x520/4+word]^=1u<<bit;
        memset(&out,0x5a,sizeof(out));before=out;layered=false;sample=true;
        assert(!probe(2,0x1fffff,caps,0x540,&out,&layered,&sample));
        assert(!memcmp(&before,&out,sizeof(out)) && !layered && sample);
    }
    const u32 interpolation[]={0x47535303,8,3,127,192,0x4d041004,0x7ff,7};
    valid();memcpy(registers+0x520/4,interpolation,sizeof(interpolation));
    assert(probe(2,0x1fffff,caps,0x540,&out,&layered,&sample) && layered && sample && sample_reads==8);
    assert(opengpu_native_sample_alpha_to_coverage(&out) && opengpu_native_sample_fragment_interpolation(&out));
    assert(!opengpu_native_sample_raster_mask(&out));
    assert(!memcmp(out.sample_words,interpolation,sizeof(interpolation)));
    const u32 fragment[]={0x47464901,4,0x1e,0x70f};
    memcpy(registers+0x1c0/4,fragment,sizeof(fragment));
    assert(!opengpu_read_native_screen_linear(&out,0x540,registers,read_word));
    registers[0x1cc/4]|=16u;
    assert(!opengpu_read_native_screen_linear(&out,0x1cf,registers,read_word));
    assert(opengpu_read_native_screen_linear(&out,0x540,registers,read_word));
    registers[0x1c0/4]^=1u;
    assert(!opengpu_read_native_screen_linear(&out,0x540,registers,read_word));
    for(unsigned word=0;word<8;++word)for(unsigned bit=0;bit<32;++bit){
        valid();memcpy(registers+0x520/4,interpolation,sizeof(interpolation));registers[0x520/4+word]^=1u<<bit;
        memset(&out,0x5a,sizeof(out));before=out;layered=false;sample=true;
        assert(!probe(2,0x1fffff,caps,0x540,&out,&layered,&sample));
        assert(!memcmp(&before,&out,sizeof(out)) && !layered && sample);
    }
    const u32 raster_mask[]={0x47535304,8,4,255,192,0x4d041004,0x7ff,7};
    valid();memcpy(registers+0x520/4,raster_mask,sizeof(raster_mask));
    assert(probe(2,0x1fffff,caps,0x540,&out,&layered,&sample) && layered && sample && sample_reads==8);
    assert(opengpu_native_sample_alpha_to_coverage(&out) && opengpu_native_sample_fragment_interpolation(&out) &&
        opengpu_native_sample_raster_mask(&out));
    assert(!opengpu_native_sample_pixel_mask(&out));
    assert(!memcmp(out.sample_words,raster_mask,sizeof(raster_mask)));
    for(unsigned word=0;word<8;++word)for(unsigned bit=0;bit<32;++bit){
        valid();memcpy(registers+0x520/4,raster_mask,sizeof(raster_mask));registers[0x520/4+word]^=1u<<bit;
        memset(&out,0x5a,sizeof(out));before=out;layered=false;sample=true;
        assert(!probe(2,0x1fffff,caps,0x540,&out,&layered,&sample));
        assert(!memcmp(&before,&out,sizeof(out)) && !layered && sample);
    }
    const u32 pixel_mask[]={0x47535305,8,5,511,448,0x4d041004,0x7ff,7};
    valid();memcpy(registers+0x520/4,pixel_mask,sizeof(pixel_mask));
    assert(probe(2,0x1fffff,caps,0x540,&out,&layered,&sample) && layered && sample && sample_reads==8);
    assert(opengpu_native_sample_alpha_to_coverage(&out) && opengpu_native_sample_fragment_interpolation(&out) &&
        opengpu_native_sample_raster_mask(&out) && opengpu_native_sample_pixel_mask(&out));
    assert(!opengpu_native_sample_center_coverage(&out));
    assert(!memcmp(out.sample_words,pixel_mask,sizeof(pixel_mask)));
    for(unsigned word=0;word<8;++word)for(unsigned bit=0;bit<32;++bit){
        valid();memcpy(registers+0x520/4,pixel_mask,sizeof(pixel_mask));registers[0x520/4+word]^=1u<<bit;
        memset(&out,0x5a,sizeof(out));before=out;layered=false;sample=true;
        assert(!probe(2,0x1fffff,caps,0x540,&out,&layered,&sample));
        assert(!memcmp(&before,&out,sizeof(out)) && !layered && sample);
    }
    const u32 center_coverage[]={0x47535306,8,6,1023,448,0x4d041004,0x7ff,7};
    valid();memcpy(registers+0x520/4,center_coverage,sizeof(center_coverage));
    assert(probe(2,0x1fffff,caps,0x540,&out,&layered,&sample) && layered && sample && sample_reads==8);
    assert(opengpu_native_sample_alpha_to_coverage(&out) && opengpu_native_sample_fragment_interpolation(&out) &&
        opengpu_native_sample_raster_mask(&out) && opengpu_native_sample_pixel_mask(&out) &&
        opengpu_native_sample_center_coverage(&out));
    assert(!memcmp(out.sample_words,center_coverage,sizeof(center_coverage)));
    assert(!opengpu_native_sample_ordered_dither(&out));
    const u32 dither[]={0x47535307,8,7,2047,448,0x4d041004,0x7ff,7};
    for(unsigned bounds=0;bounds<8;++bounds)for(unsigned joint=0;joint<2;++joint){
        const u32 flags=(joint?0x1bfe7ffu:0x1fffffu) | (bounds<<25);
        valid();memcpy(registers+0x520/4,dither,sizeof(dither));
        assert(probe(2,flags,caps,0x540,&out,&layered,&sample) && layered && sample && sample_reads==8);
        assert(!memcmp(out.sample_words,dither,sizeof(dither)) && opengpu_native_sample_ordered_dither(&out) &&
               opengpu_native_sample_center_coverage(&out) && opengpu_native_sample_alpha_to_coverage(&out));
        for(unsigned word=0;word<8;++word)for(unsigned bit=0;bit<32;++bit){
            valid();memcpy(registers+0x520/4,dither,sizeof(dither));registers[0x520/4+word]^=1u<<bit;
            memset(&out,0x5a,sizeof(out));before=out;layered=false;sample=true;
            assert(!probe(2,flags,caps,0x540,&out,&layered,&sample));
            assert(!memcmp(&before,&out,sizeof(out)) && !layered && sample);
        }
    }
    valid();memcpy(registers+0x520/4,center_coverage,sizeof(center_coverage));
    assert(probe(2,0x1bfe7ffu,caps,0x540,&out,&layered,&sample) && layered && sample && sample_reads==8);
    assert(opengpu_native_sample_center_coverage(&out));
    valid();assert(!probe(2,0x1bfe7ffu,caps,0x540,&out,&layered,&sample));
    for(unsigned word=0;word<8;++word)for(unsigned bit=0;bit<32;++bit){
        valid();memcpy(registers+0x520/4,center_coverage,sizeof(center_coverage));registers[0x520/4+word]^=1u<<bit;
        memset(&out,0x5a,sizeof(out));before=out;layered=false;sample=true;
        assert(!probe(2,0x1fffff,caps,0x540,&out,&layered,&sample));
        assert(!memcmp(&before,&out,sizeof(out)) && !layered && sample);
    }
    const unsigned active_masks[]={1,3,15,0};
    for(unsigned mode=0;mode<4;++mode)for(unsigned word=0;word<64;++word){
        const bool legal=!word || (mode<3 && word>=16 && word<32 && !((word-16)&~active_masks[mode]));
        assert(opengpu_native_raster_mask_legal(word,mode,true,false)==legal);
        assert(opengpu_native_raster_mask_legal(word,mode,false,false)==!word);
        assert(opengpu_native_raster_mask_legal(word,mode,true,true)==
            (legal || (word==1 && (mode==1 || mode==2))));
    }
    for(unsigned size=0;size<0x540;++size){
        valid();memset(&out,0x5a,sizeof(out));before=out;layered=true;sample=false;
        assert(!probe(2,0x1fffff,caps,size,&out,&layered,&sample) && !reads);
        assert(!memcmp(&before,&out,sizeof(out)) && layered && !sample);
    }
    for(unsigned test=0;test<32;++test){
        valid();memset(&out,0x5a,sizeof(out));before=out;layered=false;sample=true;
        const u32 flags=0x1fffff^(1u<<test);
        if(test==20 || test==21)continue; /* absence and the exact R32F successor are separate contracts */
        if(test==25 || test==26 || test==27){
            assert(probe(2,flags,caps,0x540,&out,&layered,&sample) && sample && layered);
            assert(!out.texel_fetch_bounds && !out.vertex_bounds && !out.uniform_bounds);
            continue;
        }
        assert(!probe(2,flags,caps,0x540,&out,&layered,&sample) && !reads);
        assert(!memcmp(&before,&out,sizeof(out)) && !layered && sample);
    }
    for(unsigned test=0;test<32;++test)if(test!=21){
        valid();memset(&out,0x5a,sizeof(out));before=out;layered=false;sample=true;
        if(test==25 || test==26 || test==27){
            assert(probe(2,0x3fffff^(1u<<test),caps,0x540,&out,&layered,&sample) && sample && layered);
            continue;
        }
        assert(!probe(2,0x3fffff^(1u<<test),caps,0x540,&out,&layered,&sample));
        assert(!memcmp(&before,&out,sizeof(out)) && !layered && sample);
    }
    for(unsigned bit=0;bit<32;++bit){
        valid();memcpy(registers+0x520/4,dither,sizeof(dither));
        const u32 flags=0xfbfe7ffu^(1u<<bit);
        if(bit==20 || bit==25 || bit==26 || bit==27)continue;
        memset(&out,0x5a,sizeof(out));before=out;layered=false;sample=true;
        assert(!probe(2,flags,caps,0x540,&out,&layered,&sample) && !reads);
        assert(!memcmp(&before,&out,sizeof(out)) && !layered && sample);
    }
    for(unsigned bit=4;bit<=8;++bit){
        const u32 flags=0xfbfe7ffu^(1u<<bit);
        assert(opengpu_native_profile_flags(flags)&(1u<<(bit==4?27:bit==7?26:25)));
    }
    for(unsigned bit=0;bit<32;++bit)if(caps&(1u<<bit)){
        valid();assert(!probe(2,0x1fffff,caps^(1u<<bit),0x540,&out,&layered,&sample) && !reads);
    }
    for(u32 batch=0;batch<256;++batch)if(batch!=128){
        valid();memset(&out,0x5a,sizeof(out));before=out;layered=false;sample=true;
        const u32 incoherent=(caps&~GPU_CAP_FRAGMENT_BATCH_MASK)|(batch<<GPU_CAP_FRAGMENT_BATCH_SHIFT);
        assert(!probe(2,0x1fffff,incoherent,0x540,&out,&layered,&sample) && !reads);
        assert(!memcmp(&before,&out,sizeof(out)) && !layered && sample);
    }
    for(u32 address=0x500;address<0x520;address+=4){
        valid();registers[address/4]^=1;assert(!probe(2,0x1fffff,caps,0x540,&out,&layered,&sample));
    }
    for(unsigned test=0;test<8;++test){
        valid();
        switch(test){
        case 0:registers[0x36c/4]=1;break;case 1:registers[0x370/4]=8;break;
        case 2:registers[0x374/4]=4;break;case 3:registers[0x17c/4]=0x8813d902;break;
        case 4:registers[0x158/4]=0;break;case 5:registers[0x158/4]^=1u<<16;break;
        case 6:registers[0x320/4]=0;break;default:registers[0x170/4]^=1u<<16;
        }
        assert(!probe(2,0x1fffff,caps,0x540,&out,&layered,&sample));
    }
    valid();assert(!probe(1,0x1fffff,caps,0x540,&out,&layered,&sample) && !reads);
    valid();assert(!probe(2,0x1fffff,caps,0x540,0,&layered,&sample) && !reads);
    assert(!probe(2,0x1fffff,caps,0x540,&out,0,&sample) && !reads);
    assert(!probe(2,0x1fffff,caps,0x540,&out,&layered,0) && !reads);
    /* No presence means no optional read and a zero sample cache. The old
     * GGS entry still rejects the new flag; it cannot authorize ABI6/7. */
    valid();memset(registers+0x520/4,0,32);sample=true;
    assert(probe(2,0xfffff,caps,0x520,&out,&layered,&sample) && layered && !sample && !sample_reads);
    assert(!opengpu_native_sample_alpha_to_coverage(&out));
    for(unsigned i=0;i<8;++i)assert(!out.sample_words[i]);
    valid();assert(!opengpu_read_native_geometry_transport_limits(2,0x1fffff,caps,0x540,
        registers,read_word,&out,&layered) && !reads);
    /* Literal SoA offsets independently match the actual FS layout: colors
     * first, then depth/control; sample input always follows point/GS inputs. */
    for(u32 version=0;version<10;++version)for(u32 varying=0;varying<18;++varying)
        for(u32 colors=0;colors<6;++colors)for(u32 capacity=0;capacity<130;++capacity){
            struct opengpu_native_sample_shader_layout layout,previous;
            memset(&layout,0x6b,sizeof(layout));previous=layout;
            const bool legal=(version==6 || version==7) && varying<=16 && colors<=4 && capacity>=1 && capacity<=128;
            assert(opengpu_native_sample_shader_layout(version,varying,colors,capacity,&layout)==legal);
            if(!legal){assert(!memcmp(&layout,&previous,sizeof(layout)));continue;}
            const u32 first=8+4*varying+(version==7?2:0),inputs=first+3;
            assert(layout.sample_mask_in_array==5 && layout.sample_id_array==first &&
                layout.sample_position_x_array==first+1 && layout.sample_position_y_array==first+2);
            assert(layout.color_array==inputs && layout.depth_array==inputs+4*colors &&
                layout.control_array==inputs+4*colors+1 && layout.input_arrays==inputs &&
                layout.prefix_bytes==(inputs+4*colors+2)*capacity*4);
        }
    struct opengpu_native_sample_shader_layout full;
    assert(opengpu_native_sample_shader_layout(7,16,4,128,&full) && full.input_arrays==77 && full.prefix_bytes==48640);
    for(u32 color=0;color<16;++color)for(u32 mask=0;mask<16;++mask)for(u32 flags=0;flags<8;++flags){
        u32 control=0;assert(opengpu_native_sample_control_word(color,flags&1,flags&2,flags&4,mask,&control));
        assert(control==((flags&1?2u:0)|(flags&2?1u:0)|(color<<2)|(flags&4?64u:0)|(mask<<7)));
    }
    u32 unchanged=0xabcdef01;
    assert(!opengpu_native_sample_control_word(16,false,false,false,0,&unchanged) && unchanged==0xabcdef01);
    assert(!opengpu_native_sample_control_word(0,false,false,false,16,&unchanged) && unchanged==0xabcdef01);
    puts("GSS1-GSS7: exact discovery, safe optional reads, atomic errors, frozen GGS1 and sample SoA/control contract PASS");
}
