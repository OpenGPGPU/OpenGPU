/* Actual Mesa texture state tracker, real callbacks and kernel publication.
 * Included by the existing buffer fixture to share its independent byte VM. */
#include "tgsi/tgsi_text.h"
static void namespace_write(const char *directory, const char *name, const char *suffix,
    const void *data, size_t bytes)
{
    char path[4096];
    assert(snprintf(path,sizeof(path),"%s/%s.%s",directory,name,suffix)>0);
    FILE *f=fopen(path,"wx");assert(f);
    assert(fwrite(data,1,bytes,f)==bytes&&!fclose(f));
}

static void namespace_export(const char *directory, const char *name,
    const struct cs_buffer_kernel_input *input, const struct cs_buffer_kernel_result *records,
    void *frontend, const unsigned *sampler_slots, unsigned count, unsigned storage_count, unsigned epoch)
{
    namespace_write(directory,name,"textures",records->textures,records->texture_bytes);
    namespace_write(directory,name,"storage",records->storage,records->storage_bytes);
    namespace_write(directory,name,"shader",records->code,records->code_bytes);
    if (records->image_bytes)
        namespace_write(directory, name, "images", records->images, records->image_bytes);
    if (records->uniform_bytes)
        namespace_write(directory, name, "uniforms", records->uniforms, records->uniform_bytes);
    if (records->indirect_bytes)
        namespace_write(directory, name, "indirect", records->indirect, records->indirect_bytes);
    char text[16384];unsigned used=0;
#define NS_FIELD(...) do { int n=snprintf(text+used,sizeof(text)-used,__VA_ARGS__); \
    assert(n>0&&(unsigned)n<sizeof(text)-used);used+=(unsigned)n; } while(0)
    NS_FIELD("context=%u\ntexture.root=%u\nstorage.root=%u\nactive=%u\nepoch=%u\n",
        records->context,records->texture_root,records->storage_root,count,epoch);
    NS_FIELD("texture.version=%u\nkernarg=%llu\ngrid.x=%u\n",
        input->texture_version ? input->texture_version : 1, (unsigned long long)records->kernarg, records->grid[0]);
    if (records->image_bytes)
        NS_FIELD("image.root=%u\n", records->image_root);
    if (records->uniform_bytes)
        NS_FIELD("uniform.root=%u\n", records->uniform_root);
    if (records->indirect_bytes)
        NS_FIELD("indirect.root=%u\nindirect.offset=%u\n", records->indirect_base, records->indirect_offset);
    if (records->counter_bytes) {
        const struct drm_opengpu_compute_counter_source *source = &input->counter_source.source;
        namespace_write(directory, name, "counters", records->counters, records->counter_bytes);
        namespace_write(directory, name, "counter-data", bos[source->handle].data, bos[source->handle].size);
        NS_FIELD("counter.root=%u\ncounter.offset=%llu\n",
            records->counter_root, (unsigned long long)source->offset);
    }
    for(unsigned i=0;i<count;i++) {
        const unsigned native = sampler_slots ? sampler_slots[i] : i;
        NS_FIELD("sampler.%u.api=%u\n",i,cs_frontend_sampler_binding(frontend,native));
    }
    for(unsigned native=0;native<storage_count;native++)
        NS_FIELD("storage.%u.api=%u\n",native,cs_frontend_storage_binding(frontend,native));
    unsigned segments=0;
    for(unsigned slot=2;slot<43;slot++) {
        const struct drm_opengpu_resource *b=&input->bindings[slot];if(!b->handle)continue;
        assert(b->size<=1024);
        char suffix[64];assert(snprintf(suffix,sizeof(suffix),"memory%u",segments)>0);
        namespace_write(directory,name,suffix,bos[b->handle].data+b->offset,b->size);
        NS_FIELD("memory.%u.va=%llu\nmemory.%u.bytes=%llu\nmemory.%u.slot=%u\n",
            segments,(unsigned long long)records->binding_va[slot],segments,
            (unsigned long long)b->size,segments,slot);segments++;
    }
    NS_FIELD("segments=%u\n",segments);
    namespace_write(directory,name,"properties",text,used);
#undef NS_FIELD
}

static uint32_t namespace_expected(unsigned epoch, const unsigned *units, unsigned count, unsigned item)
{
    uint32_t value=0x713a2b09u;
    for(unsigned i=0;i<count;i++)value=(count==32?value:value*33u)^
        (count==32?(units[i]+8)<<(i%3==0?1+i%7:0):sample(epoch,units[i],item));
    if(count==32)value=value*33u^sample(epoch,units[31],item);
    return value;
}

struct namespace_components { unsigned seen, calls; };
static void namespace_reject(const struct tgsi_token *tokens)
{
    struct opengpu_cs_program output,before;memset(&output,0xa5,sizeof(output));before=output;
    assert(opengpu_cs_emit(tokens,&output)&&!memcmp(&output,&before,sizeof(output)));
}
static void namespace_tgsi(const char *text,struct tgsi_token tokens[1024])
{
    assert(tgsi_text_translate(text,tokens,1024));
    struct tgsi_header h;memcpy(&h,tokens,4);
    for(unsigned pos=2;pos<2u+h.BodySize;) {
        struct tgsi_token t;memcpy(&t,tokens+pos,4);
        if(t.Type==TGSI_TOKEN_TYPE_INSTRUCTION) {
            struct tgsi_instruction i;memcpy(&i,tokens+pos,4);
            /* Mesa's text assembler omits the typed texture return field. The
             * real ESSL/NTT path supplies UINT; use that canonical encoding. */
            if(i.Opcode==TGSI_OPCODE_TXF || i.Opcode==TGSI_OPCODE_TG4) {
                assert(i.Texture&&!i.Label);
                struct tgsi_instruction_texture *texture=(struct tgsi_instruction_texture *)(tokens+pos+1);
                texture->ReturnType=TGSI_RETURN_TYPE_UINT;
            }
            pos+=1+i.NrTokens;
        } else pos+=t.NrTokens;
    }
}
static uint32_t namespace_component(void *opaque,unsigned unit,uint32_t index,unsigned component,int query)
{
    struct namespace_components *c=opaque;assert(!unit&&(index==0||index==7)&&!query&&component<4);
    c->seen|=1u<<component;c->calls++;return (component+1)*11+index;
}

