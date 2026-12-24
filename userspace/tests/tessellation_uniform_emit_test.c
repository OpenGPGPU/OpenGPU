/* SPDX-License-Identifier: MIT */
/* Supplemental parser/admission tests with actual Mesa builders/parser. These
 * hand-built tokens are NOT original ESSL or GPU execution evidence. */
#include "opengpu_native_tess_uniform_emit.h"
#include "opengpu_native_texture_tgsi.h"
#include "pipe/p_defines.h"
#include "tgsi/tgsi_build.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
struct builder {struct tgsi_token t[1024];struct tgsi_header *h;};
static unsigned io_copy,level_placeholder,language_simt;
#define APPEND(b,f,v) assert(f(&(v),(b)->t+(b)->h->HeaderSize+(b)->h->BodySize,(b)->h,1024-(b)->h->HeaderSize-(b)->h->BodySize))
static void property(struct builder *b,unsigned name,unsigned value)
{
    struct tgsi_full_property p=tgsi_default_full_property();p.Property.NrTokens=2;p.Property.PropertyName=name;p.u[0].Data=value;APPEND(b,tgsi_build_full_property,p);
}
static void declaration(struct builder *b,unsigned file,unsigned index,unsigned semantic,unsigned slot)
{
    struct tgsi_full_declaration d=tgsi_default_full_declaration();d.Declaration.File=file;d.Range.First=d.Range.Last=index;
    if(file==TGSI_FILE_CONSTANT){d.Declaration.Dimension=1;d.Dim.Index2D=slot;d.Range.First=0;}
    else {d.Declaration.Semantic=1;d.Semantic.Name=semantic;if(semantic==TGSI_SEMANTIC_GENERIC)d.Semantic.Index=15;}
    APPEND(b,tgsi_build_full_declaration,d);
}
static void build(struct builder *b,unsigned stage,unsigned slot,unsigned vec4)
{
    memset(b,0,sizeof(*b));b->h=(void *)b->t;*b->h=tgsi_build_header();
    struct tgsi_processor p=tgsi_build_processor(stage==4?PIPE_SHADER_TESS_CTRL:PIPE_SHADER_TESS_EVAL,b->h);memcpy(b->t+1,&p,4);
    if(stage==4)property(b,TGSI_PROPERTY_TCS_VERTICES_OUT,32);
    else {
        property(b,TGSI_PROPERTY_TES_PRIM_MODE,1);property(b,TGSI_PROPERTY_TES_SPACING,2);
        property(b,TGSI_PROPERTY_TES_VERTEX_ORDER_CW,0);property(b,TGSI_PROPERTY_TES_POINT_MODE,0);property(b,TGSI_PROPERTY_NEXT_SHADER,PIPE_SHADER_FRAGMENT);
    }
    declaration(b,TGSI_FILE_OUTPUT,0,io_copy&&stage==4?TGSI_SEMANTIC_GENERIC:TGSI_SEMANTIC_POSITION,0);
    declaration(b,TGSI_FILE_INPUT,0,TGSI_SEMANTIC_GENERIC,0);
    declaration(b,TGSI_FILE_CONSTANT,vec4,0,slot);
    if(level_placeholder){
        struct tgsi_full_declaration d=tgsi_default_full_declaration();d.Declaration.File=TGSI_FILE_OUTPUT;
        d.Declaration.Semantic=1;d.Range.First=d.Range.Last=4;d.Semantic.Name=TGSI_SEMANTIC_TESSOUTER;d.Semantic.Index=1;
        APPEND(b,tgsi_build_full_declaration,d);
    }
    struct tgsi_full_instruction i=tgsi_default_full_instruction();i.Instruction.Opcode=TGSI_OPCODE_MOV;i.Instruction.NumDstRegs=i.Instruction.NumSrcRegs=1;
    i.Dst[0].Register.File=TGSI_FILE_OUTPUT;i.Dst[0].Register.WriteMask=15;i.Dst[0].Register.Dimension=stage==4;
    i.Src[0].Register.File=io_copy?TGSI_FILE_INPUT:TGSI_FILE_CONSTANT;i.Src[0].Register.Index=io_copy?0:vec4;i.Src[0].Register.Dimension=1;i.Src[0].Dimension.Index=io_copy?0:slot;
    i.Src[0].Register.SwizzleX=i.Src[0].Register.SwizzleY=i.Src[0].Register.SwizzleZ=i.Src[0].Register.SwizzleW=3;
    APPEND(b,tgsi_build_full_instruction,i);
    i=tgsi_default_full_instruction();i.Instruction.Opcode=TGSI_OPCODE_END;i.Instruction.NumDstRegs=i.Instruction.NumSrcRegs=0;APPEND(b,tgsi_build_full_instruction,i);
}
static void rejected(struct builder *b,unsigned n,struct opengpu_native_tess_layout l)
{
    struct opengpu_native_tess_program out,saved;memset(&out,0xa5,sizeof(out));saved=out;
    assert(opengpu_native_tess_uniform_emit(b->t,n,&l,&out));assert(!memcmp(&out,&saved,sizeof(out)));
}
static void old_vs_isolation(void)
{
    struct builder b={0};b.h=(void *)b.t;*b.h=tgsi_build_header();
    struct tgsi_processor p=tgsi_build_processor(PIPE_SHADER_VERTEX,b.h);memcpy(b.t+1,&p,4);
    property(&b,TGSI_PROPERTY_NEXT_SHADER,PIPE_SHADER_FRAGMENT);
    declaration(&b,TGSI_FILE_OUTPUT,0,TGSI_SEMANTIC_POSITION,0);
    declaration(&b,TGSI_FILE_CONSTANT,255,0,0);
    struct tgsi_full_instruction i=tgsi_default_full_instruction();
    i.Instruction.Opcode=TGSI_OPCODE_MOV;i.Instruction.NumDstRegs=i.Instruction.NumSrcRegs=1;
    i.Dst[0].Register.File=TGSI_FILE_OUTPUT;i.Dst[0].Register.WriteMask=15;
    i.Src[0].Register.File=TGSI_FILE_CONSTANT;i.Src[0].Register.Dimension=1;i.Src[0].Register.Index=255;
    APPEND(&b,tgsi_build_full_instruction,i);
    i.Instruction.Opcode=TGSI_OPCODE_UMIN;i.Instruction.NumSrcRegs=2;
    i.Src[1]=i.Src[0];i.Src[1].Register.Index=254;
    APPEND(&b,tgsi_build_full_instruction,i);
    i.Instruction.NumSrcRegs=1;
    i.Instruction.Opcode=TGSI_OPCODE_F2U;
    i.Src[0].Register.Absolute=1;
    APPEND(&b,tgsi_build_full_instruction,i);
    i.Instruction.Opcode=TGSI_OPCODE_F2I;
    i.Src[0].Register.Negate=1;
    APPEND(&b,tgsi_build_full_instruction,i);
    i=tgsi_default_full_instruction();i.Instruction.Opcode=TGSI_OPCODE_END;i.Instruction.NumDstRegs=i.Instruction.NumSrcRegs=0;APPEND(&b,tgsi_build_full_instruction,i);
    struct opengpu_native_uniform_program old,next,sentinel;struct opengpu_native_uniform_layout l,ln;
    assert(!opengpu_native_uniform_compile(b.t,0,128,&l,&old));
    memset(&sentinel,0xa5,sizeof(sentinel));next=sentinel;
    assert(opengpu_native_vertex_tess_compile(b.t,128,&ln,&next));assert(!memcmp(&next,&sentinel,sizeof(next)));
    uint32_t value=PIPE_SHADER_TESS_CTRL;memcpy(b.t+3,&value,4);
    assert(opengpu_native_uniform_compile(b.t,0,128,&ln,&next));assert(!memcmp(&next,&sentinel,sizeof(next)));
    assert(!opengpu_native_vertex_tess_compile(b.t,128,&ln,&next));
    assert(!memcmp(&l,&ln,sizeof(l))&&!memcmp(&old,&next,sizeof(old)));
}
static void dynamic_guards(void)
{
    struct builder b;io_copy=1;build(&b,5,0,255);io_copy=0;
    unsigned n=b.h->HeaderSize+b.h->BodySize;
    struct opengpu_native_tess_layout l={.version=2,.stage=5,.capacity=128,
        .input_vertices=32,.output_vertices=32,.input_components=64,.output_components=4,
        .output_position=1,.domain=1,.spacing=2,.owned_patch_reads=1,
        .tes_patch_layout={32,64,32,64,0}};
    struct opengpu_native_tess_input_map m={.version=1,.count=1,
        .spans={{0,1,1,TGSI_SEMANTIC_GENERIC,15,15,0}}};
    struct opengpu_native_tess_program p,saved;
    assert(!opengpu_native_tess_dynamic_emit(b.t,n,&l,&m,&p));saved=p;
    l.owned_tessellation_info=1;assert(opengpu_native_tess_dynamic_emit(b.t,n,&l,&m,&p));assert(!memcmp(&p,&saved,sizeof(p)));l.owned_tessellation_info=0;
    assert(!p.selection_count);
    for(unsigned i=0;i<61;i++){struct opengpu_native_tess_selection z={0};assert(!memcmp(p.selections+i,&z,sizeof(z)));}
    for(unsigned mode=0;mode<8;mode++){
        struct opengpu_native_tess_layout bad=l;
        struct opengpu_native_tess_input_map map=m;
        switch(mode){
        case 0:map.count=65;break;
        case 1:map.version=2;break;
        case 2:map.spans[1]=map.spans[0];break; /* unused tail must be zero */
        case 3:map.spans[0].compact=1;break; /* generic cannot forge a compact level */
        case 4:map.spans[0].index=14;break; /* actual semantic mismatch */
        case 5:bad.owned_patch_reads=0;break;
        case 6:bad.tes_patch_layout.patch_components=1;break; /* 2049 */
        case 7:bad.stage=4;break;
        }
        assert(opengpu_native_tess_dynamic_emit(b.t,n,&bad,&map,&p));assert(!memcmp(&p,&saved,sizeof(p)));
    }
    assert(opengpu_native_tess_uniform_emit(b.t,n,&l,&p));assert(!memcmp(&p,&saved,sizeof(p)));
}
/* Literal TGSI regression: UCMP is the first producer of result scratch, so
 * its validity cannot depend on a previous compare/MOV defining old vd. */
