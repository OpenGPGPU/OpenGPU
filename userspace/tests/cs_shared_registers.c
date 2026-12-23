/* SPDX-License-Identifier: MIT */
/* Actual instruction lowering and independent native-word arithmetic/counter
 * oracle. CPU only: no shader publication, MMU, timing or GPU execution. */
#include <assert.h>
#include <stdio.h>
#include "../gallium/opengpu_cs_emit.c"
#include "opengpu_shader_validator.h"
#include "tgsi/tgsi_build.h"
#include "cs_word_vm.h"

static struct tgsi_full_src_register operand(unsigned file,unsigned index,unsigned c)
{
    struct tgsi_full_src_register s={0};s.Register.File=file;s.Register.Index=index;
    s.Register.SwizzleX=s.Register.SwizzleY=s.Register.SwizzleZ=s.Register.SwizzleW=c;return s;
}
static void alu(struct build *b,unsigned op,unsigned t,unsigned mask,
                struct tgsi_full_src_register a,struct tgsi_full_src_register z)
{
    struct tgsi_full_instruction i=tgsi_default_full_instruction();
    i.Instruction.Opcode=op;i.Instruction.NumDstRegs=1;
    i.Instruction.NumSrcRegs=op==TGSI_OPCODE_MOV||op==TGSI_OPCODE_UARL?1:2;
    i.Dst[0].Register.File=op==TGSI_OPCODE_UARL?TGSI_FILE_ADDRESS:TGSI_FILE_TEMPORARY;
    i.Dst[0].Register.Index=t;i.Dst[0].Register.WriteMask=mask;i.Src[0]=a;i.Src[1]=z;
    assert(!instruction(b,&i)&&!b->failed);
}
static void counter_read(struct build *b)
{
    struct tgsi_full_instruction i=tgsi_default_full_instruction();
    i.Instruction.Opcode=TGSI_OPCODE_LOAD;i.Instruction.NumSrcRegs=2;i.Instruction.NumDstRegs=1;
    i.Instruction.Memory=1;i.Dst[0].Register.File=TGSI_FILE_TEMPORARY;
    i.Dst[0].Register.Index=3;i.Dst[0].Register.WriteMask=1;
    i.Src[0]=operand(TGSI_FILE_HW_ATOMIC,0,0);
    i.Src[0].Register.Dimension=i.Src[0].Register.Indirect=1;
    i.Src[0].Indirect.File=TGSI_FILE_ADDRESS;i.Src[0].Indirect.Index=2;
    i.Src[1]=operand(TGSI_FILE_IMMEDIATE,0,0);
    assert(!instruction(b,&i));
}
static void output(struct build *b,unsigned plane,unsigned t,unsigned c)
{
    /* Actual affine expression is materialized by STORE lowering; it is not
     * an unchecked global pointer or a CPU-filled output value. */
    b->expr[63][0]=(struct shared_expr){EXPR_LOCAL,4,plane*512};
    struct tgsi_full_instruction i=tgsi_default_full_instruction();
    i.Instruction.Opcode=TGSI_OPCODE_STORE;i.Instruction.NumSrcRegs=2;i.Instruction.NumDstRegs=1;
    i.Instruction.Memory=1;i.Memory.Texture=TGSI_TEXTURE_BUFFER;
    i.Dst[0].Register.File=TGSI_FILE_BUFFER;i.Dst[0].Register.WriteMask=1;
    i.Src[0]=operand(TGSI_FILE_TEMPORARY,63,0);i.Src[1]=operand(TGSI_FILE_TEMPORARY,t,c);
    assert(!instruction(b,&i));
}
/* Submit identical native words to the validator, independently of the
 * expression proof. A final unpaired warp must never get peer access. */