static void namespace_liveness(const char *directory)
{
    static const struct {const char *body;unsigned mask;uint32_t result[4];} tests[]={
        {"TXF TEMP[0], IMM[0].xxxx, SAMP[0], BUFFER\nSTORE BUFFER[0].xyzw, IMM[0].xxxx, TEMP[0]\n",15,{11,22,33,44}},
        {"MOV TEMP[0], IMM[0].xxxx\nTXF TEMP[0], TEMP[0], SAMP[0], BUFFER\nSTORE BUFFER[0].xyzw, IMM[0].xxxx, TEMP[0]\n",15,{11,22,33,44}},
        {"TXF TEMP[0], IMM[0].xxxx, SAMP[0], BUFFER\nMOV TEMP[0].y, IMM[0].yyyy\nSTORE BUFFER[0].xyzw, IMM[0].xxxx, TEMP[0]\n",13,{11,7,33,44}},
        {"TXF TEMP[0], IMM[0].xxxx, SAMP[0], BUFFER\nMOV TEMP[1], TEMP[0].wzyx\nSTORE BUFFER[0].xyzw, IMM[0].xxxx, TEMP[1]\n",15,{44,33,22,11}},
        {"TXF TEMP[0], IMM[0].xxxx, SAMP[0], BUFFER\nMOV TEMP[1], TEMP[0].yyyy\nSTORE BUFFER[0].xyzw, IMM[0].xxxx, TEMP[1]\n",2,{22,22,22,22}},
        {"TXF TEMP[0], IMM[0].xxxx, SAMP[0], BUFFER\nMOV TEMP[0], IMM[0]\nSTORE BUFFER[0].xyzw, IMM[0].xxxx, TEMP[0]\n",1,{0,7,9,0}},
    };
    for(unsigned test=0;test<sizeof(tests)/sizeof(tests[0]);test++) {
        char text[4096];struct tgsi_token tokens[1024];struct opengpu_cs_program code;
        assert(snprintf(text,sizeof(text),"COMP\nDCL SAMP[0]\nDCL SVIEW[0], BUFFER, UINT\n"
            "DCL BUFFER[0]\nDCL TEMP[0..1]\nIMM[0] UINT32 {0,7,9,0}\n%sEND\n",tests[test].body)>0);
        namespace_tgsi(text,tokens);assert(!opengpu_cs_emit(tokens,&code));
        assert(opengpu_compute_shader_validate_words_all_resources(code.code,code.words,
            12,128,false,false,true,true,false,false,false));
        uint32_t output[8];for(unsigned i=0;i<8;i++)output[i]=0xa5a5a5a5u;
        struct cs_vm_view views[4]={{output,sizeof(output),3},{0},{0},{0}};
        struct namespace_components components={0};
        const struct cs_vm_resources resources={&components,namespace_component,NULL};
        const uint32_t one[3]={1,1,1},group[3]={0};
        cs_vm_group_resources_checked(code.code,code.words,one,group,one,views,NULL,NULL,&resources);
        assert(components.seen==tests[test].mask&&components.calls==__builtin_popcount(tests[test].mask));
        for(unsigned i=0;i<8;i++)assert(output[i]==(i<4?tests[test].result[i]:0xa5a5a5a5u));
        if(test==5) {
            struct tgsi_token copy[1024];unsigned count=tgsi_num_tokens(tokens),fetch=0;
            for(unsigned pos=2;pos<count;) {
                struct tgsi_token t;memcpy(&t,tokens+pos,4);
                if(t.Type==TGSI_TOKEN_TYPE_INSTRUCTION) {
                    struct tgsi_instruction i;memcpy(&i,tokens+pos,4);
                    if(i.Opcode==TGSI_OPCODE_TXF){fetch=pos;break;}
                    pos+=1+i.NrTokens;
                } else pos+=t.NrTokens;
            }
            assert(fetch);
            for(unsigned bad=0;bad<3;bad++) {
                memcpy(copy,tokens,count*4);
                struct tgsi_dst_register *dst=(struct tgsi_dst_register *)(copy+fetch+2);
                if(!bad)dst->WriteMask=0;
                else if(bad==1)dst->Index=2;
                else dst->File=TGSI_FILE_BUFFER;
                namespace_reject(copy);
            }
            namespace_write(directory,"unused-fetch","shader",code.code,code.words*4);
            /* The actual CU must fault the retained fetch even though every
             * TGSI result channel is overwritten before any source reads it. */
            assert(snprintf(text,sizeof(text),"COMP\nDCL SAMP[0]\nDCL SVIEW[0], BUFFER, UINT\n"
                "DCL BUFFER[0]\nDCL TEMP[0..1]\nIMM[0] UINT32 {9999,7,9,0}\n%sEND\n",tests[test].body)>0);
            namespace_tgsi(text,tokens);assert(!opengpu_cs_emit(tokens,&code));
            namespace_write(directory,"unused-fault","shader",code.code,code.words*4);
        }
    }
}

static void namespace_coordinate_reuse(void)
{
    for(unsigned overwrite=0;overwrite<2;overwrite++) {
        char text[1024];struct tgsi_token tokens[1024];struct opengpu_cs_program code;
        assert(snprintf(text,sizeof(text),"COMP\nDCL SAMP[0]\nDCL SVIEW[0], BUFFER, UINT\n"
            "DCL BUFFER[0]\nDCL TEMP[0..2]\nIMM[0] UINT32 {0,7,0,0}\n"
            "MOV TEMP[0].x, IMM[0].xxxx\nTXF TEMP[1], TEMP[0].xxxx, SAMP[0], BUFFER\n"
            "MOV TEMP[0].%c, IMM[0].yyyy\nTXF TEMP[2], TEMP[0].xxxx, SAMP[0], BUFFER\n"
            "UADD TEMP[2].x, TEMP[1].xxxx, TEMP[2].xxxx\n"
            "STORE BUFFER[0].x, IMM[0].xxxx, TEMP[2].xxxx\nEND\n",overwrite?'x':'y')>0);
        namespace_tgsi(text,tokens);assert(!opengpu_cs_emit(tokens,&code));
        assert(opengpu_compute_shader_validate_words_all_resources(code.code,code.words,
            12,128,false,false,true,true,false,false,false));
        unsigned setups=0;
        for(unsigned i=0;i<code.words;i++)
            setups+=(code.code[i]&0xfc007fffu)==0x0c00002bu;
        assert(setups==1+overwrite);
        uint32_t output[4]={0};
        struct cs_vm_view views[4]={{output,sizeof(output),3},{0},{0},{0}};
        struct namespace_components components={0};
        const struct cs_vm_resources resources={&components,namespace_component,NULL};
        const uint32_t one[3]={1,1,1},group[3]={0};
        cs_vm_group_resources_checked(code.code,code.words,one,group,one,views,NULL,NULL,&resources);
        assert(components.calls==2&&output[0]==22+7*overwrite);
    }
}

