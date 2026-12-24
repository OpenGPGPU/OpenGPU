/* SPDX-License-Identifier: MIT */
#include "opengpu_native_tess_uniform_emit.h"
#include "opengpu_native_texture_tgsi.h"
#include "pipe/p_defines.h"
#include "tgsi/tgsi_parse.h"
#include <string.h>
#define REGS 32u
#define SEMANTICS 64u
enum { EMIT_LENGTH_OVERFLOW=-2 };
enum { SAMPLER_ADDRESS_VECTOR = 31 };
struct semantic {unsigned mask,name,index;
};
struct builder {
    struct opengpu_native_tess_program p;
    const struct opengpu_native_tess_packing *packing[2];
    const struct opengpu_native_tess_texture_link *texture;
    uint32_t samplers;
    struct opengpu_checked_texture_views texture_views;
    struct opengpu_checked_sample_state sample_state;
    struct semantic input[2][SEMANTICS],output[2][SEMANTICS],sys[REGS];
    unsigned temp[REGS],reg[REGS][4],defined[REGS],next,addr_decl,addr_defined;
    unsigned last_temp_use[REGS][4],instruction_index;
    unsigned compact_sources,invalid_patch_address_live;
    unsigned constants[13],first[13],last[13];
    uint32_t imm[64][4];
     unsigned nimm,failed,ended,depth,properties;
    unsigned vertex_cached,vertex_dimension,vertex_indirect,vertex_base,vertex_register;
};
static void word(struct builder *b,uint32_t w) {if(b->p.words==512)b->failed=1;
else b->p.code[b->p.words++]=w;
}
static uint32_t vec(unsigned f,unsigned f3,unsigned d,unsigned a,unsigned z)
{return f<<26|1u<<25|z<<20|a<<15|f3<<12|d<<7|0x57u;
}
static void copy(struct builder *b,unsigned d,unsigned s){word(b,vec(0,4,d,0,s));
}
static void scalar(struct builder *b,unsigned r,uint32_t v){unsigned hi=(v+0x800)&0xfffff000u,lo=v&4095;
    if(hi)word(b,hi|r<<7|0x37);
    if(lo||!hi)word(b,lo<<20|(hi?r:0)<<15|r<<7|0x13);
    }
static void splat(struct builder *b,unsigned d,uint32_t v){
    if(b->compact_sources&&(v<=15u||v>=0xfffffff0u)){
        word(b,vec(23,3,d,v&31u,0)); /* vmv.v.i sign-extends its five-bit immediate. */
        return;
    }
    scalar(b,10,v);
    word(b,vec(23,4,d,10,0));
}
static uint32_t geo(unsigned f,unsigned d,unsigned a,unsigned z){return f<<25|z<<20|a<<15|d<<7|0x0b;
}
static uint32_t patch(unsigned f,unsigned d,unsigned a,unsigned z){return f<<26|1u<<25|z<<20|a<<15|d<<7|0x2b;
}
static unsigned swizzle(const struct tgsi_src_register *r,unsigned c){return c==0?r->SwizzleX:c==1?r->SwizzleY:c==2?r->SwizzleZ:r->SwizzleW;
}
/* Validate lengths before invoking any optional token parser. Texture tokens
 * require the explicit linked texture mode. Indirect file offsets require a
 * dynamic-input or linked-TCS-output contract, never a legacy entry point. */
static int packets(const struct tgsi_token *t,unsigned n,unsigned stage,unsigned dynamic,unsigned linked_store,
    unsigned checked_texture){
    struct tgsi_header h;
    struct tgsi_processor p;
    if(!t||n<3||n>4098)return -1;
    memcpy(&h,t,4);
    memcpy(&p,t+1,4);
    if(h.HeaderSize!=2||h.BodySize!=n-2||p.Padding||p.Processor!=(stage==4?PIPE_SHADER_TESS_CTRL:PIPE_SHADER_TESS_EVAL))return -1;
    for(unsigned at=2;at<n;){struct tgsi_token tok;
    memcpy(&tok,t+at,4);
    unsigned size=tok.NrTokens;
        if(tok.Type==TGSI_TOKEN_TYPE_DECLARATION){struct tgsi_declaration d;
        memcpy(&d,t+at,4);
            unsigned sampler_view=d.File==TGSI_FILE_SAMPLER_VIEW;
            if(d.Atomic||d.MemType||d.Padding||d.Interpolate||d.Array||d.Local||
                size!=2u+d.Dimension+d.Semantic+sampler_view||
                (!checked_texture&&(sampler_view||d.File==TGSI_FILE_SAMPLER)))return -1;
        }else if(tok.Type==TGSI_TOKEN_TYPE_IMMEDIATE){struct tgsi_immediate i;
        memcpy(&i,t+at,4);
        size=i.NrTokens;
            if(size!=5||i.Padding||(i.DataType!=TGSI_IMM_UINT32&&i.DataType!=TGSI_IMM_INT32&&i.DataType!=TGSI_IMM_FLOAT32))return -1;
        }else if(tok.Type==TGSI_TOKEN_TYPE_PROPERTY){struct tgsi_property p2;
        memcpy(&p2,t+at,4);
        if(size!=2||p2.Padding)return -1;
        }else if(tok.Type==TGSI_TOKEN_TYPE_INSTRUCTION){struct tgsi_instruction i;
        memcpy(&i,t+at,4);
        size=i.NrTokens+1;
            const unsigned max_sources=i.Texture?opengpu_checked_texture_sources(i.Opcode):
                (i.Opcode==TGSI_OPCODE_MAD||i.Opcode==TGSI_OPCODE_FMA||
                 ((dynamic||linked_store)&&i.Opcode==TGSI_OPCODE_UCMP)?3u:2u);
            if(i.Memory||i.Saturate||i.Padding||i.NumDstRegs>1||
                i.NumSrcRegs>max_sources||size>n-at||
                (i.Label&&i.Opcode!=TGSI_OPCODE_UIF&&i.Opcode!=TGSI_OPCODE_ELSE))return -1;
            unsigned pos=at+1+i.Label;
            if(i.Texture){
                struct tgsi_instruction_texture texture;
                if(!checked_texture||!opengpu_checked_texture_function(i.Opcode)||i.Label||pos>=at+size||
                    i.NumDstRegs!=1||i.NumSrcRegs!=opengpu_checked_texture_sources(i.Opcode))return -1;
                memcpy(&texture,t+pos++,4);
                if(!opengpu_checked_texture_token(i.Opcode,&texture)||
                    !opengpu_checked_texture_offsets(t+pos,at+size-pos,texture.NumOffsets))return -1;
                pos+=texture.NumOffsets;
            }
            for(unsigned k=0;k<(unsigned)i.NumDstRegs+i.NumSrcRegs;k++){
                unsigned dim;
                if(pos>=at+size)return -1;
                if(k<i.NumDstRegs){struct tgsi_dst_register d;
                memcpy(&d,t+pos++,4);
                if(d.Padding||(d.Indirect&&(!linked_store||d.File!=TGSI_FILE_OUTPUT)))return -1;
                if(d.Indirect){struct tgsi_ind_register x;if(pos>=at+size)return -1;memcpy(&x,t+pos++,4);
                    if(x.File!=TGSI_FILE_ADDRESS||x.Index<0||x.Index>1||x.Swizzle||x.ArrayID)return -1;}
                dim=d.Dimension;
                }
                else {struct tgsi_src_register s;
                memcpy(&s,t+pos++,4);
                if(s.Absolute||s.Negate)return -1;
                if(s.Indirect){struct tgsi_ind_register x;if(pos>=at+size)return -1;memcpy(&x,t+pos++,4);
                    const bool sampler = checked_texture && i.Texture && s.File == TGSI_FILE_SAMPLER &&
                        k + 1 == (unsigned)i.NumDstRegs + i.NumSrcRegs;
                    if(sampler ? !opengpu_checked_sampler_indirect(&x) :
                        (!dynamic||s.File!=TGSI_FILE_INPUT||x.File!=TGSI_FILE_ADDRESS||
                         x.Index<0||x.Index>1||x.Swizzle||x.ArrayID))return -1;}
                dim=s.Dimension;
                }
                if(dim){struct tgsi_dimension d;
                if(pos>=at+size)return -1;
                memcpy(&d,t+pos++,4);
                    if(d.Dimension||d.Padding||d.Index<0)return -1;
                    if(d.Indirect){struct tgsi_ind_register x;
                    if(pos>=at+size)return -1;
                    memcpy(&x,t+pos++,4);
                        if(x.File!=TGSI_FILE_ADDRESS||x.Index<0||x.Index>1||x.Swizzle||x.ArrayID)return -1;
                        }
                }
            }if(pos!=at+size)return -1;
        }else return -1;
        if(!size||size>n-at)return -1;
        at+=size;
    }return 0;
}
static int declaration(struct builder *b,const struct tgsi_full_declaration *d){
    unsigned f=d->Range.First,l=d->Range.Last,m=d->Declaration.UsageMask,dim=d->Declaration.Dimension;
    if(!m||f>l)return -1;
    if(d->Declaration.File==TGSI_FILE_SAMPLER||d->Declaration.File==TGSI_FILE_SAMPLER_VIEW){
        if(!b->texture||dim||d->Declaration.Semantic||l>=OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE)
            return -1;
        if(d->Declaration.File==TGSI_FILE_SAMPLER_VIEW)
            return opengpu_checked_texture_view(&b->texture_views,f,l,d->SamplerView.Resource);
        for(unsigned i=f;i<=l;i++){
            if(b->samplers&(UINT32_C(1)<<i))return -1;
            b->samplers|=UINT32_C(1)<<i;
        }
        return 0;
    }
    if(d->Declaration.File==TGSI_FILE_CONSTANT){unsigned slot=d->Dim.Index2D;
        if(!dim||d->Dim.Padding||slot>12||b->constants[slot]||l>=(slot?1024u:256u))return -1;
        b->constants[slot]=m;
        b->first[slot]=f;
        b->last[slot]=l;
        return 0;
        }
    if(l>=SEMANTICS)return -1;
    if(d->Declaration.File!=TGSI_FILE_INPUT&&d->Declaration.File!=TGSI_FILE_OUTPUT&&l>=REGS)return -1;
    if(d->Declaration.File==TGSI_FILE_TEMPORARY){if(dim||d->Declaration.Semantic)return -1;
        for(unsigned i=f;i<=l;i++){if(b->temp[i])return -1;
        b->temp[i]=m;
        }return 0;
        }
    if(d->Declaration.File==TGSI_FILE_ADDRESS){if(dim||d->Declaration.Semantic||l>(b->texture?OPENGPU_CHECKED_SAMPLER_ADDRESS:1)||!(m&1))return -1;
        for(unsigned i=f;i<=l;i++){if(b->addr_decl&(1u<<i))return -1;
        b->addr_decl|=1u<<i;
        }return 0;
        }
    /* TGSI per-vertex declarations have an implicit array dimension inferred
     * from stage and semantic; Declaration.Dimension is not that dimension.
     * In particular OUT[][2] GENERIC may coexist with OUT[2] TESSOUTER. */
    unsigned pervertex=d->Semantic.Name==TGSI_SEMANTIC_POSITION||d->Semantic.Name==TGSI_SEMANTIC_GENERIC;
    dim=pervertex&&(d->Declaration.File==TGSI_FILE_INPUT||
        (d->Declaration.File==TGSI_FILE_OUTPUT&&b->p.layout.stage==4));
    struct semantic *dest;
    if(d->Declaration.File==TGSI_FILE_INPUT)dest=b->input[dim];
    else if(d->Declaration.File==TGSI_FILE_OUTPUT)dest=b->output[dim];
    else if(d->Declaration.File==TGSI_FILE_SYSTEM_VALUE&&!dim)dest=b->sys;
    else return -1;
    if(!d->Declaration.Semantic||d->Semantic.StreamX||d->Semantic.StreamY||d->Semantic.StreamZ||d->Semantic.StreamW)return -1;
    for(unsigned i=f;i<=l;i++){
    /* nir_to_tgsi declares the compact float[4]/float[2] backing slots,
     * although the real level operand is packed into index0's channels.
     * Nonzero semantic-index placeholders are not addressable declarations;
     * their numeric slot may legitimately be reused by a real PATCH output. */
    unsigned si=d->Semantic.Index+i-f;
    if((d->Semantic.Name==TGSI_SEMANTIC_TESSOUTER||d->Semantic.Name==TGSI_SEMANTIC_TESSINNER)&&si){
        unsigned found=0,slots=d->Semantic.Name==TGSI_SEMANTIC_TESSINNER?2u:4u;
        const struct opengpu_native_tess_input_map *proof=d->Declaration.File==TGSI_FILE_INPUT?&b->p.input_map:&b->p.output_map;
        for(unsigned k=0;k<proof->count;k++){
            const struct opengpu_native_tess_input_span *span=proof->spans+k;
            if(span->compact==1&&!span->per_vertex&&span->semantic==d->Semantic.Name&&span->index==0&&
                span->slots==slots&&span->mask==(1u<<slots)-1&&si<slots&&i>=si&&span->first==i-si)found++;
        }
        if(found==1)continue;
        /* Legacy v1 keeps its original declarations and operand checks. Only
         * the explicit mapped API may discard a proven unused placeholder. */
        if(proof->version||proof->count)return -1;
    }
    if(dest[i].mask)return -1;
    dest[i]=(struct semantic){m,d->Semantic.Name,d->Semantic.Index+i-f};
    }
    return 0;
}
static unsigned bits(unsigned v){unsigned n=0;for(;v;v>>=1)n+=v&1;return n;}
int opengpu_native_tess_pack(const struct opengpu_native_tess_input_map *map,struct opengpu_native_tess_packing *out){
    struct opengpu_native_tess_packing p={0};
    if(!map||!out||map->version!=1||map->count>64)return -1;
    for(unsigned i=0;i<64;i++){
        const struct opengpu_native_tess_input_span *s=map->spans+i;
        if(i>=map->count){struct opengpu_native_tess_input_span z={0};if(memcmp(s,&z,sizeof(z)))return -1;continue;}
        if(!s->slots||!s->mask||s->mask>15||s->per_vertex>1||s->compact>1)return -1;
        if(s->semantic==TGSI_SEMANTIC_POSITION){if(s->index||s->slots!=1||s->mask!=15||p.position)return -1;p.position=1;}
        else if(s->semantic==TGSI_SEMANTIC_GENERIC||s->semantic==TGSI_SEMANTIC_PATCH){
            unsigned limit=s->semantic==TGSI_SEMANTIC_GENERIC?16:OPENGPU_NATIVE_TESS_PATCH_SLOTS;
            struct opengpu_native_tess_packed_slot *t=s->semantic==TGSI_SEMANTIC_GENERIC?p.vertex:p.patch;
            if(s->compact||s->index>=limit||s->slots>limit-s->index)return -1;
            for(unsigned j=0;j<s->slots;j++){if(t[s->index+j].mask)return -1;t[s->index+j].mask=s->mask;}
        }else if(s->semantic==TGSI_SEMANTIC_TESSOUTER||s->semantic==TGSI_SEMANTIC_TESSINNER){
            unsigned n=s->semantic==TGSI_SEMANTIC_TESSOUTER?4:2;
            if(s->index||!s->compact||s->per_vertex||s->slots!=n||s->mask!=(1u<<n)-1)return -1;
        }else return -1;
    }
    p.vertex_components=p.position*4;
    for(unsigned i=0;i<16;i++){p.vertex[i].base=p.vertex_components;p.vertex_components+=bits(p.vertex[i].mask);}
    for(unsigned i=0;i<OPENGPU_NATIVE_TESS_PATCH_SLOTS;i++){p.patch[i].base=p.patch_components;p.patch_components+=bits(p.patch[i].mask);}
    if(p.vertex_components>64||p.patch_components>120)return -1;
    *out=p;return 0;
}
static int packing_valid(const struct opengpu_native_tess_packing *p){
    if(!p||p->position>1)return 0;
    unsigned vertex=p->position*4,patch=0;
    for(unsigned i=0;i<16;i++){
        if(p->vertex[i].mask>15||p->vertex[i].base!=vertex)return 0;
        vertex+=bits(p->vertex[i].mask);
    }
    for(unsigned i=0;i<OPENGPU_NATIVE_TESS_PATCH_SLOTS;i++){
        if(p->patch[i].mask>15||p->patch[i].base!=patch)return 0;
        patch+=bits(p->patch[i].mask);
    }
    return vertex<=64&&patch<=120&&p->vertex_components==vertex&&p->patch_components==patch;
}
/* nir_to_tgsi reserves a vec4 input declaration for a real vec2/vec3.
 * Only linked NIR spans can prove this padding; actual operand accesses still
 * use packed_component and may never address a missing source channel. */