static void check_peer_capacity(const struct opengpu_cs_shared *shared)
{
    struct build b={0};
    word(&b,0x01007557u);word(&b,0xc1007057u | shared->lanes<<15);
    scalar(&b,shared->base);
    word(&b,2u<<20 | 8u<<15 | 1u<<12 | 11u<<7 | 0x13u); /* x11 = local * 4 */
    word(&b,10u<<20 | 11u<<15 | 12u<<7 | 0x33u);
    word(&b,1u<<25 | 12u<<15 | 6u<<12 | 1u<<7 | 0x27u);
    word(&b,0x0330000fu);word(&b,0x0000000bu);
    word(&b,64u<<20 | 11u<<15 | 4u<<12 | 11u<<7 | 0x13u);
    word(&b,10u<<20 | 11u<<15 | 12u<<7 | 0x33u);
    word(&b,1u<<25 | 12u<<15 | 6u<<12 | 2u<<7 | 0x07u);
    word(&b,0x0330000fu);word(&b,OPENGPU_SHADER_CEASE);
    for (unsigned n=16;n<=128;n+=16)
        assert(opengpu_compute_shader_validate_words_shared_resources(b.p.code,b.p.words,12,n,
            false,false,false,true,false,false,false,false,false,shared->base,shared->bytes,shared->lanes)
            == (n%32==0));
}

static void check_coordinates(const struct opengpu_cs_shared *shared, unsigned height)
{
    const uint32_t grid[]={1,1,1}, group[]={0,0,0}, local[]={4,height,8};
    const unsigned items=32*height, kind=height==4 ? EXPR_BITS : EXPR_DIGITS;
    struct build b={0};
    b.shared=shared;b.next_reg=2;b.buffers=1;
    memcpy(b.p.fixed_block,local,sizeof(local));
    b.sys_mask[0]=7;b.sys_name[0]=TGSI_SEMANTIC_THREAD_ID;
    b.nimm=1;b.imm[0][0]=2;b.imm[0][1]=4;
    word(&b,0x01007557u);
    for(unsigned c=0;c<3;c++){
        b.declared[c]=1;
        alu(&b,TGSI_OPCODE_MOV,c,1,operand(TGSI_FILE_SYSTEM_VALUE,0,c),operand(0,0,0));
        assert(b.expr[c][0].kind==kind);
        output(&b,c,c,0);
    }
    const struct shared_expr x=b.expr[0][0], y=b.expr[1][0];
    assert(!expression_op(TGSI_OPCODE_UADD,x,x,items,16).kind);
    assert(!expression_op(TGSI_OPCODE_UADD,x,y,items,16).kind);
    alu(&b,TGSI_OPCODE_SHL,1,1,operand(TGSI_FILE_TEMPORARY,1,0),operand(TGSI_FILE_IMMEDIATE,0,0));
    b.imm[0][1]=4*height;
    alu(&b,TGSI_OPCODE_UMUL,2,1,operand(TGSI_FILE_TEMPORARY,2,0),operand(TGSI_FILE_IMMEDIATE,0,1));
    if (height==3) {
        const struct shared_expr scaled_z=b.expr[2][0], scaled_y=b.expr[1][0];
        assert(!expression_op(TGSI_OPCODE_UADD,x,scaled_z,items,16).kind);
        assert(!expression_op(TGSI_OPCODE_OR,x,scaled_y,items,16).kind);
        assert(!expression_op(TGSI_OPCODE_UMUL,y,(struct shared_expr){EXPR_CONSTANT,0,3},items,16).kind);
        assert(expression_op(TGSI_OPCODE_UADD,scaled_y,x,items,16).kind==EXPR_DIGITS);
    }
    output(&b,6,2,0);
    alu(&b,TGSI_OPCODE_UADD,1,1,operand(TGSI_FILE_TEMPORARY,1,0),operand(TGSI_FILE_TEMPORARY,2,0));
    assert(b.expr[1][0].kind==kind);
    alu(&b,TGSI_OPCODE_UADD,0,1,operand(TGSI_FILE_TEMPORARY,0,0),operand(TGSI_FILE_TEMPORARY,1,0));
    assert(b.expr[0][0].kind==EXPR_LOCAL);
    output(&b,3,0,0);
    b.imm[0][1]=4;
    /* Both channels read the old X. The address stays symbolic while
     * Y must be computed before X is replaced. */
    b.declared[0]=3;
    struct tgsi_full_src_register shifts=operand(TGSI_FILE_IMMEDIATE,0,0);
    shifts.Register.SwizzleY=1;
    alu(&b,TGSI_OPCODE_SHL,0,3,operand(TGSI_FILE_TEMPORARY,0,0),shifts);
    assert(b.expr[0][0].kind==EXPR_LOCAL && b.expr[0][0].scale==4);
    assert(!b.expr[0][1].kind && b.reg[0][1]);
    output(&b,4,0,0);output(&b,5,0,1);
    word(&b,0x0330000fu);word(&b,OPENGPU_SHADER_CEASE);
    assert(!b.failed && opengpu_compute_shader_validate_words_shared_resources(b.p.code,b.p.words,12,items,
        false,false,false,true,false,false,false,false,false,shared->base,shared->bytes,shared->lanes));
    uint32_t values[896];
    memset(values,0xff,sizeof(values));
    struct cs_vm_view views[4]={{values,sizeof(values),3}};
    cs_vm_group(b.p.code,b.p.words,grid,group,local,views);
    for(unsigned i=0;i<items;i++){
        assert(values[i]==i%4 && values[128+i]==i/4%height);
        assert(values[256+i]==i/(4*height) && values[384+i]==i);
        assert(values[768+i]==i/(4*height)*(4*height));
        assert(values[512+i]==4*i && values[640+i]==16*i);
    }
    b.p.fixed_block[2]=128/(4*height)+1;assert(!shared_items(&b));
    b.p.fixed_block[2]=UINT32_MAX;assert(!shared_items(&b));
    b.p.fixed_block[2]=0;assert(!shared_items(&b));
    const struct shared_expr mask={EXPR_CONSTANT,0,16}, id={EXPR_LOCAL,1,0};
    assert(expression_op(TGSI_OPCODE_XOR,id,mask,items,16).kind==EXPR_PEER);
    assert(!expression_op(TGSI_OPCODE_XOR,id,mask,48,16).kind);
}