static void namespace_indirect_bindings(void)
{
    const char *declarations =
        "COMP\nDCL SV[0], THREAD_ID\nDCL TEMP[0]\nDCL ADDR[0].x\n"
        "DCL SAMP[0]\nDCL SVIEW[0], BUFFER, UINT\nDCL IMAGE[0], BUFFER, PIPE_FORMAT_R32_UINT, WR\n"
        "UARL ADDR[0].x, SV[0].xxxx\n";
    const char *operations[][2] = {
        {"TXF TEMP[0], SV[0].xxxx, SAMP[0], BUFFER\n",
         "TXF TEMP[0], SV[0].xxxx, SAMP[ADDR[0].x], BUFFER\n"},
        {"LOAD TEMP[0], IMAGE[0], SV[0].xxxx, BUFFER, PIPE_FORMAT_R32_UINT\n",
         "LOAD TEMP[0], IMAGE[ADDR[0].x], SV[0].xxxx, BUFFER, PIPE_FORMAT_R32_UINT\n"},
        {"MOV TEMP[0], SV[0].xxxx\nSTORE IMAGE[0], SV[0].xxxx, TEMP[0], BUFFER, PIPE_FORMAT_R32_UINT\n",
         "MOV TEMP[0], SV[0].xxxx\nSTORE IMAGE[ADDR[0].x], SV[0].xxxx, TEMP[0], BUFFER, PIPE_FORMAT_R32_UINT\n"},
    };
    for (unsigned op=0;op<sizeof(operations)/sizeof(operations[0]);op++) {
        char text[1024];
        struct tgsi_token tokens[1024];
        struct opengpu_cs_program code;
        assert(snprintf(text,sizeof(text),"%s%sEND\n",declarations,operations[op][0])>0);
        namespace_tgsi(text,tokens);
        assert(!opengpu_cs_emit(tokens,&code));
        assert(snprintf(text,sizeof(text),"%s%sEND\n",declarations,operations[op][1])>0);
        namespace_tgsi(text,tokens);
        namespace_reject(tokens);
    }
}