static int declared_padding(const struct opengpu_native_tess_packing *p,struct semantic sem,unsigned c){
    if(!p||sem.mask!=15||c>3)return 0;
    unsigned mask=0;
    if(sem.name==TGSI_SEMANTIC_GENERIC&&sem.index<16)mask=p->vertex[sem.index].mask;
    else if(sem.name==TGSI_SEMANTIC_PATCH&&sem.index<OPENGPU_NATIVE_TESS_PATCH_SLOTS)mask=p->patch[sem.index].mask;
    return (mask==1||mask==3||mask==7)&&!(mask&(1u<<c));
}
static int packed_component(const struct opengpu_native_tess_packing *p,struct semantic s,unsigned c,unsigned *off,unsigned *pp,unsigned *tl){
    if(!p||!(s.mask&(1u<<c)))return -1;
    *pp=0;*tl=0;
    if(s.name==TGSI_SEMANTIC_POSITION&&p->position&&!s.index){*off=c;return 0;}
    const struct opengpu_native_tess_packed_slot *entry=NULL;
    if(s.name==TGSI_SEMANTIC_GENERIC&&s.index<16)entry=p->vertex+s.index;
    else if(s.name==TGSI_SEMANTIC_PATCH&&s.index<OPENGPU_NATIVE_TESS_PATCH_SLOTS){entry=p->patch+s.index;*pp=1;}
    else if((s.name==TGSI_SEMANTIC_TESSOUTER||s.name==TGSI_SEMANTIC_TESSINNER)&&!s.index){
        *tl=1;*pp=1;*off=(s.name==TGSI_SEMANTIC_TESSINNER?4:0)+c;return *off<6?0:-1;
    }
    if(!entry||!(entry->mask&(1u<<c)))return -1;
    *off=entry->base+bits(entry->mask&((1u<<c)-1));return 0;
}
static int component(struct semantic s,unsigned position,unsigned c,unsigned *out,unsigned *pp,unsigned *tl){
    if(!(s.mask&(1u<<c)))return -1;
    *pp=0;
    *tl=0;
    if(s.name==TGSI_SEMANTIC_POSITION&&!s.index&&position)*out=c;
    else if(s.name==TGSI_SEMANTIC_GENERIC&&s.index<(position?15u:16u))*out=4*position+4*s.index+c;
    else if(s.name==TGSI_SEMANTIC_PATCH&&s.index<30){*pp=1;
    *out=4*s.index+c;
    }
    else if((s.name==TGSI_SEMANTIC_TESSOUTER||s.name==TGSI_SEMANTIC_TESSINNER)&&!s.index){
        *tl=1;
        *pp=1;
        *out=(s.name==TGSI_SEMANTIC_TESSINNER?4:0)+c;
        if(*out>=6)return -1;
    }else return -1;
    return 0;
}
static int vertex(struct builder *b,unsigned has,const struct tgsi_dimension *d,const struct tgsi_ind_register *ind,unsigned to){
    if(!has){splat(b,to,0);
    return 0;
    }
    if(d->Indirect){if(!(b->addr_defined&(1u<<ind->Index)))return -1;
    copy(b,to,20+ind->Index);
        if(d->Index){scalar(b,10,d->Index);
        word(b,vec(0,4,to,10,to));
        }}
    else splat(b,to,d->Index);
    return 0;
}
/* Only the compact, straight-line TES retry keeps the invalid address live.
 * v30 is reserved for it and no temporary or operand can overwrite it. */