int main(void)
{
    struct opengpu_cs_shared shared={0x10000000,16384,16,16384};
    check_peer_capacity(&shared);
    check_coordinates(&shared,4);
    check_coordinates(&shared,3);
    struct build b={0};b.shared=&shared;b.next_reg=2;b.buffers=1;
    b.p.fixed_block[0]=128;b.p.fixed_block[1]=b.p.fixed_block[2]=1;
    b.sys_mask[0]=b.sys_mask[1]=7;b.sys_name[0]=TGSI_SEMANTIC_THREAD_ID;b.sys_name[1]=TGSI_SEMANTIC_BLOCK_ID;
    for(unsigned t=0;t<64;t++)b.declared[t]=15;
    b.nimm=2;b.imm[0][0]=0;b.imm[0][1]=7;b.imm[0][2]=11;b.imm[0][3]=19;
    b.imm[1][0]=3;b.address_declared=5;b.counters=255;
    word(&b,0x01007557u);
#define I(c) operand(TGSI_FILE_IMMEDIATE,0,c)
#define T(t,c) operand(TGSI_FILE_TEMPORARY,t,c)
#define LOCAL operand(TGSI_FILE_SYSTEM_VALUE,0,0)
#define GROUP operand(TGSI_FILE_SYSTEM_VALUE,1,0)
    /* NIR packs the byte addresses of shared uint and SSBO uvec2 into
     * the X and Y components of a single shift. */
    b.imm[1][1]=2;
    struct tgsi_full_src_register shifts=operand(TGSI_FILE_IMMEDIATE,1,1);
    shifts.Register.SwizzleY=0;
    alu(&b,TGSI_OPCODE_SHL,43,3,LOCAL,shifts);
    assert(b.expr[43][0].kind==EXPR_LOCAL && b.expr[43][0].scale==4);
    assert(b.expr[43][1].kind==EXPR_LOCAL && b.expr[43][1].scale==8);
    struct tgsi_full_src_register constants=I(1);constants.Register.SwizzleY=2;
    alu(&b,TGSI_OPCODE_UADD,2,3,GROUP,constants); /* (group+7,group+11) */
    struct tgsi_full_src_register swapped=T(2,1);swapped.Register.SwizzleY=0;
    struct tgsi_full_src_register original=T(2,0);original.Register.SwizzleY=1;
    alu(&b,TGSI_OPCODE_SHL,2,3,swapped,original); /* simultaneous alias/swizzle */
    alu(&b,TGSI_OPCODE_UARL,2,1,operand(TGSI_FILE_IMMEDIATE,1,0),I(0));
    unsigned counter_slot=b.resource_address;assert(counter_slot>=2&&counter_slot<=21);
    /* Partial replacement releases only x; y and the captured counter address
     * must survive. The expression itself must never read a reused hint. */
    alu(&b,TGSI_OPCODE_UADD,2,1,LOCAL,I(3));
    for(unsigned t=4;t<=42;t++) {
        alu(&b,TGSI_OPCODE_UADD,t,1,GROUP,I(1));
        alu(&b,TGSI_OPCODE_UADD,t,1,LOCAL,I(1));
    }
    assert(b.resource_address==counter_slot);
    alu(&b,TGSI_OPCODE_UADD,2,1,T(2,0),T(2,1)); /* expr -> resident, src == dst */
    counter_read(&b);
    output(&b,0,2,0);output(&b,1,2,1);output(&b,2,3,0);output(&b,3,42,0);
    output(&b,4,43,0);output(&b,5,43,1);
    word(&b,0x0330000fu);word(&b,OPENGPU_SHADER_CEASE);assert(!b.failed&&b.p.words<=512);
    assert(opengpu_compute_shader_validate_words_shared_resources(b.p.code,b.p.words,12,128,
        false,false,false,true,false,false,false,true,false,shared.base,shared.bytes,shared.lanes));
    uint32_t bytes[16+768+16],counters[8];
    for(unsigned i=0;i<800;i++)bytes[i]=0xfeedabcd;
    for(unsigned i=0;i<8;i++)counters[i]=0xc0000000u+i;
    struct cs_vm_view views[4]={{bytes+16,3072,3}},counter={counters,32,3};
    const uint32_t grid[3]={4,1,1},group[3]={3,0,0},local[3]={128,1,1};
    cs_vm_group_resources_counters_checked(b.p.code,b.p.words,grid,group,local,views,NULL,NULL,NULL,&counter,0);
    for(unsigned id=0;id<128;id++) {
        assert(bytes[16+id]==163859u+id);assert(bytes[16+128+id]==163840u);
        assert(bytes[16+256+id]==0xc0000003u);assert(bytes[16+384+id]==id+7);
        assert(bytes[16+512+id]==4*id && bytes[16+640+id]==8*id);
    }
    for(unsigned i=0;i<16;i++)assert(bytes[i]==0xfeedabcd&&bytes[784+i]==0xfeedabcd);
    for(unsigned i=0;i<8;i++)assert(counters[i]==0xc0000000u+i);
    /* Twenty genuinely resident values still exhaust the exact old physical
     * pool. Symbolic reuse does not invent more physical registers. */
    struct build capacity={0};capacity.shared=&shared;capacity.next_reg=2;
    capacity.p.fixed_block[0]=128;capacity.p.fixed_block[1]=capacity.p.fixed_block[2]=1;
    capacity.sys_mask[1]=1;capacity.sys_name[1]=TGSI_SEMANTIC_BLOCK_ID;
    capacity.nimm=1;capacity.imm[0][1]=7;
    for(unsigned t=0;t<64;t++)capacity.declared[t]=1;
    for(unsigned t=0;t<20;t++)alu(&capacity,TGSI_OPCODE_UADD,t,1,GROUP,I(1));
    struct tgsi_full_instruction excess=tgsi_default_full_instruction();
    excess.Instruction.Opcode=TGSI_OPCODE_UADD;excess.Instruction.NumSrcRegs=2;
    excess.Instruction.NumDstRegs=1;excess.Dst[0].Register.File=TGSI_FILE_TEMPORARY;
    excess.Dst[0].Register.Index=20;excess.Dst[0].Register.WriteMask=1;
    excess.Src[0]=GROUP;excess.Src[1]=I(1);assert(instruction(&capacity,&excess)<0);
    (void)cs_vm_group;
    printf("shared symbolic-register reuse: partial/swizzle/alias/39 replacements/ADDR2, %u words PASS (CPU only)\n",b.p.words);
    return 0;
}