static void texture_namespace_flow(const char *directory)
{
    namespace_liveness(directory);
    namespace_coordinate_reuse();
    namespace_indirect_bindings();
    const char *names[]={"full32","low16","middle16","high16","mixed16","rgba"};
    struct pipe_screen *s=opengpu_drm_screen_create(7,NULL);assert(s);
    struct pipe_context *p=s->context_create(s,NULL,0);assert(p);
    struct pipe_resource *textures[2][48],*outputs[4],*rgba_sources[2];
    unsigned offsets[48],sizes[48];
    for(unsigned i=0;i<48;i++) {
        offsets[i]=64;sizes[i]=(i+8)*4;
        for(unsigned epoch=0;epoch<2;epoch++) {
            textures[epoch][i]=new_buffer(s,512);
            uint8_t *data=pipe_opengpu_resource_map(opengpu_resource(textures[epoch][i])->gpu);
            memset(data,0x5a,512);
            for(unsigned item=0;item<64;item++) {
                uint32_t value=sample(epoch+1,i,item);memcpy(data+64+item*4,&value,4);
            }
        }
    }
    for(unsigned epoch=0;epoch<2;epoch++) {
        rgba_sources[epoch]=new_buffer(s,512);
        uint8_t *data=pipe_opengpu_resource_map(opengpu_resource(rgba_sources[epoch])->gpu);
        memset(data,0x5a,512);
        for(unsigned item=0;item<8;item++)for(unsigned c=0;c<4;c++) {
            uint32_t value=sample(epoch+1,47,item)^(c*0x11557799u);
            memcpy(data+60+item*16+c*4,&value,4);
        }
    }
    for(unsigned i=0;i<4;i++)outputs[i]=new_buffer(s,1024);
    unsigned bound=0,checked=0;
    for(unsigned program=0;program<6;program++) {
        char path[4096],prefix[4096];const char *name=names[program];
        unsigned rgba=program==5;
        struct pipe_resource *chosen[2][48];memcpy(chosen,textures,sizeof(chosen));
        if(rgba)for(unsigned epoch=0;epoch<2;epoch++)chosen[epoch][47]=rgba_sources[epoch];
        sizes[47]=rgba?128:55*4;
        offsets[47]=rgba?60:64;
        assert(snprintf(path,sizeof(path),"%s/%s.comp",directory,name)>0);
        assert(snprintf(prefix,sizeof(prefix),"%s/%s",directory,name)>0);
        void *f=cs_frontend_compile_texture_namespace(path,prefix);assert(f);
        struct opengpu_cs_program code;assert(!opengpu_cs_emit(cs_frontend_tokens(f),&code));
        unsigned count=rgba?1:program?16:32,units[32];
        for(unsigned i=0;i<count;i++)units[i]=rgba?47:!program?16+i:program==1?i:program==2?16+i:program==3?32+i:(17*i)%48;
        assert(code.textures==(count==32?UINT32_MAX:(1u<<count)-1)&&code.writes==15&&code.words<=512);
        uint64_t seen=0;
        for(unsigned native=0;native<count;native++) {
            unsigned api=cs_frontend_sampler_binding(f,native);assert(api<48);seen|=UINT64_C(1)<<api;
        }
        uint64_t wanted=0;for(unsigned i=0;i<count;i++)wanted|=UINT64_C(1)<<units[i];assert(seen==wanted);
        struct pipe_shader_buffer storage[4];
        for(unsigned native=0;native<4;native++) {
            unsigned api=cs_frontend_storage_binding(f,native);assert(api<4);
            storage[native]=(struct pipe_shader_buffer){.buffer=outputs[api],.buffer_size=1024};
        }
        p->set_shader_buffers(p,PIPE_SHADER_COMPUTE,0,4,storage,15);
        struct pipe_compute_state state={.ir_type=PIPE_SHADER_IR_TGSI,.prog=cs_frontend_tokens(f)};
        void *cs=p->create_compute_state(p,&state);assert(cs);p->bind_compute_state(p,cs);
        const struct pipe_grid_info grid={.work_dim=1,.block={4,1,1},.grid={1,1,1}};
        for(unsigned epoch=0;epoch<2;epoch++) {
            for(unsigned i=0;i<4;i++)memset(pipe_opengpu_resource_map(opengpu_resource(outputs[i])->gpu),0xa5,1024);
            bound=cs_frontend_textures(f,p,chosen[epoch],offsets,sizes,bound,rgba?47:48);assert(bound==count);
            /* Keep the first job pending while the actual state tracker
             * creates a different set of native views for the same pipe. */
            unsigned before=buffer_submissions;wait_error=1;p->launch_grid(p,&grid);
            assert(buffer_submissions==before+1&&jobs[next_sync-1].live);
            unsigned sync=next_sync-1;
            char capture[64];assert(snprintf(capture,sizeof(capture),"%s-epoch%u",name,epoch+1)>0);
            namespace_export(directory,capture,buffer_jobs[sync].input,&buffer_jobs[sync].records,
                f,NULL,count,4,epoch+1);
            unsigned refs=buffer_jobs[sync].records.retained_objects;
            assert(refs==count+5); /* shader + four outputs + active sources only */
            bound=cs_frontend_textures(f,p,chosen[1-epoch],offsets,sizes,bound,rgba?47:48);
            wait_error=0;p->memory_barrier(p,PIPE_BARRIER_ALL);assert(!jobs[sync].live);
            for(unsigned b=0;b<4;b++) {
                const uint32_t *data=pipe_opengpu_resource_map(opengpu_resource(outputs[b])->gpu);
                for(unsigned item=0;item<256;item++)assert(data[item]==(item<4?
                    rgba?sample(epoch+1,47,item)^(b*0x11557799u):
                    namespace_expected(epoch+1,units,count,item)^(b*0x10203u):0xa5a5a5a5u));
            }
            checked+=4*4;
        }
        /* An absent active global binding must not inherit a stale native
         * view. Other unbound global units do not become task inputs. */
        struct pipe_resource *missing[48];memcpy(missing,chosen[0],sizeof(missing));
        unsigned active=cs_frontend_sampler_binding(f,0);missing[active]=NULL;
        bound=cs_frontend_textures(f,p,missing,offsets,sizes,bound,rgba?47:48);reject_launch(p,&grid);
        for(unsigned i=0;i<48;i++)if(!(wanted&(UINT64_C(1)<<i)))missing[i]=NULL;
        missing[active]=chosen[0][active];
        bound=cs_frontend_textures(f,p,missing,offsets,sizes,bound,rgba?47:48);
        unsigned before=buffer_submissions;p->launch_grid(p,&grid);assert(buffer_submissions==before+1);
        p->memory_barrier(p,PIPE_BARRIER_ALL);
        p->delete_compute_state(p,cs);cs_frontend_destroy(f);
    }
    for(unsigned negative=0;negative<2;negative++) {
        char path[4096],prefix[4096];const char *name=negative?"too-many":"invalid48";
        assert(snprintf(path,sizeof(path),"%s/%s.comp",directory,name)>0);
        assert(snprintf(prefix,sizeof(prefix),"%s/%s",directory,name)>0);
        assert(!cs_frontend_compile_texture_namespace(path,prefix));
    }
    p->set_sampler_views(p,PIPE_SHADER_COMPUTE,0,0,32,false,NULL);
    p->set_shader_buffers(p,PIPE_SHADER_COMPUTE,0,4,NULL,0);
    for(unsigned i=0;i<48;i++)for(unsigned epoch=0;epoch<2;epoch++)pipe_resource_reference(&textures[epoch][i],NULL);
    for(unsigned epoch=0;epoch<2;epoch++)pipe_resource_reference(&rgba_sources[epoch],NULL);
    for(unsigned i=0;i<4;i++)pipe_resource_reference(&outputs[i],NULL);
    p->destroy(p);s->destroy(s);no_leaks();
    printf("TEXTURE_NAMESPACE_CPU_PASS globalUnits=48 nativeCapacity=32 selections=6 returnedWords=%u realMesaStateTracker=true retainedRebind=true missingActiveRejected=true unusedGlobalUnitsExcluded=true fullRGBA=true componentDefUse=true noGPU=true\n",checked);
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
#include "opengpu_native_tess_uniform_emit.h"

static void checked_texture_control_flow(void)
{
    const char *gather = "TG4 TEMP[0], IMM[0], IMM[0].xxxx, SAMP[0], 2D\n";
    const struct opengpu_native_tess_texture_link link = {.samplers = 1, .units = {7}};
    for (unsigned position = 0; position < 3; ++position) {
        char text[1024];
        struct tgsi_token tokens[1024];
        struct opengpu_cs_program program, original;
        struct opengpu_cs_texture_info info = {.targets = {0, 5}, .shadows = 2};
        const struct opengpu_cs_texture_info before = info;
        int length = snprintf(text, sizeof(text),
            "COMP\nDCL SAMP[0]\nDCL SVIEW[0], 2D, UINT\nDCL TEMP[0]\n"
            "DCL SV[0], THREAD_ID\nIMM[0] UINT32 {0,0,0,0}\n"
            "%sUIF SV[0].xxxx\n%sENDIF\n%sEND\n",
            position == 0 ? gather : "", position == 1 ? gather : "", position == 2 ? gather : "");
        assert(length > 0 && (size_t)length < sizeof(text));
        namespace_tgsi(text, tokens);
        namespace_reject(tokens); /* No linked sampler. */
        memset(&program, 0xa5, sizeof(program));
        original = program;
        int result = opengpu_cs_emit_linked_textures(tokens, NULL, &link, &program, NULL, &info);
        if (position == 0) {
            assert(!result && program.textures == 1 && info.mip_units == 1 &&
                   !info.array_units && !info.multisample_units &&
                   info.targets[1] == before.targets[1] && info.shadows == before.shadows);
        } else {
            assert(result < 0 && !memcmp(&program, &original, sizeof(program)) &&
                   !memcmp(&info, &before, sizeof(info)));
        }
    }
}
#include "opengpu_six_stage_texture_abi.h"

static uint32_t checked_count, checked_map, checked_epoch;
static void *checked_frontend;

static void check_sampler_snapshot(const struct cs_buffer_kernel_input *input,
    const struct cs_buffer_kernel_result *records)
{
    assert(input->texture_version == OPENGPU_COMPUTE_TEXTURE_CHECKED_VERSION);
    const uint32_t *root = records->textures;
    assert(root[0] == OPENGPU_SIX_STAGE_TEXTURE_ROOT_MAGIC &&
           root[2] == OPENGPU_SIX_STAGE_TEXTURE_VERSION &&
           root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_IDENTITY_CONTEXT_WORD] == records->context &&
           root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_STAGE_WORD] == OPENGPU_SIX_STAGE_TEXTURE_STAGE_COMPUTE);
    assert(root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_BINDINGCOUNT_WORD] == checked_count &&
           root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_ACTIVEMASK_WORD] == (1u << checked_count) - 1 &&
           root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_APIMAP_0_WORD] == checked_map);
    assert(input->bindings[3].handle && input->bindings[19].handle &&
           !!input->bindings[18].handle == (checked_count == 3));
    assert(records->storage_bytes == 256 && records->retained_objects == checked_count + 3);
    assert(records->grid[0] == 2 && input->command.launch.local[0] == 4);
    assert(input->command.bindings[0].slot == 35 && input->command.bindings[1].slot == 36 &&
           input->command.bindings[0].access == OPENGPU_COMPUTE_STORAGE_READ &&
           input->command.bindings[1].access == (OPENGPU_COMPUTE_STORAGE_READ | OPENGPU_COMPUTE_STORAGE_WRITE));
    const uint32_t *words = records->code;
    unsigned selects = 0;
    for (unsigned i = 0; i < records->code_bytes / sizeof(*words); i++)
        selects += (words[i] & 0xfe00007fu) ==
            (OPENGPU_SIX_STAGE_TEXTURE_ARRAY_SELECT_FUNCTION << 26 | 1u << 25 | 0x2bu);
    assert(selects == 2);
    if (buffer_artifacts) {
        char name[48];
        const unsigned slots[3] = {0, checked_count == 3 ? 15 : 16, 16};
        assert(snprintf(name, sizeof(name), "checked-arrays-epoch%u", checked_epoch) > 0);
        namespace_export(buffer_artifacts, name, input, records, checked_frontend, slots, checked_count, 2,
            checked_epoch);
    }
}