static void invalid_patch_address(struct builder *b){
    if(!b->invalid_patch_address_live){
        splat(b,30,0x80000001u);
        b->invalid_patch_address_live=b->compact_sources;
    }
}
/* Check the full-width source before any shift or addition can wrap.
 * The comparison in v0 is always fresh. */
static void bounded(struct builder *b,unsigned source,unsigned limit,unsigned value,unsigned to){
    scalar(b,10,limit);
    word(b,vec(0x1a,4,0,10,source)); /* vmsltu.vx v0,source,limit */
    invalid_patch_address(b);
    word(b,vec(23,0,to,value,30)&~(1u<<25)); /* valid ? value : sentinel */
}
static int dynamic_vertex(struct builder *b,const struct tgsi_full_src_register *r,unsigned to){
    if(b->vertex_cached&&b->vertex_dimension==r->Register.Dimension&&
        b->vertex_indirect==r->Dimension.Indirect&&b->vertex_base==(unsigned)r->Dimension.Index&&
        b->vertex_register==(unsigned)r->DimIndirect.Index)return 0;
    b->vertex_cached=1;b->vertex_dimension=r->Register.Dimension;
    b->vertex_indirect=r->Dimension.Indirect;b->vertex_base=r->Dimension.Index;
    b->vertex_register=r->DimIndirect.Index;
    if(!r->Register.Dimension){splat(b,to,0);return 0;}
    if(!r->Dimension.Indirect){splat(b,to,r->Dimension.Index);return 0;}
    unsigned reg=20+r->DimIndirect.Index,base=r->Dimension.Index;
    unsigned count=b->p.layout.tes_patch_layout.output_vertices;
    if(!(b->addr_defined&(1u<<r->DimIndirect.Index))||base>=count)return -1;
    copy(b,to,reg);
    if(base){scalar(b,10,base);word(b,vec(0,4,to,10,to));}
    bounded(b,reg,count-base,to,to);
    return 0;
}
static int interface_map_valid(struct builder *b,unsigned output){
    const struct opengpu_native_tess_input_map *map=output?&b->p.output_map:&b->p.input_map;
    struct semantic (*actual)[SEMANTICS]=output?b->output:b->input;
    unsigned covered[2][SEMANTICS]={{0}};
    if(map->version!=1||map->count>64)return -1;
    for(unsigned i=0;i<64;i++){
        const struct opengpu_native_tess_input_span *s=map->spans+i;
        if(i>=map->count){struct opengpu_native_tess_input_span zero={0};if(memcmp(s,&zero,sizeof(zero)))return -1;continue;}
        if(s->per_vertex>1||s->compact>1||!s->slots||s->first>=SEMANTICS||s->slots>SEMANTICS-s->first||!s->mask||s->mask>15)return -1;
        unsigned slots=s->slots;
        if(s->compact){
            unsigned n=s->semantic==TGSI_SEMANTIC_TESSOUTER?4u:s->semantic==TGSI_SEMANTIC_TESSINNER?2u:0u;
            if(!n||s->per_vertex||s->index||s->slots!=n||s->mask!=(1u<<n)-1)return -1;
            slots=1;
        }
        for(unsigned j=0;j<slots;j++){
            struct semantic d=actual[s->per_vertex][s->first+j];
            if(covered[s->per_vertex][s->first+j]++||!d.mask||((d.mask&~s->mask)&&!s->compact&&!(b->packing[output]&&d.mask==15&&(s->mask==1||s->mask==3||s->mask==7)))||d.name!=s->semantic||d.index!=s->index+j)return -1;
        }
    }
    for(unsigned dim=0;dim<2;dim++)for(unsigned i=0;i<SEMANTICS;i++)
        if(!!actual[dim][i].mask!=!!covered[dim][i]){
            if(!output&&b->p.layout.version==3&&!dim&&actual[dim][i].name==TGSI_SEMANTIC_PRIMID&&
                actual[dim][i].index==0&&actual[dim][i].mask==1&&!covered[dim][i])continue;
            return -1;
        }
    return 0;
}
/* Mapped slots have1..4 actual components. Compare the original full-width
 * index before arithmetic; RVV0x25/IVX is a shift, never multiplication.
 * Keep v28 (cached vertex), the ADDR source, and v0 predicate intact. */
static void mapped_descriptor(struct builder *b,unsigned reg,unsigned width,unsigned limit,unsigned base){
    scalar(b,10,limit);
    word(b,vec(0x1a,4,0,10,reg));
    if(width==3){
        word(b,vec(0x25,3,29,1,reg));
        word(b,vec(0,0,29,reg,29));
        word(b,vec(0x25,3,29,3,29));
    }else word(b,vec(0x25,3,29,width==1?3:width==2?4:5,reg));
    scalar(b,10,base);word(b,vec(0,4,29,10,29));
    invalid_patch_address(b);
    word(b,vec(23,0,29,29,30)&~(1u<<25));
}
static int dynamic_input(struct builder *b,const struct tgsi_full_src_register *r,unsigned off,unsigned pp,unsigned tl,unsigned to){
    if(dynamic_vertex(b,r,28))return -1;
    unsigned flags=1|pp<<1|tl<<2;
    if(!r->Register.Indirect)splat(b,29,off<<3|flags);
    else {
        const struct opengpu_native_tess_input_span *span=NULL;
        unsigned index=r->Register.Index,dim=r->Register.Dimension;
        for(unsigned i=0;i<b->p.input_map.count;i++){
            const struct opengpu_native_tess_input_span *s=b->p.input_map.spans+i;
            if(s->per_vertex==dim&&index>=s->first&&index-s->first<s->slots){if(span)return -1;span=s;}
        }
        if(!span||tl||!(b->addr_defined&(1u<<r->Indirect.Index)))return -1;
        unsigned reg=20+r->Indirect.Index;
        if(b->packing[0]){
            const struct opengpu_native_tess_packed_slot *slot=pp?b->packing[0]->patch+span->index:b->packing[0]->vertex+span->index;
            unsigned width=bits(slot->mask);
            if(!width)return -1;
            for(unsigned j=0;j<span->slots;j++)if((pp?b->packing[0]->patch[span->index+j].mask:b->packing[0]->vertex[span->index+j].mask)!=slot->mask)return -1;
            mapped_descriptor(b,reg,width,span->slots-(index-span->first),off<<3|flags);
        }else {
            word(b,vec(0x25,3,29,5,reg)); /* vec4-register offset -> 32 descriptor units */
            scalar(b,10,off<<3|flags);word(b,vec(0,4,29,10,29));
            bounded(b,reg,span->slots-(index-span->first),29,29);
        }
    }
    word(b,patch(33,to,28,29));
    return 0;
}
/* Only the linked TCS v3 entry supplies the retained, original NIR output
 * spans and checked packed layout. A register-file offset is not a vertex. */