static struct opengpu_native_tess_program first_ucmp(void)
{
    struct builder b={0};b.h=(void *)b.t;*b.h=tgsi_build_header();
    struct tgsi_processor processor=tgsi_build_processor(PIPE_SHADER_TESS_EVAL,b.h);memcpy(b.t+1,&processor,4);
    property(&b,TGSI_PROPERTY_TES_PRIM_MODE,1);property(&b,TGSI_PROPERTY_TES_SPACING,2);
    property(&b,TGSI_PROPERTY_TES_VERTEX_ORDER_CW,0);property(&b,TGSI_PROPERTY_TES_POINT_MODE,0);property(&b,TGSI_PROPERTY_NEXT_SHADER,PIPE_SHADER_FRAGMENT);
    declaration(&b,TGSI_FILE_OUTPUT,0,TGSI_SEMANTIC_POSITION,0);
    declaration(&b,TGSI_FILE_INPUT,0,TGSI_SEMANTIC_GENERIC,0);
    declaration(&b,TGSI_FILE_CONSTANT,0,0,0);
    struct tgsi_full_instruction i=tgsi_default_full_instruction();i.Instruction.Opcode=TGSI_OPCODE_UCMP;i.Instruction.NumDstRegs=1;i.Instruction.NumSrcRegs=3;
    i.Dst[0].Register.File=TGSI_FILE_OUTPUT;i.Dst[0].Register.WriteMask=15;
    for(unsigned j=0;j<3;j++){
        i.Src[j].Register.File=TGSI_FILE_CONSTANT;i.Src[j].Register.Dimension=1;
        i.Src[j].Register.SwizzleX=i.Src[j].Register.SwizzleY=i.Src[j].Register.SwizzleZ=i.Src[j].Register.SwizzleW=j;
    }
    APPEND(&b,tgsi_build_full_instruction,i);
    i=tgsi_default_full_instruction();i.Instruction.Opcode=TGSI_OPCODE_END;i.Instruction.NumDstRegs=i.Instruction.NumSrcRegs=0;APPEND(&b,tgsi_build_full_instruction,i);
    struct opengpu_native_tess_layout l={.version=2,.stage=5,.capacity=128,
        .input_vertices=32,.output_vertices=32,.input_components=64,.output_components=4,
        .output_position=1,.domain=1,.spacing=2,.owned_patch_reads=1,
        .tes_patch_layout={32,64,32,64,0}};
    struct opengpu_native_tess_input_map m={.version=1,.count=1,.spans={{0,1,1,TGSI_SEMANTIC_GENERIC,15,15,0}}};
    struct opengpu_native_tess_program p;
    assert(!opengpu_native_tess_dynamic_emit(b.t,b.h->HeaderSize+b.h->BodySize,&l,&m,&p));
    unsigned selects=0;
    for(unsigned at=0;at<p.words;at++){
        uint32_t w=p.code[at];unsigned rd=w>>7&31;
        if((w&127)==0x57 && w>>26==23 && !(w&(1u<<25)) && (w>>12&7)==0){
            assert(rd>=22&&rd<=25&&at>=2);
            assert(p.code[at-2]==(1u<<25|28u<<20|4u<<12|rd<<7|0x57));
            selects++;
        }
    }
    assert(selects==4);
    return p;
}
static void language_build(struct builder *b,unsigned stage,unsigned file,unsigned semantic_index,
    unsigned channel,unsigned dimension){
    memset(b,0,sizeof(*b));b->h=(void *)b->t;*b->h=tgsi_build_header();
    struct tgsi_processor p=tgsi_build_processor(stage==4?PIPE_SHADER_TESS_CTRL:PIPE_SHADER_TESS_EVAL,b->h);memcpy(b->t+1,&p,4);
    if(stage==4)property(b,TGSI_PROPERTY_TCS_VERTICES_OUT,32);
    else {property(b,TGSI_PROPERTY_TES_PRIM_MODE,1);property(b,TGSI_PROPERTY_TES_SPACING,2);
        property(b,TGSI_PROPERTY_TES_VERTEX_ORDER_CW,0);property(b,TGSI_PROPERTY_TES_POINT_MODE,0);
        property(b,TGSI_PROPERTY_NEXT_SHADER,PIPE_SHADER_FRAGMENT);}
    declaration(b,TGSI_FILE_OUTPUT,0,TGSI_SEMANTIC_POSITION,0);
    declaration(b,TGSI_FILE_INPUT,0,TGSI_SEMANTIC_GENERIC,0);
    struct tgsi_full_declaration d=tgsi_default_full_declaration();
    d.Declaration.File=file;d.Declaration.Semantic=1;d.Declaration.UsageMask=1;
    d.Range.First=d.Range.Last=1;d.Semantic.Name=TGSI_SEMANTIC_PRIMID;d.Semantic.Index=semantic_index;
    APPEND(b,tgsi_build_full_declaration,d);
    struct tgsi_full_instruction i=tgsi_default_full_instruction();i.Instruction.Opcode=TGSI_OPCODE_MOV;
    i.Instruction.NumDstRegs=i.Instruction.NumSrcRegs=1;i.Dst[0].Register.File=TGSI_FILE_OUTPUT;
    i.Dst[0].Register.WriteMask=15;i.Dst[0].Register.Dimension=stage==4;
    i.Src[0].Register.File=file;i.Src[0].Register.Index=1;i.Src[0].Register.Dimension=dimension;
    i.Src[0].Register.SwizzleX=i.Src[0].Register.SwizzleY=i.Src[0].Register.SwizzleZ=i.Src[0].Register.SwizzleW=channel;
    if(language_simt){
        struct tgsi_full_instruction branch=tgsi_default_full_instruction();
        branch.Instruction.Opcode=TGSI_OPCODE_UIF;branch.Instruction.NumSrcRegs=1;branch.Instruction.NumDstRegs=0;
        branch.Src[0]=i.Src[0];APPEND(b,tgsi_build_full_instruction,branch);
        APPEND(b,tgsi_build_full_instruction,i);
        branch=tgsi_default_full_instruction();branch.Instruction.Opcode=TGSI_OPCODE_ELSE;
        branch.Instruction.NumSrcRegs=branch.Instruction.NumDstRegs=0;APPEND(b,tgsi_build_full_instruction,branch);
        APPEND(b,tgsi_build_full_instruction,i);
        branch.Instruction.Opcode=TGSI_OPCODE_ENDIF;APPEND(b,tgsi_build_full_instruction,branch);
    }else APPEND(b,tgsi_build_full_instruction,i);
    i=tgsi_default_full_instruction();i.Instruction.Opcode=TGSI_OPCODE_END;
    i.Instruction.NumDstRegs=i.Instruction.NumSrcRegs=0;APPEND(b,tgsi_build_full_instruction,i);
}
static void language_guards(void){
    for(unsigned stage=4;stage<=5;stage++)for(unsigned file=0;file<2;file++){
        unsigned actual=file?TGSI_FILE_INPUT:TGSI_FILE_SYSTEM_VALUE;
        struct builder b;language_build(&b,stage,actual,0,0,0);
        struct opengpu_native_tess_layout l={.version=3,.stage=stage,.capacity=128,.input_vertices=32,
            .output_vertices=32,.input_components=64,.output_components=stage==4?64:4,
            .output_position=1,.domain=1,.spacing=2,.owned_tessellation_info=1};
        if(stage==5){l.owned_patch_reads=1;l.tes_patch_layout=(struct opengpu_native_tess_patch_layout){32,64,32,64,0};}
        struct opengpu_native_tess_input_map m={.version=1,.count=1,
            .spans={{0,1,1,stage==4?TGSI_SEMANTIC_POSITION:TGSI_SEMANTIC_GENERIC,stage==4?0:15,15,0}}};
        struct opengpu_native_tess_program out,saved;
        assert(!opengpu_native_tess_language_emit(b.t,b.h->HeaderSize+b.h->BodySize,&l,&m,&out));saved=out;
        unsigned reads=0;
        for(unsigned i=0;i<out.words;i++)if((out.code[i]&127)==0x0b&&(out.code[i]>>25)==37){
            assert(i&&out.code[i-1]==(6u<<20|10u<<7|0x13));
            assert(out.code[i]==(37u<<25|10u<<15|10u<<7|0x0b));reads++;
        }
        assert(reads==4);
        if(stage==4&&!file){
            language_simt=1;language_build(&b,stage,actual,0,0,0);language_simt=0;
            assert(!opengpu_native_tess_language_emit(b.t,b.h->HeaderSize+b.h->BodySize,&l,&m,&out));
            unsigned scoped=0;
            for(unsigned j=0;j<out.words;j++)if((out.code[j]&127)==0x0b&&(out.code[j]>>25)==37){
                assert(j&&out.code[j-1]==(6u<<20|10u<<7|0x13));scoped++;
            }
            assert(scoped==9);out=saved;language_build(&b,stage,actual,0,0,0);
        }
        assert(opengpu_native_tess_uniform_emit(b.t,b.h->HeaderSize+b.h->BodySize,&l,&out));
        assert(opengpu_native_tess_dynamic_emit(b.t,b.h->HeaderSize+b.h->BodySize,&l,&m,&out));
        assert(!memcmp(&saved,&out,sizeof(out)));
        for(unsigned kind=0;kind<10;kind++){
            struct opengpu_native_tess_layout bad=l;
            language_build(&b,stage,actual,kind==4,kind==5,kind==6);
            if(kind==0)bad.version=1;
            if(kind==1)bad.version=2;
            if(kind==2)bad.owned_tessellation_info=0;
            if(kind==3)bad.owned_tessellation_info=2;
            if(kind==7)bad.stage=3;
            if(kind==8)bad.owned_patch_reads=stage==4;
            if(kind==9)bad.tes_patch_layout.output_components=65;
            assert(opengpu_native_tess_language_emit(b.t,b.h->HeaderSize+b.h->BodySize,&bad,&m,&out));
            assert(!memcmp(&saved,&out,sizeof(out)));
        }
        language_build(&b,stage,actual,0,0,0);
        for(unsigned v=1;v<=2;v++){
            struct opengpu_native_tess_layout bad=l;bad.version=v;
            assert(opengpu_native_tess_uniform_emit(b.t,b.h->HeaderSize+b.h->BodySize,&bad,&out));
            assert(opengpu_native_tess_dynamic_emit(b.t,b.h->HeaderSize+b.h->BodySize,&bad,&m,&out));
            assert(!memcmp(&saved,&out,sizeof(out)));
        }
    }
    puts("Language v3 real Mesa token parser: four stage/semantic forms and40 rejection fixtures PASS; CPU only");
}
static void tes_move(struct builder *b,unsigned dst_file,unsigned dst,unsigned mask,
    unsigned src_file,unsigned src,unsigned channel){
    struct tgsi_full_instruction i=tgsi_default_full_instruction();
    i.Instruction.Opcode=TGSI_OPCODE_MOV;
    i.Instruction.NumDstRegs=i.Instruction.NumSrcRegs=1;
    i.Dst[0].Register.File=dst_file;
    i.Dst[0].Register.Index=dst;
    i.Dst[0].Register.WriteMask=mask;
    i.Src[0].Register.File=src_file;
    i.Src[0].Register.Index=src;
    i.Src[0].Register.SwizzleX=i.Src[0].Register.SwizzleY=i.Src[0].Register.SwizzleZ=i.Src[0].Register.SwizzleW=channel;
    APPEND(b,tgsi_build_full_instruction,i);
}
static void tes_program_start(struct builder *b){
    memset(b,0,sizeof(*b));
    b->h=(void *)b->t;
    *b->h=tgsi_build_header();
    struct tgsi_processor processor=tgsi_build_processor(PIPE_SHADER_TESS_EVAL,b->h);
    memcpy(b->t+1,&processor,4);
    property(b,TGSI_PROPERTY_TES_PRIM_MODE,PIPE_PRIM_LINES);
    property(b,TGSI_PROPERTY_TES_SPACING,PIPE_TESS_SPACING_EQUAL);
    property(b,TGSI_PROPERTY_TES_VERTEX_ORDER_CW,0);
    property(b,TGSI_PROPERTY_TES_POINT_MODE,0);
    property(b,TGSI_PROPERTY_NEXT_SHADER,PIPE_SHADER_FRAGMENT);
    declaration(b,TGSI_FILE_OUTPUT,0,TGSI_SEMANTIC_POSITION,0);
    struct tgsi_full_declaration temp=tgsi_default_full_declaration();
    temp.Declaration.File=TGSI_FILE_TEMPORARY;
    temp.Range.Last=19;
    APPEND(b,tgsi_build_full_declaration,temp);
    struct tgsi_full_immediate v=tgsi_default_full_immediate();
    v.Immediate.DataType=TGSI_IMM_UINT32;v.Immediate.NrTokens=5;
    v.u[0].Uint=0x3f800000;v.u[1].Uint=0x40000000;
    APPEND(b,tgsi_build_full_immediate,v);
}
static void tes_program_end(struct builder *b){
    struct tgsi_full_instruction end=tgsi_default_full_instruction();
    end.Instruction.Opcode=TGSI_OPCODE_END;
    end.Instruction.NumSrcRegs=end.Instruction.NumDstRegs=0;
    APPEND(b,tgsi_build_full_instruction,end);
}
static void tes_register_pressure(struct builder *b,bool overlap){
    tes_program_start(b);
    tes_move(b,TGSI_FILE_TEMPORARY,0,1,TGSI_FILE_IMMEDIATE,0,0);
    for(unsigned i=1;i<20;i++){
        tes_move(b,TGSI_FILE_TEMPORARY,i,1,TGSI_FILE_IMMEDIATE,0,1);
        if(!overlap)tes_move(b,TGSI_FILE_OUTPUT,0,2,TGSI_FILE_TEMPORARY,i,0);
    }
    if(overlap)for(unsigned i=1;i<20;i++)
        tes_move(b,TGSI_FILE_OUTPUT,0,2,TGSI_FILE_TEMPORARY,i,0);
    tes_move(b,TGSI_FILE_OUTPUT,0,1,TGSI_FILE_TEMPORARY,0,0);
    tes_move(b,TGSI_FILE_OUTPUT,0,12,TGSI_FILE_IMMEDIATE,0,0);
    tes_program_end(b);
}
static void check_tes_temporary_reuse(void){
    struct builder b;
    struct opengpu_native_tess_layout layout;
    struct opengpu_native_tess_program p;
    tes_register_pressure(&b,false);
    unsigned words=b.h->HeaderSize+b.h->BodySize;
    assert(!opengpu_native_tess_uniform_reflect(b.t,words,5,128,2,&layout));
    assert(!opengpu_native_tess_uniform_emit(b.t,words,&layout,&p));
    unsigned writes_to_first=0;
    for(unsigned i=0;i<p.words;i++)
        if((p.code[i]&0x7f)==0x57&&((p.code[i]>>7)&31)==2)writes_to_first++;
    assert(writes_to_first==1);
    tes_register_pressure(&b,true);
    words=b.h->HeaderSize+b.h->BodySize;
    assert(!opengpu_native_tess_uniform_reflect(b.t,words,5,128,2,&layout));
    rejected(&b,words,layout);
    puts("TES temporary reuse and overlapping pressure PASS (literal tokens, CPU only)");
}
static void tes_word_pressure(struct builder *b,bool immediate,unsigned fused,unsigned sources){
    tes_program_start(b);
    tes_move(b,TGSI_FILE_TEMPORARY,0,1,TGSI_FILE_IMMEDIATE,0,0);
    tes_move(b,TGSI_FILE_TEMPORARY,1,1,TGSI_FILE_IMMEDIATE,0,1);
    struct tgsi_full_instruction add=tgsi_default_full_instruction();
    add.Instruction.Opcode=TGSI_OPCODE_UADD;
    add.Instruction.NumSrcRegs=2;
    add.Instruction.NumDstRegs=1;
    add.Dst[0].Register.File=TGSI_FILE_TEMPORARY;
    add.Dst[0].Register.WriteMask=1;
    add.Src[0].Register.File=TGSI_FILE_TEMPORARY;
    add.Src[1].Register.File=immediate?TGSI_FILE_IMMEDIATE:TGSI_FILE_TEMPORARY;
    add.Src[1].Register.Index=immediate?0:1;
    const unsigned repetitions=immediate?180:130;
    for(unsigned i=0;i<repetitions;i++)APPEND(b,tgsi_build_full_instruction,add);
    if(fused){
        /* Force compact mode with the result aliasing the first multiplier.
         * The second multiplier also supplies the bias. */
        add.Instruction.Opcode=fused;
        add.Instruction.NumSrcRegs=sources;
        add.Instruction.Precise=1;
        add.Src[2]=add.Src[1];
        APPEND(b,tgsi_build_full_instruction,add);
    }
    tes_move(b,TGSI_FILE_OUTPUT,0,1,TGSI_FILE_TEMPORARY,0,0);
    tes_move(b,TGSI_FILE_OUTPUT,0,14,TGSI_FILE_IMMEDIATE,0,0);
    tes_program_end(b);
}
static void check_tes_compact_operands(void){
    struct builder b;
    struct opengpu_native_tess_layout layout;
    struct opengpu_native_tess_program p;
    tes_word_pressure(&b,false,0,0);
    unsigned words=b.h->HeaderSize+b.h->BodySize;
    assert(!opengpu_native_tess_uniform_reflect(b.t,words,5,128,2,&layout));
    assert(!opengpu_native_tess_uniform_emit(b.t,words,&layout,&p));
    const uint32_t add_from_temporaries=(1u<<25)|(2u<<20)|(3u<<15)|(2u<<7)|0x57;
    unsigned count=0;
    for(unsigned i=0;i<p.words;i++)if(p.code[i]==add_from_temporaries)count++;
    assert(count==130);
    const unsigned fused[]={TGSI_OPCODE_MAD,TGSI_OPCODE_FMA};
    for(unsigned k=0;k<2;k++){
        tes_word_pressure(&b,false,fused[k],3);
        words=b.h->HeaderSize+b.h->BodySize;
        assert(!opengpu_native_tess_uniform_reflect(b.t,words,5,128,2,&layout));
        assert(!opengpu_native_tess_uniform_emit(b.t,words,&layout,&p));
        const uint32_t mac=0xb2001057u|(2u<<20)|(3u<<15)|(22u<<7);
        unsigned matched=0;
        for(unsigned i=1;i+1<p.words;i++)if(p.code[i]==mac){
            assert(p.code[i-1]==(0x02004057u|(3u<<20)|(22u<<7)));
            assert(p.code[i+1]==(0x02004057u|(22u<<20)|(2u<<7)));
            matched++;
        }
        assert(matched==1);
        tes_word_pressure(&b,false,fused[k],2);
        rejected(&b,b.h->HeaderSize+b.h->BodySize,layout);
    }
    tes_word_pressure(&b,true,0,0);
    words=b.h->HeaderSize+b.h->BodySize;
    assert(!opengpu_native_tess_uniform_reflect(b.t,words,5,128,2,&layout));
    rejected(&b,words,layout);
    puts("TES in-place scalar temporaries and the instruction-word limit PASS (literal tokens, CPU only)");
}
static void check_linked_patch_slot_capacity(void)
{
    struct opengpu_native_tess_input_map map = {.version = 1, .count = 2, .spans = {
        {.slots = 28, .semantic = TGSI_SEMANTIC_PATCH, .mask = 15},
        {.slots = 2, .semantic = TGSI_SEMANTIC_PATCH, .index = 30, .mask = 15},
    }};
    struct opengpu_native_tess_packing packed;
    assert(!opengpu_native_tess_pack(&map, &packed) && packed.patch_components == 120 &&
        packed.patch[30].base == 112 && packed.patch[31].base == 116);
    const struct opengpu_native_tess_packing saved = packed;
    map.spans[0].slots = 29;
    assert(opengpu_native_tess_pack(&map, &packed) && !memcmp(&packed, &saved, sizeof(packed)));
}