static void checked_sampler_dispatch(struct pipe_context *p, const struct pipe_grid_info *grid,
    uint32_t expected_count, uint32_t expected_map)
{
    const unsigned before = buffer_submissions, context = last_compute_context;
    checked_count = expected_count;
    checked_map = expected_map;
    checked_epoch++;
    p->launch_grid(p, grid);
    assert(buffer_submissions == before + 1 && !jobs[next_sync - 1].live);
    assert(!context || last_compute_context == context);
}

static void checked_sampler_array_flow(const char *directory)
{
    char path[4096];
    assert(snprintf(path, sizeof(path), "%s/checked-arrays.comp", directory) > 0);
    void *front = cs_frontend_compile_checked_textures(path, NULL);
    assert(front && cs_frontend_sampler_binding(front, 0) == 8 &&
           cs_frontend_sampler_binding(front, 15) == 23 && cs_frontend_sampler_binding(front, 16) == 43);
    struct pipe_screen *s = opengpu_drm_screen_create(7, NULL);
    assert(s && s->get_shader_param(s, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_PREFERRED_IR) == PIPE_SHADER_IR_TGSI);
    s->destroy(s);
    features |= OPENGPU_DRIVER_FEATURE_COMPUTE_CHECKED_TEXTURES;
    s = opengpu_drm_screen_create(7, NULL);
    assert(s && s->get_shader_param(s, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_PREFERRED_IR) == PIPE_SHADER_IR_NIR);
    assert(s->get_shader_param(s, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_MAX_SAMPLER_VIEWS) == 32);
    assert(!s->get_param(s, PIPE_CAP_COMPUTE));
    struct pipe_context *p = s->context_create(s, NULL, 0);
    assert(p);
    const struct pipe_compute_state state = {
        .ir_type = PIPE_SHADER_IR_NIR, .prog = cs_frontend_take_linked_nir(front),
    };
    assert(state.prog);
    void *shader = p->create_compute_state(p, &state);
    assert(shader);
    p->bind_compute_state(p, shader);
    struct pipe_resource *indices = new_buffer(s, 64), *results = new_buffer(s, 64);
    const struct pipe_shader_buffer storage[2] = {
        {.buffer = indices, .buffer_size = 32}, {.buffer = results, .buffer_size = 64},
    };
    p->set_shader_buffers(p, PIPE_SHADER_COMPUTE, 0, 2, storage, 2);
    struct pipe_resource *textures[48] = {0}, *last = new_buffer(s, 64);
    unsigned offsets[48] = {0}, sizes[48] = {0};
    textures[8] = new_buffer(s, 64);
    textures[23] = last;
    textures[43] = new_buffer(s, 64);
    for (unsigned i = 0; i < 48; i++) {
        offsets[i] = 4;
        sizes[i] = 32;
        if (textures[i]) {
            uint32_t *texels = pipe_opengpu_resource_map(opengpu_resource(textures[i])->gpu);
            assert(texels);
            texels[1] = sample(1, i, 0);
        }
    }
    uint32_t *index = pipe_opengpu_resource_map(opengpu_resource(indices)->gpu);
    void *output = pipe_opengpu_resource_map(opengpu_resource(results)->gpu);
    assert(index && output);
    *index = 0;
    memset(output, 0xa5, 64);
    const struct pipe_grid_info grid = {.work_dim = 1, .block = {4, 1, 1}, .grid = {2, 1, 1}};
    semantic = 0; /* This fixture inspects the actual Linux publication. */
    checked_frontend = front;
    checked_texture_observer = check_sampler_snapshot;
    unsigned bound = cs_frontend_textures(front, p, textures, offsets, sizes, 0, 48);
    assert(bound == 17);
    checked_sampler_dispatch(p, &grid, 3, (15u << 7) | (16u << 14));
    *index = 15;
    checked_sampler_dispatch(p, &grid, 3, (15u << 7) | (16u << 14));
    textures[23] = NULL;
    assert(cs_frontend_textures(front, p, textures, offsets, sizes, bound, 48) == bound);
    checked_sampler_dispatch(p, &grid, 2, 16u << 7);
    p->set_sampler_views(p, PIPE_SHADER_COMPUTE, 16, 1, 0, false, NULL);
    reject_launch(p, &grid);
    textures[23] = last;
    assert(cs_frontend_textures(front, p, textures, offsets, sizes, bound, 48) == bound);
    const struct pipe_sampler_view wrong_type = {
        .format = PIPE_FORMAT_R32_FLOAT, .target = PIPE_BUFFER,
        .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y,
        .swizzle_b = PIPE_SWIZZLE_Z, .swizzle_a = PIPE_SWIZZLE_W,
        .u.buf = {.offset = 4, .size = 32},
    };
    struct pipe_sampler_view *wrong = p->create_sampler_view(p, last, &wrong_type);
    assert(wrong);
    p->set_sampler_views(p, PIPE_SHADER_COMPUTE, 15, 1, 0, false, &wrong);
    pipe_sampler_view_reference(&wrong, NULL);
    reject_launch(p, &grid);
    assert(cs_frontend_textures(front, p, textures, offsets, sizes, bound, 48) == bound);
    checked_sampler_dispatch(p, &grid, 3, (15u << 7) | (16u << 14));
    p->bind_compute_state(p, NULL);
    p->delete_compute_state(p, shader);
    p->destroy(p);
    for (unsigned i = 0; i < 48; i++) pipe_resource_reference(&textures[i], NULL);
    pipe_resource_reference(&indices, NULL);
    pipe_resource_reference(&results, NULL);
    s->destroy(s);
    cs_frontend_destroy(front);
    no_leaks();
    puts("Checked ESSL320 array, original Mesa state tracker and Linux version-2 compute root PASS (CPU)");
}