static int dynamic_store(struct builder *b,const struct tgsi_full_dst_register *r,unsigned off,unsigned pp,unsigned tl){
    if(b->p.layout.stage!=4||b->p.layout.version!=3||!b->packing[0]||!b->packing[1]||tl||
        (pp&&r->Register.Dimension)||!(b->addr_defined&(1u<<r->Indirect.Index)))return -1;
    const struct opengpu_native_tess_input_span *span=NULL;
    unsigned index=r->Register.Index,dim=r->Register.Dimension;
    unsigned semantic=pp?TGSI_SEMANTIC_PATCH:TGSI_SEMANTIC_GENERIC;
    if(b->output[dim][index].name!=semantic)return -1;
    for(unsigned i=0;i<b->p.output_map.count;i++){
        const struct opengpu_native_tess_input_span *s=b->p.output_map.spans+i;
        /* Compact level spans include non-addressable placeholder slots;
         * their numeric overlap does not make a PATCH variable ambiguous. */
        if(!s->compact&&s->semantic==semantic&&s->per_vertex==dim&&index>=s->first&&index-s->first<s->slots){if(span)return -1;span=s;}
    }
    if(!span)return -1;
    const struct opengpu_native_tess_packed_slot *slot=pp?b->packing[1]->patch+span->index:b->packing[1]->vertex+span->index;
    unsigned width=bits(slot->mask);
    if(!width)return -1;
    for(unsigned j=0;j<span->slots;j++)if((pp?b->packing[1]->patch[span->index+j].mask:b->packing[1]->vertex[span->index+j].mask)!=slot->mask)return -1;
    if(dim&&r->Dimension.Indirect){
        unsigned reg=20+r->DimIndirect.Index,base=r->Dimension.Index,count=b->p.layout.output_vertices;
        if(!(b->addr_defined&(1u<<r->DimIndirect.Index))||base>=count)return -1;
        copy(b,28,reg);if(base){scalar(b,10,base);word(b,vec(0,4,28,10,28));}
        bounded(b,reg,count-base,28,28);
    }else if(vertex(b,dim,&r->Dimension,&r->DimIndirect,28))return -1;
    unsigned remaining=span->slots-(index-span->first);
    if(!pp)for(unsigned j=0;j<remaining;j++){
        unsigned component=off+j*width;if(component>=b->p.layout.output_components)return -1;
        b->p.output_mask|=UINT64_C(1)<<component;
    }
    mapped_descriptor(b,20+r->Indirect.Index,width,remaining,off<<3|1|pp<<1);
    return 0;
}
static int primitive_id(struct builder *b,const struct tgsi_full_src_register *r,unsigned ch,unsigned to){
    if(b->p.layout.version!=3||b->p.layout.owned_tessellation_info!=1||ch||r->Register.Dimension||
        r->Register.Indirect)return -1;
    /* Scalars are physically shared across SIMT arms. Never cache the returned
     * value or selector: each use rematerializes scratchx10 in its own arm. */
    scalar(b,10,6);
    word(b,geo(37,10,10,0));
    word(b,vec(23,4,to,10,0));
    return 0;
}
static int source(struct builder *b,const struct tgsi_full_src_register *r,unsigned c,unsigned to){
    const struct tgsi_src_register *s=&r->Register;
    unsigned ch=swizzle(s,c);
    int i=s->Index;
    if(i<0||(s->File!=TGSI_FILE_CONSTANT&&i>=(s->File==TGSI_FILE_INPUT||s->File==TGSI_FILE_OUTPUT?SEMANTICS:REGS)))return -1;
    switch(s->File){
    case TGSI_FILE_TEMPORARY:if(!(b->defined[i]&(1u<<ch)))return -1;
    copy(b,to,b->reg[i][ch]);
    return 0;
    case TGSI_FILE_IMMEDIATE:if((unsigned)i>=b->nimm)return -1;
    splat(b,to,b->imm[i][ch]);
    return 0;
    case TGSI_FILE_CONSTANT:{unsigned slot=r->Dimension.Index,bytes=(unsigned)i*16+ch*4+4;
        /* constant vec4 indices span0..1023, so do not apply register-file bound. */
        if(!s->Dimension||r->Dimension.Indirect||slot>12||!(b->constants[slot]&(1u<<ch))||(unsigned)i<b->first[slot]||(unsigned)i>b->last[slot])return -1;
        if(b->depth){
            /* SIMT paths share scalar registers. Materialize only scratchx10,
             * then use the real checked per-lane uniform provider; no scalar
             * register restoration is assumed at path switches. */
            splat(b,to,slot?slot-1:31);splat(b,29,bytes-4);
            word(b,7u<<26|1u<<25|29u<<20|to<<15|to<<7|0x2b);
        }else{
            scalar(b,11,slot?slot-1:31);scalar(b,12,bytes-4);
            word(b,geo(7,13,11,12));word(b,vec(23,4,to,13,0));
        }
        if(b->p.constant_bytes[slot]<bytes)b->p.constant_bytes[slot]=bytes;
        return 0;
        }
    case TGSI_FILE_SYSTEM_VALUE:{struct semantic d=b->sys[i];
    if(!(d.mask&(1u<<ch))||d.index)return -1;
        if(d.name==TGSI_SEMANTIC_PRIMID)return primitive_id(b,r,ch,to);
        if(b->p.layout.stage==4&&d.name==TGSI_SEMANTIC_INVOCATIONID&&!ch){copy(b,to,1);
        return 0;
        }
        if(b->p.layout.stage==5&&d.name==TGSI_SEMANTIC_TESSCOORD&&ch<3){scalar(b,11,ch);
        word(b,geo(32,12,0,11));
        word(b,vec(23,4,to,12,0));
        return 0;
        }
        return -1;
        }
    case TGSI_FILE_INPUT:case TGSI_FILE_OUTPUT:{unsigned off,pp,tl;
    unsigned dim=s->Dimension;
        struct semantic d=s->File==TGSI_FILE_INPUT?b->input[dim][i]:b->output[dim][i];
        if(s->File==TGSI_FILE_INPUT&&d.name==TGSI_SEMANTIC_PRIMID){
            if(d.index||!(d.mask&(1u<<ch)))return -1;
            return primitive_id(b,r,ch,to);
        }
        if(b->packing[s->File==TGSI_FILE_OUTPUT] ? packed_component(b->packing[s->File==TGSI_FILE_OUTPUT],d,ch,&off,&pp,&tl) :
            component(d,s->File==TGSI_FILE_INPUT?b->p.layout.input_position:b->p.layout.output_position,ch,&off,&pp,&tl))return -1;
        if(b->p.layout.stage==4){if(vertex(b,dim,&r->Dimension,&r->DimIndirect,28))return -1;
            splat(b,29,(off<<3)|(s->File==TGSI_FILE_OUTPUT)|pp<<1|tl<<2);
            word(b,patch(21,to,28,29));
            if(s->File==TGSI_FILE_INPUT){if(off>=b->p.layout.input_components)return -1;
            b->p.input_mask|=UINT64_C(1)<<off;
            }return 0;
            }
        if(b->p.layout.version==2||b->p.layout.version==3){
            if(s->File!=TGSI_FILE_INPUT|| (pp&&dim))return -1;
            return dynamic_input(b,r,off,pp,tl,to);
        }
        if(s->File!=TGSI_FILE_INPUT||r->Dimension.Indirect||
            (dim&&(unsigned)r->Dimension.Index>=b->p.layout.output_vertices)||
            (pp&&!tl&&off>=b->p.layout.patch_components)||(!pp&&!tl&&off>=b->p.layout.input_components))return -1;
        struct opengpu_native_tess_selection q={pp,tl,dim?(unsigned)r->Dimension.Index:0,off};
        unsigned k;
        for(k=0;k<b->p.selection_count;k++)if(!memcmp(&q,&b->p.selections[k],sizeof(q)))break;
        if(k==b->p.selection_count){if(k==61)return -1;
        b->p.selections[k]=q;
        b->p.selection_count++;
        }
        scalar(b,11,3+k);
        word(b,geo(32,12,0,11));
        word(b,vec(23,4,to,12,0));
        return 0;
        }
    default:return -1;
    }
}
static int operand(struct builder *b,const struct tgsi_full_src_register *r,unsigned c,unsigned *reg){
    if(!b->compact_sources||r->Register.File!=TGSI_FILE_TEMPORARY)return source(b,r,c,*reg);
    unsigned index=r->Register.Index,ch=swizzle(&r->Register,c);
    if(index>=REGS||!(b->defined[index]&(1u<<ch)))return -1;
    *reg=b->reg[index][ch];
    return 0;
}
static unsigned reserve_temp_register(struct builder *b){
    if(b->next<20)return b->next++;
    /* Keep every component referenced by the current or any later
     * instruction in its assigned register; reuse only past the last use. */
    for(unsigned i=0;i<REGS;i++)for(unsigned c=0;c<4;c++)
        if(b->reg[i][c]&&b->last_temp_use[i][c]<b->instruction_index){
            unsigned reg=b->reg[i][c];
            b->reg[i][c]=0;
            b->defined[i]&=~(1u<<c);
            return reg;
        }
    return 0;
}
static unsigned temp_register(struct builder *b,unsigned index,unsigned channel){
    unsigned *reg=&b->reg[index][channel];
    if(!*reg)*reg=reserve_temp_register(b);
    return *reg;
}
static void texture_word(struct builder *b, unsigned function, unsigned field, unsigned dest,
    unsigned left, unsigned right)
{
    word(b, patch(function, dest, left, right) | (field << 12));
}
static int gather_parameters(struct builder *b, const struct tgsi_full_instruction *in)
{
    struct opengpu_checked_gather plan;
    if (!opengpu_checked_gather_plan(in, b->imm, b->nimm, &plan))
        return -1;
    /* v25 is one of the result temporaries, free until the gather writes back. */
    splat(b, 25, 0);
    for (unsigned pair = 0; pair < 3; ++pair) {
        unsigned regs[2] = {25, 25};
        for (unsigned part = 0; part < 2; ++part) {
            const unsigned index = 2 * pair + part;
            if (plan.channels[index] == OPENGPU_TEXTURE_UNUSED_CHANNEL)
                continue;
            regs[part] = 26 + part;
            if (source(b, in->Src + (index == 4 ? plan.reference_source : 0), plan.channels[index], regs[part]))
                return -1;
        }
        texture_word(b, 3, pair, 0, regs[0], regs[1]);
    }
    for (unsigned pair = 3; pair < 6; ++pair)
        texture_word(b, 3, pair, 0, 25, 25);
    unsigned offset = 25;
    if (plan.runtime_offset.Register.File != TGSI_FILE_NULL) {
        if (source(b, &plan.runtime_offset, 0, 26) || source(b, &plan.runtime_offset, 1, 27))
            return -1;
        word(b, vec(9, 3, 26, 15, 26)); /* vand.vi */
        word(b, vec(9, 3, 27, 15, 27));
        word(b, vec(0x25, 3, 27, 4, 27)); /* vsll.vi */
        word(b, vec(10, 0, 27, 26, 27)); /* vor.vv */
        offset = 27;
    } else if (plan.offset_words[0]) {
        splat(b, 27, plan.offset_words[0]);
        offset = 27;
    }
    texture_word(b, 3, 6, 0, 25, offset);
    if (plan.offset_words[1])
        splat(b, 27, plan.offset_words[1]);
    texture_word(b, 3, 7, 0, plan.offset_words[1] ? 27 : 25, 25);
    splat(b, 27, plan.control);
    return 0;
}