/* Decode the x10 loads used by vmv.v.x. A small signed vmv.v.i must not
 * disturb the cached value. Changing only low bits must still reload it. */
/* Validate the FACE source in a direct fragment MOV, including the sign
 * Mesa tests with SGE. Other flag bits must never influence facing. */
static uint32_t face_component(const struct opengpu_native_fragment_program_v2 *p, unsigned c, uint32_t flags)
{
    uint32_t x = 0, literal = 0;
    bool loaded = false;
    for (unsigned i = 0; i < p->words; ++i) {
        const uint32_t w = p->code[i];
        if ((w & 0xfff) == 0x537) literal = w & 0xfffff000u;
        if (((w >> 7) & 31) != 22 + c) continue;
        if ((w & 127) == 7) {
            assert(!loaded);
            x = flags;
            loaded = true;
        } else if ((w & 127) == 0x57) {
            const unsigned imm = (w >> 15) & 31;
            if ((w >> 26) == 0x17) {
                assert(c && !loaded);
                if (((w >> 12) & 7) == 3) return imm;
                assert(((w >> 12) & 7) == 4 && imm == 10);
                return literal;
            }
            assert(loaded && ((w >> 20) & 31) == 22 + c && (w & (1u << 25)));
            if (((w >> 12) & 7) == 1) {
                assert(w >> 26 == 0x12 && (imm == 2 || imm == 3));
                float value = imm == 3 ? (float)(int32_t)x : (float)x;
                memcpy(&x, &value, sizeof(x));
            } else {
                assert(((w >> 12) & 7) == 3);
                const uint32_t value = (imm ^ 16u) - 16u;
                switch (w >> 26) {
                case 0: x += value; break;
                case 9: x &= value; break;
                case 11: x ^= value; break;
                case 0x25: x <<= imm; break;
                default: assert(0);
                }
            }
        }
    }
    assert(loaded);
    return x;
}