static void check_compute_gather_snapshot(const struct cs_buffer_kernel_input *input,
    const struct cs_buffer_kernel_result *records)
{
    const struct drm_opengpu_compute_checked_texture_view *textures =
        (const void *)(uintptr_t)input->command.textures;
    const uint32_t *root = records->textures;
    assert(input->texture_version == OPENGPU_COMPUTE_TEXTURE_CHECKED_VERSION && input->command.texture_count == 3);
    assert(root[0] == OPENGPU_SIX_STAGE_TEXTURE_ROOT_MAGIC &&
           root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_STAGE_WORD] == OPENGPU_SIX_STAGE_TEXTURE_STAGE_COMPUTE &&
           root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_BINDINGCOUNT_WORD] == 3 &&
           root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_APIMAP_0_WORD] == ((1u << 7) | (2u << 14)));
    assert(input->bindings[3].handle && input->bindings[4].handle && input->bindings[5].handle &&
           input->bindings[3].handle != input->bindings[4].handle && input->bindings[4].handle != input->bindings[5].handle);
    const unsigned images = root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_IMAGESBASE_WORD] - records->texture_root;
    assert(images + 3 * 128 <= records->texture_bytes);
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned target = i < 2 ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D : OPENGPU_TEXTURE_BUFFER_TARGET;
        const void *image = (const uint8_t *)records->textures + images + i * 128;
        const struct drm_opengpu_compute_texture_view *view = &textures[i].view;
        assert(textures[i].unit == i && view->slot == 3 + i && view->target == target && view->level_count == 1);
        assert(get32(image, 7) == target && get32(image, 15) == records->binding_va[3 + i]);
        if (i < 2)
            assert(view->format == OPENGPU_TEXTURE_FORMAT_RGBA8UI && view->width == 2 && view->height == 2 &&
                   view->levels[0].row_pitch == 64 && input->bindings[3 + i].size == 128);
    }
    const uint32_t *words = records->code;
    bool gather = false, fetch = false, select = false;
    for (unsigned i = 0; i < records->code_bytes / sizeof(*words); ++i) {
        const uint32_t opcode = words[i] & 0xfe00007fu;
        gather |= opcode == (28u << 26 | 1u << 25 | 0x2bu);
        fetch |= opcode == (5u << 26 | 1u << 25 | 0x2bu);
        select |= opcode == (OPENGPU_SIX_STAGE_TEXTURE_ARRAY_SELECT_FUNCTION << 26 | 1u << 25 | 0x2bu);
    }
    assert(gather && fetch && select);
}

static void checked_compute_gather_flow(const char *directory)
{
    checked_texture_control_flow();
    char path[4096];
    assert(snprintf(path, sizeof(path), "%s/checked-gather.comp", directory) > 0);
    void *front = cs_frontend_compile_checked_textures(path, NULL);
    assert(front);
    struct pipe_screen *s = opengpu_drm_screen_create(7, NULL);
    assert(s);
    struct pipe_context *p = s->context_create(s, NULL, 0);
    assert(p);
    struct pipe_compute_state state = {.ir_type = PIPE_SHADER_IR_NIR, .prog = cs_frontend_take_linked_nir(front)};
    assert(state.prog && !p->create_compute_state(p, &state) && errno == ENOTSUP);
    cs_frontend_destroy(front);
    p->destroy(p);
    s->destroy(s);

    features |= OPENGPU_DRIVER_FEATURE_COMPUTE_GATHER;
    s = opengpu_drm_screen_create(7, NULL);
    assert(s && !s->get_param(s, PIPE_CAP_COMPUTE));
    p = s->context_create(s, NULL, 0);
    front = cs_frontend_compile_checked_textures(path, NULL);
    assert(p && front && cs_frontend_sampler_binding(front, 0) == 8 &&
           cs_frontend_sampler_binding(front, 1) == 9 && cs_frontend_sampler_binding(front, 2) == 43);
    state.prog = cs_frontend_take_linked_nir(front);
    void *shader = p->create_compute_state(p, &state);
    assert(shader);
    p->bind_compute_state(p, shader);
    cs_frontend_destroy(front);

    struct pipe_sampler_view *views[3] = {0};
    struct pipe_resource *textures[3] = {0};
    const struct pipe_resource image = {.format = PIPE_FORMAT_R8G8B8A8_UINT, .target = PIPE_TEXTURE_2D,
        .width0 = 2, .height0 = 2, .depth0 = 1, .array_size = 1, .bind = PIPE_BIND_SAMPLER_VIEW};
    for (unsigned i = 0; i < 2; ++i) {
        textures[i] = s->resource_create(s, &image);
        assert(textures[i]);
        const struct pipe_sampler_view view = {.format = image.format, .target = image.target,
            .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y, .swizzle_b = PIPE_SWIZZLE_Z,
            .swizzle_a = PIPE_SWIZZLE_W};
        views[i] = p->create_sampler_view(p, textures[i], &view);
        assert(views[i]);
    }
    textures[2] = new_buffer(s, 64);
    const struct pipe_sampler_view buffer = {.format = PIPE_FORMAT_R32_UINT, .target = PIPE_BUFFER,
        .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_0, .swizzle_b = PIPE_SWIZZLE_0,
        .swizzle_a = PIPE_SWIZZLE_1, .u.buf = {.offset = 4, .size = 32}};
    views[2] = p->create_sampler_view(p, textures[2], &buffer);
    assert(views[2]);
    const struct pipe_sampler_state nearest = {.wrap_s = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .wrap_t = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .min_mip_filter = PIPE_TEX_MIPFILTER_NONE};
    void *sampler = p->create_sampler_state(p, &nearest);
    assert(sampler);
    void *samplers[] = {sampler, sampler};
    p->bind_sampler_states(p, PIPE_SHADER_COMPUTE, 0, 2, samplers);
    p->set_sampler_views(p, PIPE_SHADER_COMPUTE, 0, 3, 0, false, views);
    struct pipe_shader_buffer storage[] = {
        {.buffer = new_buffer(s, 64), .buffer_size = 64}, {.buffer = new_buffer(s, 64), .buffer_size = 64},
    };
    p->set_shader_buffers(p, PIPE_SHADER_COMPUTE, 0, 2, storage, 2);
    const struct pipe_grid_info grid = {.work_dim = 1, .block = {4, 1, 1}, .grid = {1, 1, 1}};
    semantic = 0;
    checked_texture_observer = check_compute_gather_snapshot;
    const unsigned before = buffer_submissions;
    p->launch_grid(p, &grid);
    assert(buffer_submissions == before + 1 && !jobs[next_sync - 1].live);
    p->set_sampler_views(p, PIPE_SHADER_COMPUTE, 0, 1, 0, false, &views[2]);
    reject_launch(p, &grid);
    checked_texture_observer = NULL;
    p->bind_sampler_states(p, PIPE_SHADER_COMPUTE, 0, 2, NULL);
    p->set_sampler_views(p, PIPE_SHADER_COMPUTE, 0, 0, 32, false, NULL);
    p->delete_sampler_state(p, sampler);
    p->bind_compute_state(p, NULL);
    p->delete_compute_state(p, shader);
    for (unsigned i = 0; i < 3; ++i) {
        pipe_sampler_view_reference(&views[i], NULL);
        pipe_resource_reference(&textures[i], NULL);
    }
    p->destroy(p);
    for (unsigned i = 0; i < 2; ++i)
        pipe_resource_reference(&storage[i].buffer, NULL);
    s->destroy(s);
    no_leaks();
    puts("Original ESSL 3.20 compute gather with a runtime offset, sampler-array selection and buffer fetch passed the protected Linux snapshot checks.");
}