static int texture_instruction(struct builder *b, const struct tgsi_full_instruction *in,
    unsigned mask)
{
    const struct tgsi_full_src_register *coordinate = &in->Src[0];
    unsigned operation = in->Instruction.Opcode;
    const unsigned target = in->Texture.Texture;
    const unsigned function = opengpu_checked_texture_emit_function(operation, target);
    const bool gather = function == OPENGPU_CHECKED_GATHER;
    const struct tgsi_full_src_register *sampler = &in->Src[opengpu_checked_texture_sources(operation) - 1];
    unsigned unit;

    if (!in->Instruction.Texture || !opengpu_checked_texture_operand(sampler, b->texture, &b->texture_views,
        b->samplers, in->Texture.Texture, &unit))
        return -1;
    const bool buffer = target == TGSI_TEXTURE_BUFFER;
    const bool single_row = opengpu_checked_texture_single_row(target);
    const bool multisample = opengpu_checked_texture_multisample(target);
    const unsigned reference_channel = opengpu_checked_texture_reference_channel(target);
    const bool shadow = function == 4 && reference_channel != OPENGPU_TEXTURE_UNUSED_CHANNEL;
    const bool has_z = opengpu_checked_texture_cube(target) || target == TGSI_TEXTURE_3D;
    const bool array = opengpu_checked_texture_array(target);
    if (opengpu_checked_reuse_sample(&b->sample_state, in)) {
        splat(b, 27, operation == TGSI_OPCODE_TXL);
    } else if (gather) {
        if (gather_parameters(b, in))
            return -1;
    } else if (function == 6) {
        if (mask & ~opengpu_checked_texture_size_mask(target))
            return -1;
        if (buffer || multisample) splat(b, 27, 0);
        else if (source(b, coordinate, 0, 27)) return -1;
    } else {
        if (source(b, coordinate, 0, 26) || (!buffer && !single_row && source(b, coordinate, 1, 27)))
            return -1;
        if (buffer || single_row)
            splat(b, 27, single_row && function != 5 ? 0x3f000000u : 0);
        texture_word(b, 3, 0, 0, 26, 27);
        unsigned z = 27;
        if (has_z || array) {
            z = 26;
            if (!has_z) splat(b, z, 0);
            if ((has_z && source(b, coordinate, 2, z)) ||
                (array && source(b, coordinate, opengpu_checked_texture_layer_channel(target), 27)))
                return -1;
            if (!array) splat(b, 27, 0);
        } else if (!buffer) splat(b, 27, 0);
        texture_word(b, 3, 1, 0, z, 27);
        if (array) splat(b, 27, 0);
        const bool separate_lod = operation == TGSI_OPCODE_TXL2;
        const bool sample_lod = operation == TGSI_OPCODE_TXL || separate_lod;
        const bool explicit_lod = !buffer && !multisample && (sample_lod || operation == TGSI_OPCODE_TXF);
        const unsigned lod = explicit_lod && !shadow ? 26 : 27;
        if (shadow && source(b, coordinate + (operation == TGSI_OPCODE_TEX2), reference_channel, 26))
            return -1;
        if (explicit_lod && source(b, coordinate + separate_lod, separate_lod ? 0 : 3, lod))
            return -1;
        texture_word(b, 3, 2, 0, shadow ? 26 : 27, lod);
        if (shadow && explicit_lod) splat(b, 27, 0);
        if (multisample && source(b, coordinate, 3, 26))
            return -1;
        texture_word(b, 3, 3, 0, multisample ? 26 : 27, 27);
        uint32_t offset;
        if (!opengpu_checked_texel_offset(in, b->imm, b->nimm, &offset))
            return -1;
        if (offset) splat(b, 26, offset);
        for (unsigned pair = 4; pair < 8; ++pair)
            texture_word(b, 3, pair, 0, 27, pair == 6 && offset ? 26 : 27);
        if (sample_lod || shadow)
            splat(b, 27, (sample_lod ? 1u : 0u) | (shadow ? 4u : 0u));
    }
    if (sampler->Register.Indirect) {
        if (!(b->addr_defined & (1u << OPENGPU_CHECKED_SAMPLER_ADDRESS)))
            return -1;
        splat(b, 29, unit);
        texture_word(b, OPENGPU_SIX_STAGE_TEXTURE_ARRAY_SELECT_FUNCTION, 0, 26, SAMPLER_ADDRESS_VECTOR, 29);
    } else splat(b, 26, unit);
    /* The coordinates, control and unit have all been captured. Unlike
     * vector ALU operands, no channel still needs the old destination. */
    const struct tgsi_dst_register *dst = &in->Dst[0].Register;
    for (unsigned component = 0; component < 4; ++component) {
        if (!(mask & (1u << component)))
            continue;
        unsigned result = 22 + component;
        if (b->compact_sources && dst->File == TGSI_FILE_TEMPORARY) {
            result = temp_register(b, dst->Index, component);
            if (!result)
                return -1;
        }
        texture_word(b, function, opengpu_checked_texture_result_component(target, function, shadow, component),
            result, 26, 27);
    }
    return 0;
}
static int instruction(struct builder *b,const struct tgsi_full_instruction *in){
    /* The compact TES retry can keep the checked v28 across instructions.
     * An address-register update or a UCMP scratch write invalidates it. */
    if(!b->compact_sources)b->vertex_cached=0;
    unsigned op=in->Instruction.Opcode;
    unsigned texture=opengpu_checked_texture_function(op);
    if(op==TGSI_OPCODE_BARRIER){if(b->p.layout.stage!=4||b->depth||in->Instruction.NumSrcRegs||in->Instruction.NumDstRegs)return -1;
        word(b,0x0b);
        b->sample_state.opcode=0;
        b->p.barriers++;
        return 0;
        }
    unsigned count=1,fn=0,f3=0,compare=0,convert=99;
    switch(op){case TGSI_OPCODE_MOV:case TGSI_OPCODE_UARL:case TGSI_OPCODE_INEG:break;
    case TGSI_OPCODE_RCP:if(!b->texture)return -1;break;
    case TGSI_OPCODE_TEX:case TGSI_OPCODE_TEX2:case TGSI_OPCODE_TXL:case TGSI_OPCODE_TXL2:
    case TGSI_OPCODE_TXF:case TGSI_OPCODE_TXF_LZ:
    case TGSI_OPCODE_TXQ:case TGSI_OPCODE_TG4:count=opengpu_checked_texture_sources(op);break;
    case TGSI_OPCODE_U2F:case TGSI_OPCODE_I2F:case TGSI_OPCODE_F2U:case TGSI_OPCODE_F2I:
        /* Explicit linked dialect only; old entry-point acceptance is frozen. */
        if(!b->packing[0]||!b->packing[1])return -1;
        convert=op==TGSI_OPCODE_U2F?2:op==TGSI_OPCODE_I2F?3:op==TGSI_OPCODE_F2U?6:7;break;
    case TGSI_OPCODE_UCMP:if((b->p.layout.stage!=4&&b->p.layout.stage!=5)||(b->p.layout.version!=2&&b->p.layout.version!=3))return -1;count=3;break;
    case TGSI_OPCODE_MAD:case TGSI_OPCODE_FMA:count=3;break;
    case TGSI_OPCODE_UADD:count=2;
    break;
    case TGSI_OPCODE_UMIN:count=2;fn=0x04;break;
    case TGSI_OPCODE_IMIN:count=2;fn=0x05;break;
    case TGSI_OPCODE_UMAX:count=2;fn=0x06;break;
    case TGSI_OPCODE_IMAX:count=2;fn=0x07;break;
    case TGSI_OPCODE_UMUL:count=2;
    fn=0x25;
    f3=2;
    break;
    case TGSI_OPCODE_IMUL_HI:count=2;fn=0x27;f3=2;break;
    case TGSI_OPCODE_UMUL_HI:count=2;fn=0x24;f3=2;break;
    case TGSI_OPCODE_XOR:count=2;
    fn=11;
    break;
    case TGSI_OPCODE_AND:count=2;
    fn=9;
    break;
    case TGSI_OPCODE_OR:count=2;
    fn=10;
    break;
    case TGSI_OPCODE_SHL:count=2;
    fn=0x25;
    break;
    case TGSI_OPCODE_USHR:count=2;
    fn=0x28;
    break;
    case TGSI_OPCODE_ADD:count=2;
    f3=1;
    break;
    case TGSI_OPCODE_MUL:count=2;
    fn=0x24;
    f3=1;
    break;
    case TGSI_OPCODE_ISLT:count=2;
    fn=0x1b;
    compare=1;
    break;
    case TGSI_OPCODE_USLT:count=2;
    fn=0x1a;
    compare=1;
    break;
    case TGSI_OPCODE_USEQ:count=2;
    fn=0x18;
    compare=1;
    break;
    default:return -1;
    }
    const struct tgsi_dst_register *d=&in->Dst[0].Register;
    int i=d->Index;
    unsigned mask=d->WriteMask;
    if(in->Instruction.NumSrcRegs!=count||in->Instruction.NumDstRegs!=1||i<0||i>=(d->File==TGSI_FILE_OUTPUT?SEMANTICS:REGS)||!mask)return -1;
    if(op==TGSI_OPCODE_UARL){if(d->File!=TGSI_FILE_ADDRESS||mask!=1||!(b->addr_decl&(1u<<i))||d->Dimension)return -1;
        if(source(b,&in->Src[0],0,i==OPENGPU_CHECKED_SAMPLER_ADDRESS?SAMPLER_ADDRESS_VECTOR:20+i))return -1;
        if(b->vertex_indirect&&b->vertex_register==(unsigned)i)b->vertex_cached=0;
        b->addr_defined|=1u<<i;
        return 0;
        }
    if(d->File!=TGSI_FILE_TEMPORARY&&d->File!=TGSI_FILE_OUTPUT)return -1;
    unsigned declared=d->File==TGSI_FILE_TEMPORARY?b->temp[i]:b->output[d->Dimension][i].mask;
    if(mask&~declared)return -1;
    /* The compact retry can write a single channel in place. Multi-channel
     * instructions must read every original component before overwriting any.
     * UCMP also stages its false value before reading the comparison operands. */
    /* A fused operation reads its old destination. Always stage the bias
     * in v22..v25 so a compact destination cannot clobber a multiplier. */
    const bool fused=op==TGSI_OPCODE_MAD||op==TGSI_OPCODE_FMA;
    const unsigned direct_temp=b->compact_sources&&d->File==TGSI_FILE_TEMPORARY&&
        (texture||(!(mask&(mask-1))&&op!=TGSI_OPCODE_UCMP&&!fused));
    if(texture&&texture_instruction(b,in,mask))return -1;
    if(op==TGSI_OPCODE_RCP){
        if(source(b,in->Src,0,26))return -1;
        splat(b,27,0x3f800000u);
        word(b,vec(0x20,1,26,26,27)); /* vfdiv.vv v26, v27, v26 */
    }
    for(unsigned c=0;!texture&&c<4;c++)if(mask&(1u<<c)){
        unsigned lhs=26,rhs=27;
        if(op!=TGSI_OPCODE_RCP&&operand(b,&in->Src[0],c,&lhs))return -1;
        const unsigned dest=direct_temp?temp_register(b,i,c):22+c;
        if(!dest)return -1;
        if(op==TGSI_OPCODE_MOV||op==TGSI_OPCODE_RCP){if(dest!=lhs)copy(b,dest,lhs);}
        else if (op == TGSI_OPCODE_INEG) {
            splat(b, 27, 0);
            word(b, vec(0x02, 0, dest, lhs, 27)); /* vsub.vv */
        }
        else if(convert!=99)word(b,vec(0x12,1,dest,convert,lhs));
        else {if(operand(b,&in->Src[1],c,&rhs))return -1;
            if(op==TGSI_OPCODE_UCMP){
                if(source(b,&in->Src[2],c,28))return -1;
                b->vertex_cached=0; /* v28 now holds the false operand. */
                copy(b,22+c,28); /* Define old vd independently of prior ops. */
                word(b,vec(0x19,3,0,0,lhs)); /* vmsne.vi condition,0 */
                word(b,vec(23,0,22+c,rhs,28)&~(1u<<25));
            }
            else if(fused){
                /* NIR ffma also reaches the linked stages as TGSI MAD.
                 * Patch reads may use v28/v29 while fetching the bias. */
                if(source(b,&in->Src[2],c,dest))return -1;
                word(b,vec(0x2c,1,dest,rhs,lhs)); /* vfmacc.vv */
            }
            else if(compare){word(b,vec(fn,0,0,rhs,lhs));
            splat(b,dest,0);
            word(b,vec(23,3,dest,31,dest)&~(1u<<25));
            }
            else word(b,vec(fn,f3,dest,rhs,lhs));
            }
    }
    for(unsigned c=0;c<4;c++)if(mask&(1u<<c)){
        if(d->File==TGSI_FILE_TEMPORARY){
            const unsigned dest=temp_register(b,i,c);
            if(!dest)return -1;
            if(!direct_temp)copy(b,dest,22+c);
            b->defined[i]|=1u<<c;
        }else{unsigned off,pp,tl;
        if(b->packing[1] ? packed_component(b->packing[1],b->output[d->Dimension][i],c,&off,&pp,&tl) :
            component(b->output[d->Dimension][i],b->p.layout.output_position,c,&off,&pp,&tl))return -1;
            if(b->p.layout.stage==4){
                if((pp&&!tl&&off>=b->p.layout.patch_components)||(!pp&&!tl&&off>=b->p.layout.output_components))return -1;
                if(d->Indirect){if(dynamic_store(b,&in->Dst[0],off,pp,tl))return -1;}
                else {if(vertex(b,d->Dimension,&in->Dst[0].Dimension,&in->Dst[0].DimIndirect,28))return -1;
                    splat(b,29,(off<<3)|1|pp<<1|tl<<2);}
                /* Bounds scratch may replace v0: capture params only after it,
                 * then issue the store under the same actual side-effect mask. */
                word(b,patch(20,0,22+c,0));
                word(b,patch(22,0,28,29));
            }else{if(pp||tl||d->Dimension||b->depth||off>=b->p.layout.output_components)return -1;
                word(b,vec(16,2,12,0,22+c));
                scalar(b,11,off);
                word(b,geo(33,0,11,12));
                }
            if(!pp&&!tl)b->p.output_mask|=UINT64_C(1)<<off;
        }
    }return 0;
}
static uint32_t branch(unsigned f,unsigned a,unsigned z,unsigned bytes){return ((bytes>>12)&1)<<31|((bytes>>5)&63)<<25|z<<20|a<<15|f<<12|((bytes>>1)&15)<<8|((bytes>>11)&1)<<7|0x5b;
}
struct node {struct tgsi_full_instruction in;
unsigned alt,end;
};
static void find_last_temp_uses(struct builder *b,const struct node *nodes,unsigned count){
    for(unsigned index=0;index<count;index++){
        const struct tgsi_full_instruction *in=&nodes[index].in;
        for(unsigned src=0;src<in->Instruction.NumSrcRegs;src++){
            const struct tgsi_src_register *r=&in->Src[src].Register;
            if(r->File==TGSI_FILE_TEMPORARY&&(unsigned)r->Index<REGS)
                for(unsigned c=0;c<4;c++)b->last_temp_use[r->Index][swizzle(r,c)]=index;
        }
        if (in->Instruction.Texture && in->Texture.NumOffsets == 1) {
            const struct tgsi_texture_offset *offset = in->TexOffsets;
            if (offset->File == TGSI_FILE_TEMPORARY && (unsigned)offset->Index < REGS) {
                b->last_temp_use[offset->Index][offset->SwizzleX] = index;
                b->last_temp_use[offset->Index][offset->SwizzleY] = index;
            }
        }
        if(in->Instruction.NumDstRegs){
            const struct tgsi_dst_register *r=&in->Dst[0].Register;
            if(r->File==TGSI_FILE_TEMPORARY&&(unsigned)r->Index<REGS)
                for(unsigned c=0;c<4;c++)if(r->WriteMask&(1u<<c))b->last_temp_use[r->Index][c]=index;
        }
    }
}
static int span(struct builder *b,const struct node *nodes,unsigned start,unsigned end){
    b->sample_state.opcode=0;
    for(unsigned i=start;i<end;i++){
        b->instruction_index=i;
        if(nodes[i].in.Instruction.Opcode!=TGSI_OPCODE_UIF){if(instruction(b,&nodes[i].in))return -1;
        continue;
        }
        if(b->p.layout.stage!=4||b->depth>=4||source(b,&nodes[i].in.Src[0],0,26))return -1;
        splat(b,27,0);
        unsigned sync=b->p.words;
        word(b,0);
        word(b,0);
        unsigned before[32],yes[32],addr=b->addr_defined;
        memcpy(before,b->defined,sizeof(before));
        unsigned a=nodes[i].alt,e=nodes[i].end;
        b->depth++;
        if(span(b,nodes,i+1,a<e?a:e))return -1;
        word(b,0x205b);
        unsigned taken=b->p.words;
        memcpy(yes,b->defined,sizeof(yes));
        unsigned addr_yes=b->addr_defined;
        memcpy(b->defined,before,sizeof(before));
        b->addr_defined=addr;
        if(a<e&&span(b,nodes,a+1,e))return -1;
        word(b,0x205b);
        unsigned marker=b->p.words;
        word(b,0x205b);
        b->depth--;
        b->sample_state.opcode=0;
        if(b->failed)return -1;
        b->p.code[sync]=branch(3,0,0,(marker-sync)*4);
        b->p.code[sync+1]=branch(0,26,27,(taken-sync-1)*4);
        for(unsigned k=0;k<32;k++)b->defined[k]&=yes[k];
        b->addr_defined&=addr_yes;
        i=e;
    }return 0;
}
static int emit_attempt(const void *tokens,unsigned n,const struct opengpu_native_tess_layout *layout,
    const struct opengpu_native_tess_input_map *map,const struct opengpu_native_tess_packing *pin,
    const struct opengpu_native_tess_packing *pout,struct opengpu_native_tess_program *out,unsigned next_stage,
    unsigned compact_sources,const struct opengpu_native_tess_texture_link *texture){
    if(!layout||!out||(layout->version!=1&&layout->version!=2&&layout->version!=3)||(layout->stage!=4&&layout->stage!=5)||!layout->capacity||layout->capacity>128||
        !layout->input_vertices||layout->input_vertices>32||!layout->output_vertices||layout->output_vertices>32||
        layout->output_vertices>layout->capacity||layout->input_components>64||layout->output_components>64||
        layout->input_position>1||layout->output_position>1||(layout->stage==5&&!layout->output_position)||layout->patch_components>120||((layout->version==1||layout->stage==4)&&layout->output_vertices*layout->output_components+layout->patch_components>2048)||
        packets(tokens,n,layout->stage,layout->stage==5&&(layout->version==2||layout->version==3),
            layout->stage==4&&layout->version==3&&pin&&pout&&map,texture!=NULL))return -1;
    struct builder b={0};
    b.p.layout=*layout;b.packing[0]=pin;b.packing[1]=pout;
    b.compact_sources=compact_sources;b.texture=texture;
    if(map){if(layout->stage==5)b.p.input_map=*map;else b.p.output_map=*map;}
    b.next=2;
    struct tgsi_parse_context parse;
    struct node nodes[256];
    unsigned count=0,stack[4],depth=0;
    word(&b,0x0104f057);
     /* full e32m1 using actual x9 */
    if(tgsi_parse_init(&parse,tokens)!=TGSI_PARSE_OK)return -1;
    while(!tgsi_parse_end_of_tokens(&parse)){
        if(b.ended){b.failed=1;
        break;
        }tgsi_parse_token(&parse);
        int ret=0;
        switch(parse.FullToken.Token.Type){
        case TGSI_TOKEN_TYPE_DECLARATION:ret=declaration(&b,&parse.FullToken.FullDeclaration);
        break;
        case TGSI_TOKEN_TYPE_IMMEDIATE:if(b.nimm==64){ret=-1;
        break;
        }for(unsigned c=0;c<4;c++)b.imm[b.nimm][c]=parse.FullToken.FullImmediate.u[c].Uint;
        b.nimm++;
        break;
        case TGSI_TOKEN_TYPE_PROPERTY:{unsigned name=parse.FullToken.FullProperty.Property.PropertyName,v=parse.FullToken.FullProperty.u[0].Data;
            unsigned bit=0;
            switch(name){
            case TGSI_PROPERTY_TCS_VERTICES_OUT:bit=1;break;
            case TGSI_PROPERTY_TES_PRIM_MODE:bit=2;break;
            case TGSI_PROPERTY_TES_SPACING:bit=4;break;
            case TGSI_PROPERTY_TES_VERTEX_ORDER_CW:bit=8;break;
            case TGSI_PROPERTY_TES_POINT_MODE:bit=16;break;
            case TGSI_PROPERTY_NEXT_SHADER:bit=32;break;
            default:ret=-1;break;
            }
            if(b.properties&bit)ret=-1;
            b.properties|=bit;
            if(layout->stage==4){if(name!=TGSI_PROPERTY_TCS_VERTICES_OUT||v!=layout->output_vertices)ret=-1;
            }
            else {switch(name){case TGSI_PROPERTY_TES_PRIM_MODE:if(v!=layout->domain)ret=-1;
            break;
                case TGSI_PROPERTY_TES_SPACING:if(v!=layout->spacing)ret=-1;
                break;
                case TGSI_PROPERTY_TES_VERTEX_ORDER_CW:if(v!=layout->clockwise)ret=-1;
                break;
                case TGSI_PROPERTY_TES_POINT_MODE:if(v!=layout->point_mode)ret=-1;
                break;
                case TGSI_PROPERTY_NEXT_SHADER:if(v!=next_stage)ret=-1;
                break;
                default:ret=-1;
                }}
            break;
            }
        case TGSI_TOKEN_TYPE_INSTRUCTION:{const struct tgsi_full_instruction *in=&parse.FullToken.FullInstruction;
        unsigned op=in->Instruction.Opcode;
            if(op==TGSI_OPCODE_END){if(depth||in->Instruction.NumSrcRegs||in->Instruction.NumDstRegs)ret=-1;
            else b.ended=1;
            break;
            }
            if(count==256){ret=-1;
            break;
            }nodes[count]=(struct node){.in=*in,.alt=256,.end=256};
            if(op==TGSI_OPCODE_UIF){if(depth==4||in->Instruction.NumSrcRegs!=1||in->Instruction.NumDstRegs){ret=-1;
            break;
            }stack[depth++]=count;
            }
            else if(op==TGSI_OPCODE_ELSE){if(!depth||in->Instruction.NumSrcRegs||in->Instruction.NumDstRegs||nodes[stack[depth-1]].alt!=256){ret=-1;
            break;
            }nodes[stack[depth-1]].alt=count;
            }
            else if(op==TGSI_OPCODE_ENDIF){if(!depth||in->Instruction.NumSrcRegs||in->Instruction.NumDstRegs){ret=-1;
            break;
            }nodes[stack[--depth]].end=count;
            }
            count++;
            break;
            }
        default:ret=-1;
        }
        if(ret){b.failed=1;
        break;
        }
    }tgsi_parse_free(&parse);
    if(map&&interface_map_valid(&b,layout->stage==4))return -1;
    if(b.failed||b.properties!=(layout->stage==4?1u:62u)||!b.ended||depth)return -1;
    find_last_temp_uses(&b,nodes,count);
    /* An overflowing TCS branch cannot finish patching its branch targets.
     * Report buffer exhaustion so the linked emitter can retry it. */
    if(span(&b,nodes,0,count))return b.failed ? EMIT_LENGTH_OVERFLOW : -1;
    if(layout->stage==5){if((b.p.output_mask&15)!=15)return -1;
    word(&b,geo(35,0,0,0));
    word(&b,geo(36,0,0,0));
    }
    word(&b,0x30500073);
    if(b.failed)return EMIT_LENGTH_OVERFLOW;
    *out=b.p;
    return 0;
}
static int emit_mode(const void *tokens,unsigned n,const struct opengpu_native_tess_layout *layout,
    const struct opengpu_native_tess_input_map *map,const struct opengpu_native_tess_packing *pin,
    const struct opengpu_native_tess_packing *pout,struct opengpu_native_tess_program *out,unsigned next_stage,
    const struct opengpu_native_tess_texture_link *texture){
    int result=emit_attempt(tokens,n,layout,map,pin,pout,out,next_stage,0,texture);
    if(result==EMIT_LENGTH_OVERFLOW&&(layout->stage==5||layout->version==3))
        result=emit_attempt(tokens,n,layout,map,pin,pout,out,next_stage,1,texture);
    return result? -1 : 0;
}