static void check_precise_integer_sources(void)
{
    const unsigned ops[] = {TGSI_OPCODE_UADD, TGSI_OPCODE_UMUL, TGSI_OPCODE_AND, TGSI_OPCODE_OR,
                            TGSI_OPCODE_XOR, TGSI_OPCODE_SHL, TGSI_OPCODE_USHR, TGSI_OPCODE_ISHR};
    for (unsigned op = 0; op < sizeof(ops) / sizeof(ops[0]); ++op) {
        for (unsigned modifier = 0; modifier < 4; ++modifier) {
            struct builder b = {0};
            b.h = (void *)b.t;
            *b.h = tgsi_build_header();
            struct tgsi_processor p = tgsi_build_processor(PIPE_SHADER_FRAGMENT, b.h);
            memcpy(b.t + 1, &p, sizeof(p));
            declaration(&b, TGSI_FILE_OUTPUT, 0, TGSI_SEMANTIC_COLOR, 0);
            struct tgsi_full_immediate v = tgsi_default_full_immediate();
            v.Immediate.DataType = TGSI_IMM_UINT32;
            v.Immediate.NrTokens = 5;
            v.u[0].Uint = 7;
            APPEND(&b, tgsi_build_full_immediate, v);
            struct tgsi_full_instruction i = tgsi_default_full_instruction();
            i.Instruction.Opcode = ops[op];
            i.Instruction.Precise = 1;
            i.Instruction.NumDstRegs = 1;
            i.Instruction.NumSrcRegs = 2;
            i.Instruction.Saturate = modifier == 1;
            i.Dst[0].Register.File = TGSI_FILE_OUTPUT;
            i.Dst[0].Register.WriteMask = 15;
            i.Src[0].Register.File = i.Src[1].Register.File = TGSI_FILE_IMMEDIATE;
            i.Src[1].Register.Negate = modifier == 2;
            i.Src[1].Register.Absolute = modifier == 3;
            APPEND(&b, tgsi_build_full_instruction, i);
            tes_program_end(&b);
            struct opengpu_native_ordinary_fragment fs;
            const int status = opengpu_native_fragment_uniform_compile_direct_textures(
                b.t, b.h->HeaderSize + b.h->BodySize, 4, false, 0, NULL, &fs);
            assert((status == 0) == (modifier == 0));
        }
    }
}

