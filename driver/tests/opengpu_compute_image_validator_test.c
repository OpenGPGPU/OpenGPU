// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include "../opengpu_shader_validator.h"
#include "../opengpu_image_size_instruction.h"
#include "opengpu_compute_counter_resources_program.h"

static uint32_t image(unsigned fn, unsigned sub, unsigned rd, unsigned a, unsigned b)
{
    return fn << 26 | 1u << 25 | b << 20 | a << 15 | sub << 12 | rd << 7 | 0x2bu;
}
static uint32_t vecimm(unsigned rd, unsigned value)
{ return 23u<<26 | 1u<<25 | value<<15 | 3u<<12 | rd<<7 | 0x57u; }
static bool valid(const uint32_t *p, unsigned n)
{
    return opengpu_compute_shader_validate_words_images(p, n, 64, 4, false, true);
}
/* Prior Linux dispatch selection, kept as a differential oracle while the
 * production caller uses one discovered-resource entry. No modeled execution. */
static bool prior_linux_profile(const uint32_t *p,unsigned n,unsigned bits)
{
    bool t=bits&1,s=bits&2,i=bits&4,ia=bits&8,sa=bits&16;
    bool counter=bits&32,uniform=bits&64,shared=bits&128;
    bool word=bits&256,fpu=bits&512;
    if(shared)return opengpu_compute_shader_validate_words_shared_resources(p,n,64,4,fpu,word,
        t,s,i,ia,sa,counter,uniform,0x10000000u,16384,4);
    if(uniform)return opengpu_compute_shader_validate_words_uniform_resources(p,n,64,4,fpu,word,
        t,s,i,ia,sa,counter);
    if(counter)return opengpu_compute_shader_validate_words_counter_resources(p,n,64,4,fpu,word,
        t,s,i,ia,sa);
    if(s&&sa)return opengpu_compute_shader_validate_words_all_resources(p,n,64,4,fpu,word,
        t,true,i,ia,true);
    if(i)return opengpu_compute_shader_validate_words_image_atomics(p,n,64,4,fpu,word,t,s,ia);
    if(s&&t)return opengpu_compute_shader_validate_words_disjoint_resources(p,n,64,4,fpu,word);
    if(s)return opengpu_compute_shader_validate_words_storage_disjoint_atomics(p,n,64,4,fpu,word);
    if(t)return opengpu_compute_shader_validate_words_disjoint_textures(p,n,64,4,fpu,word);
    return opengpu_compute_shader_validate_words_features(p,n,64,4,fpu,word);
}
static bool discovered_linux_profile(const uint32_t *p,unsigned n,unsigned bits,bool buffer)
{
    return opengpu_compute_shader_validate_words_discovered_resources(p,n,64,4,
        bits&512,bits&256,bits&1,bits&2,bits&4,bits&8,bits&16,bits&32,bits&64,
        bits&128?0x10000000u:0,bits&128?16384:0,bits&128?4:0,buffer);
}
static void discovery_profiles(void)
{
    const uint32_t vl=0xc1027057u,end=OPENGPU_SHADER_CEASE;
    const uint32_t corpus[][6]={
        {end},{0x00000013u,end},{0xffffffffu,end},{0x0330000fu,end},
        {vl,image(7,0,2,1,1),end},
        {vl,image(8,0,0,1,1),image(8,1,0,1,1),image(9,0,2,1,1),end},
        {vl,image(14,0,0,1,1),image(15,0,2,1,1),end},
        {vl,image(17,0,2,1,0),end},
        {vl,image(6,0,2,1,1),end},
        {vl,image(27,0,2,1,1),end},
        {end,image(27,0,2,1,1)}, /* trailing nonexecuted bytes stay ignored */
        {vl,0x00000463u,end,image(27,0,2,1,1),end}, /* a peer can pass the first CEASE */
    };
    const unsigned lengths[]={1,2,2,2,3,5,4,3,3,3,2,5};
    for(unsigned mask=0;mask<1024;mask++)for(unsigned c=0;c<sizeof(lengths)/sizeof(lengths[0]);c++) {
        bool old=prior_linux_profile(corpus[c],lengths[c],mask);
        assert(discovered_linux_profile(corpus[c],lengths[c],mask,true)==old);
        bool closed=discovered_linux_profile(corpus[c],lengths[c],mask,false);
        assert(!closed || old); /* capability absence cannot enlarge a profile */
        if(c!=9 && c!=11)assert(closed==old);
        else assert(!closed);
    }
    uint32_t query[]={vl,image(27,0,2,1,1),end};
    assert(discovered_linux_profile(query,3,4,true));
    assert(!discovered_linux_profile(query,3,4,false));
    assert(!discovered_linux_profile(query,3,0,true));
    assert(discovered_linux_profile(corpus[11],lengths[11],4,true));
    assert(!discovered_linux_profile(corpus[11],lengths[11],4,false));
    assert(valid(query,3)); /* existing trusted wrapper still retains its contract */
}
int main(void)
{
    discovery_profiles();
    const uint32_t vl4 = 0xc1027057u;
    {
        unsigned encoded = 0;
        assert(opengpu_buffer_image_size_instruction(&encoded, 2, 1, 1, 1));
        assert(encoded == 0x6e10812bu && encoded == image(27,0,2,1,1));
        const unsigned saved = encoded;
        assert(!opengpu_buffer_image_size_instruction(&encoded,32,1,1,1) && encoded == saved);
        assert(!opengpu_buffer_image_size_instruction(&encoded,2,32,1,1) && encoded == saved);
        assert(!opengpu_buffer_image_size_instruction(&encoded,2,1,32,1) && encoded == saved);
        assert(!opengpu_buffer_image_size_instruction(&encoded,2,1,1,2) && encoded == saved);
        assert(!opengpu_buffer_image_size_instruction(NULL,2,1,1,1));
        uint32_t query[] = {vl4, encoded, OPENGPU_SHADER_CEASE};
        assert(valid(query,3));
        assert(!opengpu_compute_shader_validate_words(query,3,64,4));
        for(unsigned axis=0;axis<8;++axis){
            unsigned word = 0;
            assert(opengpu_image_size_instruction(&word,axis,2,1,1,1)==(axis<4));
            query[1]=image(27,axis,2,1,1);
            assert(word==(axis<4?query[1]:0));
            assert(valid(query,3)==(axis==0));
            for(unsigned modes=0;modes<4;++modes)
                assert(opengpu_compute_shader_validate_words_checked_textures(query,3,64,4,
                    false,false,false,false,true,false,false,false,false,0,0,0,modes,false,NULL)==
                    (axis<4 && !!(modes & (axis?2:1))));
        }
        query[1] = encoded & ~(1u<<25); assert(!valid(query,3));
        query[1] = image(27,0,2,3,1); assert(!valid(query,3));
        query[1] = image(27,0,2,1,3); assert(!valid(query,3));
        query[1] = encoded; query[0] = 0x00000013u; assert(!valid(query,3));
        uint32_t no_credit[] = {vl4, encoded, image(11,1,3,0,0), OPENGPU_SHADER_CEASE};
        assert(!valid(no_credit,4));
        no_credit[2] = image(9,0,3,1,1); assert(!valid(no_credit,4));
        uint32_t partial[] = {vl4, image(8,0,0,1,1), encoded, 0x00000013u, OPENGPU_SHADER_CEASE};
        assert(valid(partial,5));
        partial[3] = image(9,0,3,1,1); assert(!valid(partial,5));
    }
    uint32_t p[] = { vl4, image(8,0,0,1,1), image(8,1,0,1,1),
        image(9,0,2,1,1), image(11,1,3,0,0), image(8,2,0,2,3),
        image(8,3,0,2,3), image(10,0,0,1,1), OPENGPU_SHADER_CEASE };
    assert(valid(p, 9));
    assert(!opengpu_compute_shader_validate_words(p, 9, 64, 4));
    assert(!opengpu_compute_shader_validate_words_storage(p, 9, 64, 4, false));
    p[1] = image(8,0,1,1,1); assert(!valid(p, 9));
    p[1] = image(8,4,0,1,1); assert(!valid(p, 9));
    p[1] = image(8,0,0,3,1); assert(!valid(p, 9));
    p[1] = image(8,0,0,1,1);
    p[2] = vl4; assert(!valid(p, 9));
    p[2] = image(8,1,0,1,1);
    p[3] = image(9,1,2,1,1); assert(!valid(p, 9));
    p[3] = image(9,0,2,1,1) & ~(1u << 25); assert(!valid(p, 9));
    p[3] = image(9,0,2,1,1);
    p[4] = image(11,0,3,0,0); assert(!valid(p, 9));
    p[4] = image(11,1,3,1,0); assert(!valid(p, 9));
    p[4] = image(11,1,3,0,0);
    p[6] = image(8,0,0,2,3); assert(!valid(p, 9));
    p[6] = image(8,3,0,2,3);
    p[7] = image(10,0,1,1,1); assert(!valid(p, 9));
    p[7] = image(10,0,0,1,1); assert(valid(p, 9));
    {
        uint32_t branch[] = { vl4, image(8,0,0,1,1), 0x00000463u,
            image(8,1,0,1,1), image(9,0,2,1,1), OPENGPU_SHADER_CEASE };
        assert(!valid(branch, 6));
    }
    {
        uint32_t stale[] = { vl4, image(8,0,0,1,1), image(8,1,0,1,1),
            image(9,0,2,1,1), image(8,0,0,1,1), image(11,1,3,0,0), OPENGPU_SHADER_CEASE };
        assert(!valid(stale, 7));
    }
    {
        uint32_t sync[] = { 0x0330000fu, OPENGPU_SHADER_CEASE };
        assert(valid(sync, 2));
        sync[0] ^= 1u << 20;
        assert(!valid(sync, 2));
        sync[0] = 0x0000000bu;
        assert(valid(sync, 2));
        uint32_t divergent[] = { vl4, 0x00000463u, 0x0000000bu,
                                 0x00000013u, OPENGPU_SHADER_CEASE };
        assert(!valid(divergent, 5));
    }
    {
        uint32_t guest[] = {
            0xc100f057u, (23u<<26)|(1u<<25)|(3u<<12)|(2u<<7)|0x57u,
            0x3a800513u, (23u<<26)|(1u<<25)|(10u<<15)|(4u<<12)|(3u<<7)|0x57u,
            image(8,0,0,2,3), image(8,1,0,2,2),
            (23u<<26)|(1u<<25)|(7u<<15)|(3u<<12)|(4u<<7)|0x57u,
            image(8,2,0,4,2), image(8,3,0,2,2),
            image(10,0,0,2,2), 0x0330000fu, image(9,0,5,2,2),
            0x0330000fu, 0x02006027u|(1u<<15)|(5u<<7), OPENGPU_SHADER_CEASE,
        };
        assert(opengpu_compute_shader_validate_words_images(guest,15,64,1,false,true));
    }
    {
        uint32_t barrier[] = {
            0xc100f057u, (23u<<26)|(1u<<25)|(3u<<12)|(2u<<7)|0x57u,
            0x3a800513u, (23u<<26)|(1u<<25)|(10u<<15)|(4u<<12)|(3u<<7)|0x57u,
            image(8,0,0,2,3), image(8,1,0,2,2),
            (23u<<26)|(1u<<25)|(7u<<15)|(3u<<12)|(4u<<7)|0x57u,
            image(8,2,0,4,2), image(8,3,0,2,2), image(10,0,0,1,2),
            0x0000000bu, image(9,0,5,2,2), 0x00241293u, 0x005082b3u,
            0x0202e2a7u, 0x0000000bu, OPENGPU_SHADER_CEASE,
        };
        assert(opengpu_compute_shader_validate_words_images(barrier,17,64,8,false,true));
    }
    {
        uint32_t alias[] = {
            0xc100f057u, (23u<<26)|(1u<<25)|(3u<<12)|(2u<<7)|0x57u,
            0x3a800513u, (23u<<26)|(1u<<25)|(10u<<15)|(4u<<12)|(3u<<7)|0x57u,
            image(8,0,0,2,3), image(8,1,0,2,2),
            (23u<<26)|(1u<<25)|(7u<<15)|(3u<<12)|(4u<<7)|0x57u,
            image(8,2,0,4,2), image(8,3,0,2,2), image(10,0,0,2,2),
            0x0330000fu, (23u<<26)|(1u<<25)|(1u<<15)|(3u<<12)|(6u<<7)|0x57u,
            image(8,0,0,6,3), image(8,1,0,2,2), image(9,0,5,2,2),
            0x0330000fu, 0x02006027u|(1u<<15)|(5u<<7), OPENGPU_SHADER_CEASE,
        };
        assert(opengpu_compute_shader_validate_words_images(alias,18,64,1,false,true));
    }
    {
        uint32_t atomic[] = { vl4, image(8,0,0,1,1), image(8,1,0,1,1),
            image(8,2,0,1,1), image(23,0,2,1,1), OPENGPU_SHADER_CEASE };
        for (unsigned op=0; op<8; ++op) {
            atomic[4]=image(23,op,2,1,1);
            assert(opengpu_compute_shader_validate_words_image_atomics(atomic,6,64,4,false,true,false,false,true));
            assert(opengpu_compute_shader_validate_words_image_atomics(atomic,6,64,4,false,true,true,true,true));
            assert(!opengpu_compute_shader_validate_words_image_atomics(atomic,6,64,4,false,true,false,false,false));
            assert(!valid(atomic,6));
        }
        atomic[4]=image(23,1,2,1,1) & ~(1u<<25);
        assert(!opengpu_compute_shader_validate_words_image_atomics(atomic,6,64,4,false,true,false,false,true));
        atomic[4]=image(23,1,2,3,1);
        assert(!opengpu_compute_shader_validate_words_image_atomics(atomic,6,64,4,false,true,false,false,true));
        atomic[4]=image(23,1,2,1,1); atomic[3]=0x00000013u;
        assert(!opengpu_compute_shader_validate_words_image_atomics(atomic,6,64,4,false,true,false,false,true));
        atomic[3]=image(8,2,0,1,1); atomic[0]=0x00000013u;
        assert(!opengpu_compute_shader_validate_words_image_atomics(atomic,6,64,4,false,true,false,false,true));
    }
    {
        const uint32_t ordered[] = {
            0xc100f057u, (23u<<26)|(1u<<25)|(3u<<12)|(2u<<7)|0x57u,
            0x3a800513u, (23u<<26)|(1u<<25)|(10u<<15)|(4u<<12)|(3u<<7)|0x57u,
            image(8,0,0,2,3), image(8,1,0,2,2),
            (23u<<26)|(1u<<25)|(7u<<15)|(3u<<12)|(4u<<7)|0x57u,
            image(8,2,0,4,2), image(8,3,0,2,2), image(10,0,0,2,2),
            0x0330000fu, image(23,1,5,2,2), 0x0330000fu, image(9,0,6,2,2),
            0x0330000fu, 0x02006027u|(1u<<15)|(5u<<7), 0x00408493u,
            0x02006027u|(9u<<15)|(6u<<7), OPENGPU_SHADER_CEASE,
        };
        assert(opengpu_compute_shader_validate_words_image_atomics(ordered,
            sizeof(ordered)/sizeof(ordered[0]),64,1,false,true,false,false,true));
    }
    {
        const uint32_t alias[] = {
            0xc100f057u, (23u<<26)|(1u<<25)|(3u<<12)|(2u<<7)|0x57u,
            (23u<<26)|(1u<<25)|(7u<<15)|(3u<<12)|(3u<<7)|0x57u,
            (23u<<26)|(1u<<25)|(3u<<12)|(4u<<7)|0x57u,
            (14u<<26)|(1u<<25)|(3u<<15)|0x2bu,
            (16u<<26)|(1u<<25)|(4u<<20)|(2u<<15)|0x2bu, 0x0330000fu,
            0x3a800513u, (23u<<26)|(1u<<25)|(10u<<15)|(4u<<12)|(3u<<7)|0x57u,
            image(8,0,0,2,3), image(8,1,0,2,2), image(9,0,5,2,2),
            0x0330000fu, 0x02006027u|(1u<<15)|(5u<<7),
            (23u<<26)|(1u<<25)|(9u<<15)|(3u<<12)|(7u<<7)|0x57u,
            image(8,2,0,7,2), image(8,3,0,2,2), image(10,0,0,2,2),
            0x0330000fu, (15u<<26)|(1u<<25)|(4u<<20)|(2u<<15)|(6u<<7)|0x2bu,
            0x0330000fu, 0x00408493u, 0x02006027u|(9u<<15)|(6u<<7), OPENGPU_SHADER_CEASE,
        };
        assert(opengpu_compute_shader_validate_words_image_atomics(alias,
            sizeof(alias)/sizeof(alias[0]),64,1,false,true,false,true,false));
    }
    {
        uint32_t alias[64]={0}; unsigned n=0;
        alias[n++]=0x00100313u;
        for (unsigned pair=0;pair<8;++pair) { unsigned reg=pair==0 ? 6 : 0;
            alias[n++]=(3u<<25)|(reg<<20)|(reg<<15)|(pair<<12)|0x0bu; }
        alias[n++]=(5u<<25)|(7u<<7)|0x0bu; alias[n++]=0x0070a023u;
        alias[n++]=0xc100f057u; alias[n++]=(23u<<26)|(1u<<25)|(3u<<12)|(2u<<7)|0x57u;
        alias[n++]=0x3a800513u; alias[n++]=(23u<<26)|(1u<<25)|(10u<<15)|(4u<<12)|(3u<<7)|0x57u;
        alias[n++]=(23u<<26)|(1u<<25)|(7u<<15)|(3u<<12)|(4u<<7)|0x57u;
        alias[n++]=(23u<<26)|(1u<<25)|(1u<<15)|(3u<<12)|(6u<<7)|0x57u;
        alias[n++]=image(8,0,0,2,3); alias[n++]=image(8,1,0,2,2);
        alias[n++]=image(8,2,0,4,2); alias[n++]=image(8,3,0,2,2);
        alias[n++]=image(10,0,0,6,6); alias[n++]=0x0330000fu;
        for (unsigned pair=0;pair<8;++pair) { unsigned reg=pair==0 ? 6 : 0;
            alias[n++]=(3u<<25)|(reg<<20)|(reg<<15)|(pair<<12)|0x0bu; }
        alias[n++]=(5u<<25)|(10u<<7)|0x0bu; alias[n++]=0x00a0a223u; alias[n++]=OPENGPU_SHADER_CEASE;
        assert(opengpu_compute_shader_validate_words_image_atomics(alias,n,64,1,false,true,true,false,false));
    }
    {
        uint32_t range[64]={0}; unsigned n=0;
        range[n++]=0x00100313u;
        for (unsigned pair=0;pair<8;++pair) { unsigned reg=pair==0 ? 6 : 0;
            range[n++]=(3u<<25)|(reg<<20)|(reg<<15)|(pair<<12)|0x0bu; }
        range[n++]=(5u<<25)|(7u<<7)|0x0bu; range[n++]=0x0070a023u;
        range[n++]=0xc100f057u; range[n++]=(23u<<26)|(1u<<25)|(3u<<12)|(2u<<7)|0x57u;
        range[n++]=(23u<<26)|(1u<<25)|(7u<<15)|(3u<<12)|(3u<<7)|0x57u;
        range[n++]=0x000011b7u; range[n++]=0x01418193u;
        range[n++]=(23u<<26)|(1u<<25)|(3u<<15)|(4u<<12)|(4u<<7)|0x57u;
        range[n++]=(14u<<26)|(1u<<25)|(3u<<15)|0x2bu;
        range[n++]=(16u<<26)|(1u<<25)|(4u<<20)|(2u<<15)|0x2bu; range[n++]=0x0330000fu;
        range[n++]=0x3a800513u; range[n++]=(23u<<26)|(1u<<25)|(10u<<15)|(4u<<12)|(3u<<7)|0x57u;
        range[n++]=(23u<<26)|(1u<<25)|(1u<<15)|(3u<<12)|(6u<<7)|0x57u;
        range[n++]=image(8,0,0,2,3); range[n++]=image(8,1,0,2,2);
        range[n++]=image(9,0,5,6,6); range[n++]=0x0330000fu;
        range[n++]=0x00408493u; range[n++]=0x02006027u|(9u<<15)|(5u<<7);
        range[n++]=(23u<<26)|(1u<<25)|(9u<<15)|(3u<<12)|(4u<<7)|0x57u;
        range[n++]=image(8,2,0,4,2); range[n++]=image(8,3,0,2,2);
        range[n++]=image(10,0,0,6,6); range[n++]=0x0330000fu;
        for (unsigned pair=0;pair<8;++pair) { unsigned reg=pair==0 ? 6 : 0;
            range[n++]=(3u<<25)|(reg<<20)|(reg<<15)|(pair<<12)|0x0bu; }
        range[n++]=(5u<<25)|(10u<<7)|0x0bu; range[n++]=0x00a0a423u; range[n++]=OPENGPU_SHADER_CEASE;
        assert(opengpu_compute_shader_validate_words_image_atomics(range,n,64,1,false,true,true,true,false));
    }
    {
        const uint32_t ranges[] = {
            0xc100f057u, (23u<<26)|(1u<<25)|(3u<<12)|(2u<<7)|0x57u,
            (23u<<26)|(1u<<25)|(7u<<15)|(3u<<12)|(3u<<7)|0x57u,
            0x000011b7u, 0x01418193u, (23u<<26)|(1u<<25)|(3u<<15)|(4u<<12)|(4u<<7)|0x57u,
            (14u<<26)|(1u<<25)|(3u<<15)|0x2bu,
            (16u<<26)|(1u<<25)|(4u<<20)|(2u<<15)|0x2bu, 0x0330000fu,
            0x3a800513u, (23u<<26)|(1u<<25)|(10u<<15)|(4u<<12)|(3u<<7)|0x57u,
            (23u<<26)|(1u<<25)|(1u<<15)|(3u<<12)|(6u<<7)|0x57u,
            image(8,0,0,2,3), image(8,1,0,2,2), image(9,0,5,6,6),
            0x0330000fu, 0x02006027u|(1u<<15)|(5u<<7),
            (23u<<26)|(1u<<25)|(9u<<15)|(3u<<12)|(7u<<7)|0x57u,
            image(8,2,0,7,2), image(8,3,0,2,2), image(10,0,0,6,6),
            0x0330000fu, (15u<<26)|(1u<<25)|(4u<<20)|(2u<<15)|(6u<<7)|0x2bu,
            0x0330000fu, 0x00408493u, 0x02006027u|(9u<<15)|(6u<<7), OPENGPU_SHADER_CEASE,
        };
        assert(opengpu_compute_shader_validate_words_image_atomics(ranges,
            sizeof(ranges)/sizeof(ranges[0]),64,1,false,true,false,true,false));
    }
    {
        uint32_t p[64]={0}; unsigned n=0;
        p[n++]=0xc100f057u; p[n++]=vecimm(2,0); p[n++]=vecimm(3,7);
        p[n++]=0x000011b7u; p[n++]=0x01418193u;
        p[n++]=(23u<<26)|(1u<<25)|(3u<<15)|(4u<<12)|(4u<<7)|0x57u;
        p[n++]=(14u<<26)|(1u<<25)|(3u<<15)|0x2bu;
        p[n++]=(16u<<26)|(1u<<25)|(4u<<20)|(2u<<15)|0x2bu; p[n++]=0x0330000fu;
        p[n++]=vecimm(8,1); p[n++]=0x01400193u;
        p[n++]=(23u<<26)|(1u<<25)|(3u<<15)|(4u<<12)|(10u<<7)|0x57u;
        p[n++]=(15u<<26)|(1u<<25)|(10u<<20)|(8u<<15)|(11u<<7)|0x2bu;
        p[n++]=0x0330000fu; p[n++]=0x02006027u|(1u<<15)|(11u<<7);
        p[n++]=0x3a800513u; p[n++]=(23u<<26)|(1u<<25)|(10u<<15)|(4u<<12)|(3u<<7)|0x57u;
        p[n++]=vecimm(6,1); p[n++]=image(8,0,0,2,3); p[n++]=image(8,1,0,2,2);
        p[n++]=image(9,0,5,6,6); p[n++]=0x0330000fu; p[n++]=0x00408493u;
        p[n++]=0x02006027u|(9u<<15)|(5u<<7); p[n++]=vecimm(7,9);
        p[n++]=image(8,0,0,8,3); p[n++]=image(8,1,0,2,2);
        p[n++]=image(8,2,0,7,2); p[n++]=image(8,3,0,2,2); p[n++]=image(10,0,0,6,6);
        p[n++]=0x0330000fu; p[n++]=(15u<<26)|(1u<<25)|(4u<<20)|(2u<<15)|(12u<<7)|0x2bu;
        p[n++]=0x0330000fu; p[n++]=0x00808493u; p[n++]=0x02006027u|(9u<<15)|(12u<<7);
        p[n++]=image(8,0,0,2,3); p[n++]=image(8,1,0,2,2); p[n++]=image(9,0,13,6,6);
        p[n++]=0x0330000fu; p[n++]=0x00c08493u; p[n++]=0x02006027u|(9u<<15)|(13u<<7);
        p[n++]=OPENGPU_SHADER_CEASE;
        assert(opengpu_compute_shader_validate_words_image_atomics(p,n,64,1,false,true,false,true,false));
    }
    {
        const uint32_t *combined=opengpu_counter_resources_program;
        const unsigned count=sizeof(opengpu_counter_resources_program)/sizeof(combined[0]);
        assert(combined[OPENGPU_COUNTER_RESOURCE_INDEX_WORD]==0x5e003157u);
        assert(opengpu_compute_shader_validate_words_counter_resources(
            combined,count,64,1,false,false,true,true,true,false,false));
        assert(!opengpu_compute_shader_validate_words_counter_resources(
            combined,count,64,1,false,false,false,true,true,false,false));
        assert(!opengpu_compute_shader_validate_words_counter_resources(
            combined,count,64,1,false,false,true,false,true,false,false));
        assert(!opengpu_compute_shader_validate_words_counter_resources(
            combined,count,64,1,false,false,true,true,false,false,false));
        assert(!opengpu_compute_shader_validate_words_all_resources(
            combined,count,64,1,false,false,true,true,true,false,false));
    }
    return 0;
}