static int emit(const void *tokens,unsigned n,const struct opengpu_native_tess_layout *layout,
    const struct opengpu_native_tess_input_map *map,struct opengpu_native_tess_program *out){return emit_mode(tokens,n,layout,map,NULL,NULL,out,PIPE_SHADER_FRAGMENT,NULL);}

/* Reflection is bounded independently of emission. Pair construction owns the
 * linked TCS-output -> TES-input map; this never grants task permissions. */
static int reflect(const void *tokens,unsigned n,unsigned stage,unsigned capacity,unsigned dynamic,
    unsigned patch_vertices,unsigned language,const struct opengpu_native_tess_packing *pin,
    const struct opengpu_native_tess_packing *pout,struct opengpu_native_tess_layout *out,unsigned next_stage,
    unsigned checked_texture)
{
    struct opengpu_native_tess_layout l={.version=1,.stage=stage,.capacity=capacity,
        .input_vertices=patch_vertices,.output_vertices=1};
    struct tgsi_parse_context p;
    unsigned properties=0;
    if(!out||(stage!=4&&stage!=5)||!capacity||capacity>128||!patch_vertices||patch_vertices>32||
        packets(tokens,n,stage,dynamic,stage==4&&language&&pin&&pout,checked_texture))return -1;
    /* Position presence changes the generic packing base, independent of
     * declaration order. Count applicable builtins inside the64 components. */
    if(tgsi_parse_init(&p,tokens)!=TGSI_PARSE_OK)return -1;
    while(!tgsi_parse_end_of_tokens(&p)){
        tgsi_parse_token(&p);
        if(p.FullToken.Token.Type!=TGSI_TOKEN_TYPE_DECLARATION)continue;
        const struct tgsi_full_declaration *d=&p.FullToken.FullDeclaration;
        if(d->Declaration.Semantic&&d->Semantic.Name==TGSI_SEMANTIC_POSITION){
            if(d->Declaration.File==TGSI_FILE_INPUT)l.input_position=1;
            if(d->Declaration.File==TGSI_FILE_OUTPUT)l.output_position=1;
        }
    }
    tgsi_parse_free(&p);
    if(tgsi_parse_init(&p,tokens)!=TGSI_PARSE_OK)return -1;
    int bad=0;
    while(!tgsi_parse_end_of_tokens(&p)&&!bad){
        tgsi_parse_token(&p);
        if(p.FullToken.Token.Type==TGSI_TOKEN_TYPE_PROPERTY){
            unsigned name=p.FullToken.FullProperty.Property.PropertyName,v=p.FullToken.FullProperty.u[0].Data,bit;
            switch(name){
            case TGSI_PROPERTY_TCS_VERTICES_OUT:bit=1;
            l.output_vertices=v;
            if(stage!=4)bad=1;
            break;
            case TGSI_PROPERTY_TES_PRIM_MODE:bit=2;
            l.domain=v;
            if(stage!=5)bad=1;
            break;
            case TGSI_PROPERTY_TES_SPACING:bit=4;
            l.spacing=v;
            if(stage!=5)bad=1;
            break;
            case TGSI_PROPERTY_TES_VERTEX_ORDER_CW:bit=8;
            l.clockwise=v;
            if(stage!=5||v>1)bad=1;
            break;
            case TGSI_PROPERTY_TES_POINT_MODE:bit=16;
            l.point_mode=v;
            if(stage!=5||v>1)bad=1;
            break;
            case TGSI_PROPERTY_NEXT_SHADER:bit=32;
            if(stage!=5||v!=next_stage)bad=1;
            break;
            default:bad=1;
            bit=0;
            }
            if(properties&bit)bad=1;
            properties|=bit;
        }else if(p.FullToken.Token.Type==TGSI_TOKEN_TYPE_DECLARATION){
            const struct tgsi_full_declaration *d=&p.FullToken.FullDeclaration;
            unsigned file=d->Declaration.File;
            if(file!=TGSI_FILE_INPUT&&file!=TGSI_FILE_OUTPUT)continue;
            if(!d->Declaration.Semantic||d->Range.Last>=SEMANTICS||d->Range.First>d->Range.Last){bad=1;
            break;
            }
            for(unsigned i=d->Range.First;i<=d->Range.Last;i++)for(unsigned c=0;c<4;c++)if(d->Declaration.UsageMask&(1u<<c)){
                struct semantic sem={d->Declaration.UsageMask,d->Semantic.Name,d->Semantic.Index+i-d->Range.First};
                /* TGSI reserves unused tess-level registers/channels; actual
                 * operand validation still rejects unsupported level indices. */
                if(sem.name==TGSI_SEMANTIC_TESSOUTER||sem.name==TGSI_SEMANTIC_TESSINNER)continue;
                if(language&&file==TGSI_FILE_INPUT&&sem.name==TGSI_SEMANTIC_PRIMID&&
                    !sem.index&&c==0&&!d->Declaration.Dimension)continue;
                unsigned off,pp,tl,position=file==TGSI_FILE_INPUT?l.input_position:l.output_position;
                const struct opengpu_native_tess_packing *packing=file==TGSI_FILE_INPUT?pin:pout;
                if(declared_padding(packing,sem,c))continue;
                if(packing ? packed_component(packing,sem,c,&off,&pp,&tl) : component(sem,position,c,&off,&pp,&tl)){bad=1;
                break;
                }
                unsigned *count=pp?&l.patch_components:file==TGSI_FILE_INPUT?&l.input_components:&l.output_components;
                if(*count<off+1)*count=off+1;
            }
        }
    }
    tgsi_parse_free(&p);
    if(bad||properties!=(stage==4?1u:62u)||!l.output_vertices||l.output_vertices>32||l.output_vertices>capacity||
        l.input_components>64||l.output_components>64||l.patch_components>120||
        l.output_vertices*l.output_components+l.patch_components>2048)return -1;
    *out=l;
    return 0;
}