static void check_fragment_face(void)
{
    for (unsigned mode = 0; mode < 4; ++mode) {
        const bool system = mode & 1;
        struct builder b = {0};
        b.h = (void *)b.t;
        *b.h = tgsi_build_header();
        struct tgsi_processor p = tgsi_build_processor(PIPE_SHADER_FRAGMENT, b.h);
        memcpy(b.t + 1, &p, sizeof(p));
        const unsigned file = system ? TGSI_FILE_SYSTEM_VALUE : TGSI_FILE_INPUT;
        struct tgsi_full_declaration d = tgsi_default_full_declaration();
        d.Declaration.File = file;
        d.Declaration.Semantic = 1;
        d.Declaration.UsageMask = mode & 2 ? 15 : 1;
        d.Semantic.Name = TGSI_SEMANTIC_FACE;
        if (!system) {
            d.Declaration.Interpolate = 1;
            d.Interp.Interpolate = TGSI_INTERPOLATE_CONSTANT;
        }
        APPEND(&b, tgsi_build_full_declaration, d);
        declaration(&b, TGSI_FILE_OUTPUT, 0, TGSI_SEMANTIC_COLOR, 0);
        for (unsigned c = 0; c < 4; ++c)
            tes_move(&b, TGSI_FILE_OUTPUT, 0, 1u << c, file, 0, c);
        tes_program_end(&b);
        struct opengpu_native_ordinary_fragment fs;
        assert(!opengpu_native_fragment_uniform_compile_direct_textures(b.t, b.h->HeaderSize + b.h->BodySize,
            mode & 2 ? 6 : 4, false, 0, NULL, &fs));
        assert(fs.program.metadata.used_sysvals == OPENGPU_FRAGMENT_FRONT_FACING);
        assert(face_component(&fs.program, 1, 0) == 0 && face_component(&fs.program, 2, 0) == 0);
        assert(face_component(&fs.program, 3, 0) == (system ? 1u : 0x3f800000u));
        for (unsigned flags = 0; flags < 128; ++flags) {
            const uint32_t expected = system ? (flags & 1 ? UINT32_MAX : 0) :
                (flags & 1 ? 0x3f800000u : 0xbf800000u);
            assert(face_component(&fs.program, 0, flags) == expected);
        }
    }
}