static void check_combined_resource_snapshot(const struct cs_buffer_kernel_input *input,
    const struct cs_buffer_kernel_result *records)
{
    static unsigned epoch;
    const uint32_t *root = records->textures;
    assert(input->texture_version == OPENGPU_COMPUTE_TEXTURE_CHECKED_VERSION &&
           root[0] == OPENGPU_SIX_STAGE_TEXTURE_ROOT_MAGIC &&
           root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_STAGE_WORD] == OPENGPU_SIX_STAGE_TEXTURE_STAGE_COMPUTE &&
           root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_BINDINGCOUNT_WORD] == 3 &&
           root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_APIMAP_0_WORD] == ((15u << 7) | (16u << 14)));
    assert(input->bindings[3].handle && input->bindings[18].handle &&
           input->bindings[19].handle && input->bindings[39].handle);
    assert(records->grid[0] == 2 && records->grid[1] == 1 && records->grid[2] == 1);
    assert(records->image_bytes == 1024 && records->image_root &&
           get32(records->images, 0) == OPENGPU_SHADER_IMAGE_MAGIC &&
           get32(records->images, 3) == records->context && !get32(records->images, 10) &&
           get32(records->images, 11) && get32(records->images, 13) == OPENGPU_TEXTURE_FORMAT_R32UI &&
           get32(records->images, 25) == records->binding_va[39] + 4);
    if (input->uniforms) {
        struct buffer_job job = {.records = *records};
        struct cs_vm_view views[13] = {{0}};
        assert(input->uniforms->resources.resource_flags & OPENGPU_COMPUTE_RESOURCE_CHECKED_TEXTURE_VIEWS);
        assert(input->uniforms->active_mask == 1 && records->uniform_root);
        uniform_views(&job, views);
        assert(views[1].bytes == 16 && views[1].data[0] == 7);
    } else {
        assert(input->command.texture_version == OPENGPU_COMPUTE_TEXTURE_CHECKED_VERSION &&
               !records->uniform_bytes);
    }
    if (input->with_counter_source) {
        const struct drm_opengpu_compute_counter_source *counter = &input->counter_source.source;
        assert(counter->handle && counter->offset == 4 && counter->count == 1);
        assert(records->counter_root && records->counter_bytes == 64 &&
               get32(records->counters, 3) == records->context &&
               get64(records->counters, 11) == (uint64_t)get32(records->counters, 10) + 4);
    }
    ++epoch;
    if (buffer_artifacts) {
        char name[48];
        const unsigned slots[] = {0, 15, 16};
        assert(snprintf(name, sizeof(name), "checked-resources-epoch%u", epoch) > 0);
        namespace_export(buffer_artifacts, name, input, records, checked_frontend, slots, 3, 2, epoch);
    }
}

static void check_texel_fetch_policy(const struct cs_buffer_kernel_input *input,
    const struct cs_buffer_kernel_result *records)
{
    const uint32_t *root = records->textures;
    const uint32_t marker = expected_compute_flags & OPENGPU_COMPUTE_TEXEL_FETCH_BOUNDS ? 0x80u : 0u;
    assert(input->command.launch.flags == expected_compute_flags);
    assert(input->texture_version == OPENGPU_COMPUTE_TEXTURE_CHECKED_VERSION);
    assert(root[0] == (OPENGPU_SIX_STAGE_TEXTURE_ROOT_MAGIC | marker) && root[2] == (1u | marker));
    assert(root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_BINDINGCOUNT_WORD] == 3);
    assert(root[OPENGPU_SIX_STAGE_TEXTURE_ROOT_APIMAP_0_WORD] == ((15u << 7) | (16u << 14)));
    assert(root[32] == OPENGPU_SIX_STAGE_TEXTURE_BINDING_MAGIC);
}