static int no_dynamic_layout(const struct opengpu_native_tess_layout *l){
    const struct opengpu_native_tess_patch_layout zero={0};
    return l&&!l->owned_patch_reads&&!l->owned_tessellation_info&&!memcmp(&l->tes_patch_layout,&zero,sizeof(zero));
}
static int patch_layout_valid(const struct opengpu_native_tess_patch_layout *p){
    return p->input_vertices&&p->input_vertices<=32&&p->output_vertices&&p->output_vertices<=32&&
        p->input_components<=64&&p->output_components<=64&&p->patch_components<=120&&
        p->input_vertices*p->input_components<=2048&&p->output_vertices*p->output_components+p->patch_components<=2048;
}
int opengpu_native_tess_uniform_emit(const void *tokens,unsigned n,const struct opengpu_native_tess_layout *layout,
    struct opengpu_native_tess_program *out){
    if(!layout||layout->version!=1||!no_dynamic_layout(layout))return -1;
    return emit(tokens,n,layout,NULL,out);
}
int opengpu_native_tess_dynamic_emit(const void *tokens,unsigned n,const struct opengpu_native_tess_layout *l,
    const struct opengpu_native_tess_input_map *map,struct opengpu_native_tess_program *out){
    if(!l||!map||map->version!=1||map->count>64||l->version!=2||l->owned_tessellation_info||l->stage!=5||l->owned_patch_reads!=1||!patch_layout_valid(&l->tes_patch_layout)||
        l->input_vertices!=l->tes_patch_layout.input_vertices||l->output_vertices!=l->tes_patch_layout.output_vertices||
        l->input_components!=l->tes_patch_layout.output_components||l->patch_components!=l->tes_patch_layout.patch_components)return -1;
    return emit(tokens,n,l,map,out);
}
int opengpu_native_tess_uniform_reflect(const void *tokens,unsigned n,unsigned stage,unsigned capacity,
    unsigned patch_vertices,struct opengpu_native_tess_layout *out){
    return reflect(tokens,n,stage,capacity,0,patch_vertices,0,NULL,NULL,out,PIPE_SHADER_FRAGMENT,0);
}
int opengpu_native_tess_dynamic_reflect(const void *tokens,unsigned n,unsigned capacity,
    const struct opengpu_native_tess_layout *control,struct opengpu_native_tess_layout *out){
    struct opengpu_native_tess_layout l;
    if(!control||!out||control->version!=1||control->stage!=4||!no_dynamic_layout(control)||
        control->capacity!=capacity||reflect(tokens,n,5,capacity,1,control->input_vertices,0,NULL,NULL,&l,PIPE_SHADER_FRAGMENT,0))return -1;
    struct opengpu_native_tess_patch_layout p={control->input_vertices,control->input_components,
        control->output_vertices,control->output_components,control->patch_components};
    if(!patch_layout_valid(&p)||(l.input_position&&!control->output_position)||l.input_components>p.output_components||
        l.patch_components>p.patch_components)return -1;
    l.version=2;l.owned_patch_reads=1;l.tes_patch_layout=p;
    l.output_vertices=p.output_vertices;l.input_components=p.output_components;l.patch_components=p.patch_components;
    l.input_position=control->output_position;
    *out=l;return 0;
}