static void check_ordinary_repeated_literals(void)
{
    struct builder b = {0};
    b.h = (void *)b.t;
    *b.h = tgsi_build_header();
    struct tgsi_processor p = tgsi_build_processor(PIPE_SHADER_VERTEX, b.h);
    memcpy(b.t + 1, &p, sizeof(p));
    property(&b, TGSI_PROPERTY_NEXT_SHADER, PIPE_SHADER_FRAGMENT);
    declaration(&b, TGSI_FILE_OUTPUT, 0, TGSI_SEMANTIC_POSITION, 0);
    struct tgsi_full_immediate v = tgsi_default_full_immediate();
    v.Immediate.DataType = TGSI_IMM_UINT32;
    v.Immediate.NrTokens = 5;
    v.u[0].Uint = 0x3b808081; /* 1/255 */
    v.u[1].Uint = 0x3b808082;
    v.u[2].Uint = 0x42c00000; /* 96 */
    v.u[3].Uint = UINT32_MAX;
    APPEND(&b, tgsi_build_full_immediate, v);
    tes_move(&b, TGSI_FILE_OUTPUT, 0, 3, TGSI_FILE_IMMEDIATE, 0, 0);
    tes_move(&b, TGSI_FILE_OUTPUT, 0, 4, TGSI_FILE_IMMEDIATE, 0, 3);
    tes_move(&b, TGSI_FILE_OUTPUT, 0, 8, TGSI_FILE_IMMEDIATE, 0, 0);
    tes_move(&b, TGSI_FILE_OUTPUT, 0, 3, TGSI_FILE_IMMEDIATE, 0, 1);
    tes_move(&b, TGSI_FILE_OUTPUT, 0, 4, TGSI_FILE_IMMEDIATE, 0, 2);
    tes_move(&b, TGSI_FILE_OUTPUT, 0, 8, TGSI_FILE_IMMEDIATE, 0, 0);
    tes_program_end(&b);
    struct opengpu_native_uniform_layout layout;
    struct opengpu_native_uniform_program program;
    assert(!opengpu_native_vertex_uniform_compile_direct_textures(b.t, 128, &layout, &program));
    const unsigned channels[] = {0, 0, 0, 1, 1, 2, 0};
    unsigned upper = 0, lower = 0, uses = 0;
    uint32_t value = 0;
    for (unsigned i = 0; i < program.words; ++i) {
        uint32_t word = program.code[i];
        if ((word & 0xfff) == 0x537) {
            value = word & 0xfffff000;
            ++upper;
        } else if ((word & 0xfffff) == 0x50513) {
            value += (int32_t)word >> 20;
            ++lower;
        } else if ((word & 0xfffff07f) == 0x5e054057) {
            assert(uses < sizeof(channels) / sizeof(channels[0]));
            assert(value == v.u[channels[uses]].Uint);
            ++uses;
        }
    }
    assert(upper == 4 && lower == 3 && uses == 7);
}