static void checked_sampler_resource_flow(const char *directory)
{
    char path[4096];
    assert(snprintf(path, sizeof(path), "%s/checked-arrays-mixed.comp", directory) > 0);
    void *front = cs_frontend_compile_checked_textures(path, NULL);
    assert(front);
    struct pipe_screen *s = opengpu_drm_screen_create(7, NULL);
    assert(s);
    struct pipe_context *p = s->context_create(s, NULL, 0);
    assert(p);
    struct pipe_compute_state state = {.ir_type = PIPE_SHADER_IR_NIR, .prog = cs_frontend_take_linked_nir(front)};
    const unsigned old_bindings = binding_attempts, old_requests = resource_request_attempts;
    assert(state.prog && !p->create_compute_state(p, &state) && errno == ENOTSUP);
    assert(binding_attempts == old_bindings && resource_request_attempts == old_requests);
    cs_frontend_destroy(front);
    p->destroy(p);
    s->destroy(s);

    features |= OPENGPU_DRIVER_FEATURE_COMPUTE_CHECKED_TEXTURE_RESOURCES |
        OPENGPU_DRIVER_FEATURE_COMPUTE_INDIRECT_RESOURCES_V2 |
        OPENGPU_DRIVER_FEATURE_COMPUTE_ATOMIC_COUNTERS | OPENGPU_DRIVER_FEATURE_COMPUTE_COUNTER_SOURCE;
    s = opengpu_drm_screen_create(7, NULL);
    assert(s);
    p = s->context_create(s, NULL, 0);
    assert(p);
    struct pipe_resource *textures[48] = {0}, *ubos[36] = {0}, *storage[4] = {0};
    unsigned offsets[48] = {0}, sizes[48] = {0};
    const unsigned units[] = {8, 23, 43};
    for (unsigned i = 0; i < 3; i++) {
        const unsigned unit = units[i];
        textures[unit] = new_buffer(s, 64);
        sizes[unit] = 32;
        uint32_t *texels = pipe_opengpu_resource_map(opengpu_resource(textures[unit])->gpu);
        texels[0] = sample(1, unit, 0);
    }
    storage[0] = new_buffer(s, 64);
    storage[1] = new_buffer(s, 64);
    ubos[9] = new_buffer(s, 64);
    uint32_t *data = pipe_opengpu_resource_map(opengpu_resource(ubos[9])->gpu);
    data[4] = 7;
    struct pipe_resource *image = new_buffer(s, 64);
    page_pad_next = 1;
    struct pipe_resource *counts = new_buffer(s, 64);
    page_pad_next = 1;
    struct pipe_resource *counter = new_buffer(s, 64);
    data = pipe_opengpu_resource_map(opengpu_resource(counts)->gpu);
    data[1] = 2;
    data[2] = data[3] = 1;
    data = pipe_opengpu_resource_map(opengpu_resource(counter)->gpu);
    memset(data, 0xa5, 64);
    data[1] = 0x21436587u;
    const struct pipe_image_view view = {
        .resource = image, .format = PIPE_FORMAT_R32_UINT, .access = PIPE_IMAGE_ACCESS_WRITE,
        .shader_access = PIPE_IMAGE_ACCESS_WRITE, .u.buf = {.offset = 4, .size = 32},
    };
    const struct pipe_grid_info direct = {.work_dim = 1, .block = {4, 1, 1}, .grid = {2, 1, 1}};
    const struct pipe_grid_info indirect = {
        .work_dim = 1, .block = {4, 1, 1}, .indirect = counts, .indirect_offset = 4,
    };
    unsigned bound = 0;
    checked_texture_observer = check_combined_resource_snapshot;
    assert(!pipe_opengpu_screen_compute_texel_fetch_bounds(NULL));
    for (unsigned reply = 0; reply <= 2; reply += 2) {
        texel_fetch_bounds_reply = reply;
        assert(opengpu_pipe_set_compute_texel_fetch_bounds(p, 1) < 0 && errno == EOPNOTSUPP);
    }
    texel_fetch_bounds_reply = 1;
    const char *names[] = {"checked-arrays-image", "checked-arrays-mixed", "checked-arrays-counter"};
    for (unsigned i = 0; i < 4; i++) {
        const bool robust = i == 3;
        const bool use_ubo = i != 0, use_counter = i >= 2;
        if (robust) {
            p->destroy(p);
            bound = 0;
            compute_bounds_reply = texel_fetch_bounds_reply = graphics_bounds_reply = 1;
            vertex_bounds_reply = graphics_texel_bounds_reply = native_fragment_buffer_reply = 1;
            p = s->context_create(s, NULL, PIPE_CONTEXT_ROBUST_BUFFER_ACCESS);
            assert(p);
            expected_compute_flags = OPENGPU_COMPUTE_BUFFER_BOUNDS | OPENGPU_COMPUTE_TEXEL_FETCH_BOUNDS;
        }
        assert(snprintf(path, sizeof(path), "%s/%s.comp", directory, names[robust ? 2 : i]) > 0);
        front = cs_frontend_compile_checked_textures(path, NULL);
        assert(front && cs_frontend_image_binding(front, 0) == 2);
        state.prog = cs_frontend_take_linked_nir(front);
        assert(state.prog);
        void *shader = p->create_compute_state(p, &state);
        assert(shader);
        p->bind_compute_state(p, shader);
        cs_frontend_storage(front, p, storage);
        uint32_t *index = pipe_opengpu_resource_map(opengpu_resource(storage[0])->gpu);
        *index = use_ubo ? 8 : 0;
        memset(pipe_opengpu_resource_map(opengpu_resource(storage[1])->gpu), 0xa5, 64);
        memset(pipe_opengpu_resource_map(opengpu_resource(image)->gpu), 0xa5, 64);
        bound = cs_frontend_textures(front, p, textures, offsets, sizes, bound, 48);
        assert(bound == 17);
        if (use_ubo) {
            reject_launch(p, &direct);
            unsigned ubo_offsets[36] = {[9] = 16}, ubo_sizes[36] = {[9] = 16};
            cs_frontend_ubos(front, p, ubos, ubo_offsets, ubo_sizes);
        }
        reject_launch(p, &direct);
        p->set_shader_images(p, PIPE_SHADER_COMPUTE, 0, 1, 0, &view);
        if (use_counter) {
            reject_launch(p, &direct);
            cs_frontend_counters(front, p, counter, 4, 4);
        }
        const unsigned before = buffer_submissions, indirect_before = indirect_submissions;
        checked_frontend = front;
        p->launch_grid(p, &direct);
        assert(buffer_submissions == before + 1);
        if (use_ubo) {
            p->launch_grid(p, &indirect);
            assert(buffer_submissions == before + 2 && indirect_submissions == indirect_before + 1);
        }
        if (robust) {
            compute_bounds_reply = 0;
            reject_launch(p, &direct);
            compute_bounds_reply = 1;
            texel_fetch_bounds_reply = 0;
            reject_launch(p, &indirect);
            texel_fetch_bounds_reply = 1;
            p->launch_grid(p, &indirect);
            assert(buffer_submissions == before + 3 && indirect_submissions == indirect_before + 2);
            expected_compute_flags = 0;
            compute_bounds_reply = texel_fetch_bounds_reply = graphics_bounds_reply = 0;
            vertex_bounds_reply = graphics_texel_bounds_reply = native_fragment_buffer_reply = 0;
        } else if (use_counter) {
            checked_texture_observer = check_texel_fetch_policy;
            assert(!opengpu_pipe_set_compute_texel_fetch_bounds(p, 1));
            expected_compute_flags = OPENGPU_COMPUTE_TEXEL_FETCH_BOUNDS;
            p->launch_grid(p, &direct);
            assert(buffer_submissions == before + 3);
            texel_fetch_bounds_reply = 0;
            const unsigned queries = texel_fetch_bounds_queries;
            reject_launch(p, &indirect);
            assert(texel_fetch_bounds_queries == queries + 1);
            texel_fetch_bounds_reply = 1;
            compute_bounds_reply = 1;
            assert(!opengpu_pipe_set_compute_buffer_bounds(p, 1));
            expected_compute_flags |= OPENGPU_COMPUTE_BUFFER_BOUNDS;
            p->launch_grid(p, &indirect);
            assert(buffer_submissions == before + 4 && indirect_submissions == indirect_before + 2);
            assert(!opengpu_pipe_set_compute_buffer_bounds(p, 0));
            assert(!opengpu_pipe_set_compute_texel_fetch_bounds(p, 0));
            expected_compute_flags = 0;
            p->launch_grid(p, &direct);
            assert(buffer_submissions == before + 5);
            compute_bounds_reply = texel_fetch_bounds_reply = 0;
        }
        p->set_shader_images(p, PIPE_SHADER_COMPUTE, 0, 0, 1, NULL);
        p->delete_compute_state(p, shader);
        cs_frontend_destroy(front);
    }
    checked_texture_observer = NULL;
    p->destroy(p);
    for (unsigned i = 0; i < 3; i++) pipe_resource_reference(&textures[units[i]], NULL);
    pipe_resource_reference(&storage[0], NULL);
    pipe_resource_reference(&storage[1], NULL);
    pipe_resource_reference(&ubos[9], NULL);
    pipe_resource_reference(&image, NULL);
    pipe_resource_reference(&counts, NULL);
    pipe_resource_reference(&counter, NULL);
    s->destroy(s);
    no_leaks();
    puts("Checked compute arrays coexist with original Linux image, uniform, counter and indirect resources PASS (CPU)");
}
#endif