int opengpu_native_tess_control_emit(const void *tokens,unsigned n,const struct opengpu_native_tess_layout *layout,
    const struct opengpu_native_tess_input_map *map,struct opengpu_native_tess_program *out){
    if(!layout||layout->version!=1||layout->stage!=4||!no_dynamic_layout(layout)||!map||map->version!=1||map->count>64)return -1;
    return emit(tokens,n,layout,map,out);
}

int opengpu_native_tess_language_control_reflect(const void *tokens,unsigned n,unsigned capacity,
    unsigned patch_vertices,struct opengpu_native_tess_layout *out){
    struct opengpu_native_tess_layout l;
    if(!out||reflect(tokens,n,4,capacity,0,patch_vertices,1,NULL,NULL,&l,PIPE_SHADER_FRAGMENT,0))return -1;
    l.version=3;l.owned_tessellation_info=1;*out=l;return 0;
}
int opengpu_native_tess_language_evaluation_reflect(const void *tokens,unsigned n,unsigned capacity,
    const struct opengpu_native_tess_layout *control,struct opengpu_native_tess_layout *out){
    struct opengpu_native_tess_layout l;
    const struct opengpu_native_tess_patch_layout zero={0};
    if(!control||!out||control->version!=3||control->stage!=4||control->owned_tessellation_info!=1||
        control->owned_patch_reads||memcmp(&control->tes_patch_layout,&zero,sizeof(zero))||
        control->capacity!=capacity||reflect(tokens,n,5,capacity,1,control->input_vertices,1,NULL,NULL,&l,PIPE_SHADER_FRAGMENT,0))return -1;
    struct opengpu_native_tess_patch_layout p={control->input_vertices,control->input_components,
        control->output_vertices,control->output_components,control->patch_components};
    if(!patch_layout_valid(&p)||(l.input_position&&!control->output_position)||
        l.input_components>p.output_components||l.patch_components>p.patch_components)return -1;
    l.version=3;l.owned_tessellation_info=1;l.owned_patch_reads=1;l.tes_patch_layout=p;
    l.output_vertices=p.output_vertices;l.input_components=p.output_components;
    l.patch_components=p.patch_components;l.input_position=control->output_position;
    *out=l;return 0;
}
int opengpu_native_tess_language_emit(const void *tokens,unsigned n,
    const struct opengpu_native_tess_layout *l,const struct opengpu_native_tess_input_map *map,
    struct opengpu_native_tess_program *out){
    const struct opengpu_native_tess_patch_layout zero={0};
    if(!l||!map||map->version!=1||map->count>64||l->version!=3||
        l->owned_tessellation_info!=1)return -1;
    if(l->stage==4){
        if(l->owned_patch_reads||memcmp(&l->tes_patch_layout,&zero,sizeof(zero)))return -1;
    }else if(l->stage==5){
        if(l->owned_patch_reads!=1||!patch_layout_valid(&l->tes_patch_layout)||
            l->input_vertices!=l->tes_patch_layout.input_vertices||
            l->output_vertices!=l->tes_patch_layout.output_vertices||
            l->input_components!=l->tes_patch_layout.output_components||
            l->patch_components!=l->tes_patch_layout.patch_components)return -1;
    }else return -1;
    return emit(tokens,n,l,map,out);
}

static int linked_reflect_next(const void *tokens,unsigned n,unsigned stage,unsigned capacity,unsigned vertices,
    const struct opengpu_native_tess_packing *pin,const struct opengpu_native_tess_packing *pout,
    struct opengpu_native_tess_layout *out,unsigned next_stage,unsigned checked_texture){
    struct opengpu_native_tess_layout l;
    if(!packing_valid(pin)||!packing_valid(pout)||!out||
       reflect(tokens,n,stage,capacity,stage==5,vertices,1,pin,pout,&l,next_stage,checked_texture))return -1;
    l.version=3;l.owned_tessellation_info=1;
    l.input_components=pin->vertex_components;l.output_components=pout->vertex_components;
    l.patch_components=stage==4?pout->patch_components:pin->patch_components;
    l.input_position=pin->position;l.output_position=pout->position;
    if(l.input_vertices*l.input_components>2048 || (stage==4&&l.output_vertices*l.output_components+l.patch_components>2048))return -1;
    *out=l;return 0;
}
static int linked_emit_next(const void *tokens,unsigned n,const struct opengpu_native_tess_layout *l,
    const struct opengpu_native_tess_input_map *proof,const struct opengpu_native_tess_packing *pin,
    const struct opengpu_native_tess_packing *pout,struct opengpu_native_tess_program *out,unsigned next_stage,
    const struct opengpu_native_tess_texture_link *texture){
    struct opengpu_native_tess_packing checked;
    if(!l||!proof||!packing_valid(pin)||!packing_valid(pout)||opengpu_native_tess_pack(proof,&checked)||l->version!=3||l->owned_tessellation_info!=1||
       l->input_components!=pin->vertex_components||l->output_components!=pout->vertex_components||
       l->input_position!=pin->position||l->output_position!=pout->position)return -1;
    if(l->stage==4){if(l->owned_patch_reads||l->patch_components!=pout->patch_components)return -1;}
    else if(l->stage==5){if(l->owned_patch_reads!=1||l->patch_components!=pin->patch_components||
        !patch_layout_valid(&l->tes_patch_layout)||l->tes_patch_layout.output_components!=pin->vertex_components||
        l->tes_patch_layout.patch_components!=pin->patch_components)return -1;}
    else return -1;
    return emit_mode(tokens,n,l,proof,pin,pout,out,next_stage,texture);
}

int opengpu_native_tess_linked_reflect(const void *t,unsigned n,unsigned stage,unsigned capacity,unsigned vertices,
 const struct opengpu_native_tess_packing *in,const struct opengpu_native_tess_packing *out,struct opengpu_native_tess_layout *l){
 return linked_reflect_next(t,n,stage,capacity,vertices,in,out,l,PIPE_SHADER_FRAGMENT,0);
}
int opengpu_native_tess_linked_emit(const void *t,unsigned n,const struct opengpu_native_tess_layout *l,
 const struct opengpu_native_tess_input_map *proof,const struct opengpu_native_tess_packing *in,const struct opengpu_native_tess_packing *out,struct opengpu_native_tess_program *p){
 return linked_emit_next(t,n,l,proof,in,out,p,PIPE_SHADER_FRAGMENT,NULL);
}
int opengpu_native_tess_geometry_reflect(const void *t,unsigned n,unsigned capacity,unsigned vertices,
 const struct opengpu_native_tess_packing *in,const struct opengpu_native_tess_packing *out,struct opengpu_native_tess_layout *l){
 return linked_reflect_next(t,n,5,capacity,vertices,in,out,l,PIPE_SHADER_GEOMETRY,0);
}
int opengpu_native_tess_geometry_emit(const void *t,unsigned n,const struct opengpu_native_tess_layout *l,
 const struct opengpu_native_tess_input_map *proof,const struct opengpu_native_tess_packing *in,const struct opengpu_native_tess_packing *out,struct opengpu_native_tess_program *p){
 if(!l||l->stage!=5)return -1;
 return linked_emit_next(t,n,l,proof,in,out,p,PIPE_SHADER_GEOMETRY,NULL);
}

int opengpu_native_tess_texture_reflect(const void *tokens, unsigned count, unsigned stage,
    unsigned capacity, unsigned vertices, const struct opengpu_native_tess_packing *input,
    const struct opengpu_native_tess_packing *output, unsigned next_stage,
    struct opengpu_native_tess_layout *layout)
{
    if (next_stage != PIPE_SHADER_FRAGMENT && next_stage != PIPE_SHADER_GEOMETRY)
        return -1;
    return linked_reflect_next(tokens, count, stage, capacity, vertices, input, output,
                                layout, next_stage, 1);
}

int opengpu_native_tess_texture_emit(const void *tokens, unsigned count,
    const struct opengpu_native_tess_layout *layout, const struct opengpu_native_tess_input_map *proof,
    const struct opengpu_native_tess_packing *input, const struct opengpu_native_tess_packing *output,
    unsigned next_stage, const struct opengpu_native_tess_texture_link *texture,
    struct opengpu_native_tess_program *program)
{
    if (!opengpu_checked_texture_link(texture) ||
        (next_stage != PIPE_SHADER_FRAGMENT && next_stage != PIPE_SHADER_GEOMETRY))
        return -1;
    return linked_emit_next(tokens, count, layout, proof, input, output, program,
                            next_stage, texture);
}