static void check_texel_offsets(void)
{
    struct tgsi_full_instruction in = tgsi_default_full_instruction();
    const unsigned kinds[] = {TGSI_RETURN_TYPE_SINT, TGSI_RETURN_TYPE_UINT};
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(*kinds); ++i) {
        in.Texture.ReturnType = kinds[i];
        in.Texture.Texture = TGSI_TEXTURE_CUBE;
        assert(opengpu_checked_texture_token(TGSI_OPCODE_TEX, &in.Texture));
        assert(!opengpu_checked_texture_token(TGSI_OPCODE_TXF, &in.Texture));
        in.Texture.Texture = TGSI_TEXTURE_SHADOWCUBE;
        assert(!opengpu_checked_texture_token(TGSI_OPCODE_TEX, &in.Texture));
        in.Texture.Texture = TGSI_TEXTURE_3D;
        assert(opengpu_checked_texture_token(TGSI_OPCODE_TXL, &in.Texture));
        assert(opengpu_checked_texture_token(TGSI_OPCODE_TXF, &in.Texture));
    }
    in.Texture.NumOffsets = 1;
    in.Texture.ReturnType = TGSI_RETURN_TYPE_FLOAT;
    in.TexOffsets[0] = (struct tgsi_texture_offset){
        .File = TGSI_FILE_IMMEDIATE, .SwizzleX = 1, .SwizzleY = 3, .SwizzleZ = 0};
    const uint32_t values[][4] = {{-1u, -8u, 8u, 7u}};
    uint32_t word;
    const unsigned allowed[] = {TGSI_TEXTURE_1D, TGSI_TEXTURE_SHADOW1D_ARRAY, TGSI_TEXTURE_2D,
        TGSI_TEXTURE_2D_ARRAY, TGSI_TEXTURE_SHADOW2D, TGSI_TEXTURE_3D};
    const unsigned expected[] = {8, 8, 0x78, 0x78, 0x78, 0xf78};
    for (unsigned i = 0; i < sizeof(allowed) / sizeof(*allowed); ++i) {
        in.Texture.Texture = allowed[i];
        assert(opengpu_checked_texture_token(TGSI_OPCODE_TEX, &in.Texture));
        assert(!opengpu_checked_texture_token(TGSI_OPCODE_TXQ, &in.Texture));
        assert(opengpu_checked_texel_offset(&in, values, 1, &word) && word == expected[i]);
    }
    const unsigned denied[] = {TGSI_TEXTURE_CUBE, TGSI_TEXTURE_CUBE_ARRAY, TGSI_TEXTURE_BUFFER,
        TGSI_TEXTURE_SHADOWCUBE, TGSI_TEXTURE_2D_MSAA, TGSI_TEXTURE_2D_ARRAY_MSAA};
    for (unsigned i = 0; i < sizeof(denied) / sizeof(*denied); ++i) {
        in.Texture.Texture = denied[i];
        assert(!opengpu_checked_texture_token(TGSI_OPCODE_TEX, &in.Texture));
        assert(!opengpu_checked_texture_token(TGSI_OPCODE_TXF, &in.Texture));
    }
    in.Texture.Texture = TGSI_TEXTURE_2D;
    assert(opengpu_checked_texture_token(TGSI_OPCODE_TXF, &in.Texture));
    in.Texture.NumOffsets = 2;
    assert(!opengpu_checked_texture_token(TGSI_OPCODE_TXL, &in.Texture));
    in.Texture.NumOffsets = 1;
    assert(!opengpu_checked_texel_offset(&in, values, 0, &word));
    in.TexOffsets[0].SwizzleY = 2;
    assert(!opengpu_checked_texel_offset(&in, values, 1, &word));
}

/* Only identical immediate parameters can survive between ordinary samples.
 * A later valid position write must not hide an invalid sampler or an
 * instruction overflow. */
static void check_texture_parameters(bool joint)
{
    enum { VALID, OFFSET, BELOW, ABOVE, BAD_INDEX, NON_LITERAL, UNDECLARED, TOO_LONG };
    for (unsigned mode = VALID; mode <= TOO_LONG; ++mode) {
        struct builder b = {0};
        b.h = (void *)b.t;
        *b.h = tgsi_build_header();
        struct tgsi_processor p = tgsi_build_processor(PIPE_SHADER_VERTEX, b.h);
        memcpy(b.t + 1, &p, sizeof(p));
        property(&b, TGSI_PROPERTY_NEXT_SHADER, joint ? PIPE_SHADER_TESS_CTRL : PIPE_SHADER_FRAGMENT);
        declaration(&b, TGSI_FILE_OUTPUT, 0, TGSI_SEMANTIC_POSITION, 0);
        struct tgsi_full_declaration d = tgsi_default_full_declaration();
        d.Declaration.File = TGSI_FILE_TEMPORARY;
        APPEND(&b, tgsi_build_full_declaration, d);
        d.Declaration.File = TGSI_FILE_SAMPLER;
        d.Range.Last = 15;
        APPEND(&b, tgsi_build_full_declaration, d);
        struct tgsi_full_immediate v = tgsi_default_full_immediate();
        v.Immediate.DataType = TGSI_IMM_FLOAT32;
        v.Immediate.NrTokens = 5;
        v.u[0].Float = 0.25f;
        v.u[1].Float = 0.5f;
        v.u[2].Float = 0.75f;
        APPEND(&b, tgsi_build_full_immediate, v);
        v.Immediate.DataType = TGSI_IMM_INT32;
        v.u[0].Int = mode == BELOW ? -9 : -8;
        v.u[1].Int = mode == ABOVE ? 8 : 7;
        APPEND(&b, tgsi_build_full_immediate, v);
        /* Reuse on the second and eighth samples. In between change S,
         * LOD, opcode, then the coordinate source from a literal to a
         * temporary and back. Alternate S for the overflow case. */
        const unsigned count = mode == TOO_LONG ? 48 : 8;
        for (unsigned i = 0; i < count; ++i) {
            struct tgsi_full_instruction sample = tgsi_default_full_instruction();
            sample.Instruction.Opcode = i < 4 ? TGSI_OPCODE_TXL : TGSI_OPCODE_TEX;
            sample.Instruction.Texture = 1;
            sample.Instruction.NumDstRegs = 1;
            sample.Instruction.NumSrcRegs = 2;
            sample.Texture.Texture = TGSI_TEXTURE_2D;
            sample.Texture.ReturnType = TGSI_RETURN_TYPE_FLOAT;
            sample.Dst[0].Register.File = TGSI_FILE_TEMPORARY;
            sample.Dst[0].Register.WriteMask = 1;
            struct tgsi_src_register *coord = &sample.Src[0].Register;
            coord->File = i == 5 ? TGSI_FILE_TEMPORARY : TGSI_FILE_IMMEDIATE;
            coord->SwizzleX = i < 2 || i == 5 || (i >= 8 && !(i & 1)) ? 0 : 2;
            coord->SwizzleY = i == 5 ? 0 : 1;
            coord->SwizzleW = i < 3 ? 3 : 0;
            sample.Src[1].Register.File = TGSI_FILE_SAMPLER;
            sample.Src[1].Register.Index = mode == UNDECLARED && i == 7 ? 16 : (i & 1) * 15;
            if (mode >= OFFSET && mode <= NON_LITERAL && (i == 1 || i == 6)) {
                sample.Texture.NumOffsets = 1;
                sample.TexOffsets[0] = (struct tgsi_texture_offset){
                    .File = mode == NON_LITERAL ? TGSI_FILE_TEMPORARY : TGSI_FILE_IMMEDIATE,
                    .Index = mode == BAD_INDEX ? 2 : 1, .SwizzleY = 1};
            }
            APPEND(&b, tgsi_build_full_instruction, sample);
        }
        tes_move(&b, TGSI_FILE_OUTPUT, 0, 15, TGSI_FILE_IMMEDIATE, 0, 0);
        tes_program_end(&b);
        struct opengpu_native_uniform_program program, saved;
        struct opengpu_native_uniform_layout layout, saved_layout;
        memset(&program, 0xa5, sizeof(program));
        memset(&layout, 0x5a, sizeof(layout));
        saved = program;
        saved_layout = layout;
        struct opengpu_native_tess_texture_link link = {.samplers = 0xffff};
        for (unsigned i = 0; i < 16; ++i)
            link.units[i] = 80 + i;
        int result = joint ? opengpu_native_vertex_tess_compile_checked_texture(
            b.t, b.h->HeaderSize + b.h->BodySize, 128, &link, &layout, &program) :
            opengpu_native_vertex_uniform_compile_direct_textures(b.t, 128, &layout, &program);
        if (mode != VALID && mode != OFFSET) {
            assert(result && !memcmp(&program, &saved, sizeof(program)) &&
                   !memcmp(&layout, &saved_layout, sizeof(layout)));
            continue;
        }
        assert(!result);
        if (!joint)
            assert(program.samplers.used == 0x8001 && program.samplers.required == 0x8001);
        unsigned samples = 0, pairs = 0;
        for (unsigned i = 0; i < program.words; ++i) {
            uint32_t word = program.code[i];
            if ((word & 0x0200007f) != 0x0200002b) continue;
            if ((word >> 26) == 3) {
                assert(((word >> 12) & 7) == pairs);
                if (pairs == 6) {
                    const bool shifted = mode == OFFSET && (samples == 1 || samples == 6);
                    assert(((word >> 20) & 31) == (shifted ? 26 : 27));
                }
                ++pairs;
            } else if ((word >> 26) == 4) {
                assert(pairs == (mode == VALID && (samples == 1 || samples == 7) ? 0 : 8));
                ++samples;
                pairs = 0;
            }
        }
        assert(samples == count && !pairs);
    }
}

int main(void)
{
    check_precise_integer_sources();
    check_fragment_face();
    check_ordinary_repeated_literals();
    check_texel_offsets();
    check_texture_parameters(false);
    check_texture_parameters(true);
    check_tes_temporary_reuse();
    check_tes_compact_operands();
    check_linked_patch_slot_capacity();
    old_vs_isolation();dynamic_guards();language_guards();(void)first_ucmp();
    struct builder b;struct opengpu_native_tess_program out;
    for(unsigned stage=4;stage<=5;stage++){
        struct opengpu_native_tess_layout l={.version=1,.stage=stage,.capacity=128,.input_vertices=32,.output_vertices=32,
            .input_components=64,.output_components=64,.output_position=1,.domain=1,.spacing=2};
        build(&b,stage,12,1023);unsigned n=b.h->HeaderSize+b.h->BodySize;
        assert(!opengpu_native_tess_uniform_emit(b.t,n,&l,&out));assert(out.constant_bytes[12]==16384&&out.words<=512);
        l.owned_tessellation_info=1;rejected(&b,n,l);l.owned_tessellation_info=0;
        if(stage==4){
            level_placeholder=1;build(&b,stage,12,1023);level_placeholder=0;
            n=b.h->HeaderSize+b.h->BodySize;
            assert(!opengpu_native_tess_uniform_emit(b.t,n,&l,&out)); /* frozen unused v1 declaration */
            build(&b,stage,12,1023);n=b.h->HeaderSize+b.h->BodySize;
        }
        for(unsigned truncated=0;truncated<n;truncated++)rejected(&b,truncated,l);
        l.stage=stage==4?5:4;rejected(&b,n,l);l.stage=stage;
        l.version=2;rejected(&b,n,l);l.version=1;
        l.patch_components=120;rejected(&b,n,l);l.patch_components=0;
        l.input_components=65;rejected(&b,n,l);l.input_components=64;
        build(&b,stage,13,1023);rejected(&b,b.h->HeaderSize+b.h->BodySize,l);
        build(&b,stage,12,1024);rejected(&b,b.h->HeaderSize+b.h->BodySize,l);
        build(&b,stage,0,256);rejected(&b,b.h->HeaderSize+b.h->BodySize,l);
        build(&b,stage,0,255);n=b.h->HeaderSize+b.h->BodySize;
        assert(!opengpu_native_tess_uniform_emit(b.t,n,&l,&out));assert(out.constant_bytes[0]==4096);
        io_copy=1;l.input_position=0;l.output_position=stage==5;
        build(&b,stage,0,255);n=b.h->HeaderSize+b.h->BodySize;
        assert(!opengpu_native_tess_uniform_emit(b.t,n,&l,&out));
        if(stage==5){assert(out.selection_count==1&&out.selections[0].component==63);}
        else assert(out.output_mask==((uint64_t)15<<60));
        io_copy=0;l.output_position=1;
        build(&b,stage,0,255);n=b.h->HeaderSize+b.h->BodySize;
        /* Corrupt every actual packet length, including the fixed header. */
        struct builder original=b;original.h=(void *)original.t;
        for(unsigned at=2;at<n;){struct tgsi_token token;memcpy(&token,b.t+at,4);unsigned size=token.NrTokens;
            if(token.Type==TGSI_TOKEN_TYPE_INSTRUCTION)size++;
            b.t[at].NrTokens=token.NrTokens?0:255;rejected(&b,n,l);b=original;b.h=(void *)b.t;at+=size;
        }
    }
    puts("Tess emitter strict stage/version/packet/12block/default1024/16KiB/2048 capacity CPU guards PASS (no ESSL/GPU claim)");
}
