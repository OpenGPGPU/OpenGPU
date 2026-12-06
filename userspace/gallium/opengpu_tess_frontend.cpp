/* Compiler-only linked ESSL320 VS/TCS/TES/(GS)/FS and VS/GS/FS frontend.
 * Device capability reporting is deliberately separate from this fixture. */
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "main/mtypes.h"
#include "program/prog_parameter.h"
#include "state_tracker/st_context.h"
#include "state_tracker/st_atom.h"
#include "compiler/glsl/standalone.h"
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
#include "compiler/glsl/program.h"
#include "compiler/glsl/standalone_scaffolding.h"
#include "state_tracker/st_program.h"
#endif
#include "compiler/glsl/glsl_to_nir.h"
#include "compiler/glsl/gl_nir.h"
#include "compiler/glsl/gl_nir_linker.h"
#include "compiler/glsl/ir_uniform.h"
#include "compiler/nir/nir.h"
#include "util/ralloc.h"
extern "C" {
}
#include "pipe/p_screen.h"
#include "tgsi/tgsi_dump.h"
#include "tgsi/tgsi_parse.h"
#include "tgsi/tgsi_from_mesa.h"
#include "tgsi/tgsi_ureg.h"
#include "opengpu_tess_frontend.h"
#include "opengpu_native_tess_uniform_emit.h"
#include "opengpu_native_joint_internal.h"
#include "opengpu_native_fragment_reflection_v2.h"
#include "opengpu_native_fragment_reflection_v3.h"
#include "opengpu_native_five_internal.h"
#include "opengpu_native_linked_nir.h"
#include "opengpu_native_nir_to_tgsi.h"

static const gl_shader_stage stages[] = {MESA_SHADER_VERTEX, MESA_SHADER_TESS_CTRL,
    MESA_SHADER_TESS_EVAL, MESA_SHADER_GEOMETRY, MESA_SHADER_FRAGMENT};
static const unsigned gpu_stages[] = {0,4,5,3,1};
static const char *names[] = {"vertex", "control", "evaluation", "geometry", "fragment"};
static int stage_index(unsigned gpu) {
    switch(gpu) { case 0:return 0; case 4:return 1; case 5:return 2; case 3:return 3; case 1:return 4; default:return -1; }
}
static int param(pipe_screen *, pipe_cap) { return 0; }
static int shader_param(pipe_screen *, pipe_shader_type, pipe_shader_cap cap)
{
    switch (cap) {
    case PIPE_SHADER_CAP_INTEGERS: return 1;
    case PIPE_SHADER_CAP_MAX_TEMPS: return 5;
    case PIPE_SHADER_CAP_MAX_CONST_BUFFERS: return 13;
    case PIPE_SHADER_CAP_MAX_CONST_BUFFER0_SIZE: return 4096;
    default: return 0;
    }
}

void opengpu_tess_frontend_limits(gl_context *ctx)
{
    ctx->Const.MaxUniformBufferBindings = 72;
    ctx->Const.MaxCombinedUniformBlocks = 60;
    ctx->Const.MaxUniformBlockSize = 16384;
    ctx->Const.MaxCombinedTextureImageUnits = OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS;
    ctx->Const.NativeIntegers = true;
    ctx->Const.MaxGeometryOutputVertices = 256;
    ctx->Const.MaxGeometryTotalOutputComponents = 1024;
    ctx->Const.MaxGeometryShaderInvocations = 32;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    ctx->Const.MaxTransformFeedbackBuffers = 4;
    ctx->Const.MaxTransformFeedbackSeparateComponents = 4;
    ctx->Const.MaxTransformFeedbackInterleavedComponents = 64;
#endif
    ctx->Const.MaxTessGenLevel = 64; ctx->Const.MaxPatchVertices = 32;
    ctx->Const.MaxTessPatchComponents = OPENGPU_TESS_PATCH_COMPONENTS;
    ctx->Const.MaxTessControlTotalOutputComponents = 2048;
    /* The checked patch backend consumes levels as compact patch inputs.
     * Mesa's NIR path cannot lower array-valued tessellation sysvals. This is
     * compiler configuration, independent of public screen capabilities. */
    ctx->Const.GLSLTessLevelsAsInputs = true;
    pipe_screen screen = {};
    screen.get_param = param; screen.get_shader_param = shader_param;
    for (auto stage : stages) {
        auto &c = ctx->Const.Program[stage];
        c.MaxUniformBlocks = 12;
        c.MaxTextureImageUnits = OPENGPU_LINKED_TEXTURE_IMAGE_UNITS_PER_STAGE;
        c.MaxInputComponents = 64; c.MaxOutputComponents = 64;
        c.MaxUniformComponents = 1024;
        c.MaxCombinedUniformComponents = 12u * 16384u / 4u + 1024u;
        ctx->Const.ShaderCompilerOptions[stage].NirOptions =
            static_cast<const nir_shader_compiler_options *>(nir_to_tgsi_get_compiler_options(
                &screen, PIPE_SHADER_IR_NIR, (pipe_shader_type)stage));
    }
}

struct graphics_program {
    gl_context ctx;
    standalone_options options;
    gl_shader_program *program;
    const tgsi_token *tokens[5];
    nir_shader *nir_sources[5];
    unsigned color_types[4];
    opengpu_native_tess_input_map evaluation_inputs,control_outputs,geometry_inputs,geometry_outputs;
    bool joint;opengpu_native_joint_input captured;
    bool five;opengpu_native_five_input captured_five;
    bool checked_texture;
};
static int type_size(const glsl_type *type, bool) { return glsl_count_vec4_slots(type, false, false); }

struct fixture_feedback_link {
    const char *const *varyings;
    unsigned count;
    bool interleaved;
    pipe_stream_output_info *output;
};

static void *compile(const char *const files[5], const char *prefix,unsigned family, bool keep_nir = false,
                     const fixture_feedback_link *feedback = nullptr, bool checked_texture = false)
{
    if (!files || !files[0] || !files[4]) return nullptr;
    bool joint=family==1,five=family==2;
    if(family>2||(five&&!files[3]))return nullptr;
    const bool tessellation = family==0 && files[1] && files[2];
    const bool geometry = family==0 && !files[1] && !files[2] && files[3];
    if ((family==0 && !tessellation && !geometry) ||
        (joint && (!files[1] || !files[2] || files[3]))) return nullptr;
    auto *f = new graphics_program{};
    f->checked_texture = checked_texture;
    f->options.glsl_version = 300;
    f->options.do_link = 1; f->options.just_log = 1;
    char *filenames[5]; unsigned count=0;
    for(unsigned i=0;i<5;i++)if(files[i])filenames[count++]=const_cast<char *>(files[i]);
    f->program = standalone_compile_shader(&f->options, count, filenames, &f->ctx);
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
    if (feedback && f->program && f->program->data->LinkStatus == LINKING_SUCCESS) {
        auto &state = f->program->TransformFeedback;
        state.BufferMode = feedback->interleaved ? GL_INTERLEAVED_ATTRIBS : GL_SEPARATE_ATTRIBS;
        state.NumVarying = feedback->count;
        state.VaryingNames = ralloc_array(f->program, char *, feedback->count);
        for (unsigned i = 0; i < feedback->count; i++)
            state.VaryingNames[i] = ralloc_strdup(f->program, feedback->varyings[i]);
        _mesa_clear_shader_program_data(&f->ctx, f->program);
        link_shaders(&f->ctx, f->program);
    }
#endif
    if (!f->program || f->program->data->LinkStatus != LINKING_SUCCESS) {
        if(f->program && f->program->data)fprintf(stderr,"ESSL tess link: %s\n",f->program->data->InfoLog);
        fflush(stdout);
        opengpu_tess_frontend_destroy(f); return nullptr;
    }
    auto *program = f->program;
    if (geometry) {
        if (!program->IsES || program->data->Version != 320) {
            opengpu_tess_frontend_destroy(f);
            return nullptr;
        }
        for (unsigned i = 0; i < 5; ++i) {
            if (bool(program->_LinkedShaders[stages[i]]) != bool(files[i])) {
                opengpu_tess_frontend_destroy(f);
                return nullptr;
            }
        }
    }
    if(joint){
        if(!native_fragment_reflect_v2(program,&f->captured.fragment)){opengpu_tess_frontend_destroy(f);return nullptr;}
        f->joint=true;
    }else if(five){
        if(!native_fragment_reflect_v3(program,&f->captured_five.fragment)){opengpu_tess_frontend_destroy(f);return nullptr;}
        f->five=true;
    }else assert(program->IsES && program->data->Version == 320);
    exec_list_make_empty(&program->EmptyUniformLocations);
    pipe_screen screen = {};
    screen.get_param = param; screen.get_shader_param = shader_param;
    for (auto stage : stages) {
        auto *shader = program->_LinkedShaders[stage]; if(!shader)continue; assert(shader->Program);
        shader->Program->Parameters = _mesa_new_parameter_list();
        const auto *options = f->ctx.Const.ShaderCompilerOptions[stage].NirOptions;
        nir_shader *nir = glsl_to_nir(&f->ctx.Const, program, stage, options); assert(nir);
        shader->Program->nir = nir;
        NIR_PASS_V(nir, nir_lower_variable_initializers, nir_var_function_temp);
        NIR_PASS_V(nir, nir_lower_returns);
        NIR_PASS_V(nir, nir_split_var_copies);
        NIR_PASS_V(nir, nir_lower_var_copies);
        NIR_PASS_V(nir, nir_lower_vars_to_ssa);
        gl_nir_opts(nir);
    }
    if (!gl_nir_link_glsl(&f->ctx.Const, &f->ctx.Extensions, f->ctx.API, program)) {
        opengpu_tess_frontend_destroy(f); return nullptr;
    }
    for (unsigned i = 0; i < 5; i++) {
        auto stage = stages[i]; auto *shader = program->_LinkedShaders[stage]; if(!shader)continue;
        auto *params = shader->Program->Parameters; auto *nir = shader->Program->nir;
        if (checked_texture) {
            if (shader->Program->SamplersUsed && !five && stage != MESA_SHADER_TESS_CTRL &&
                stage != MESA_SHADER_TESS_EVAL && stage != MESA_SHADER_GEOMETRY) {
                opengpu_tess_frontend_destroy(f);
                return nullptr;
            }
            NIR_PASS_V(nir, gl_nir_lower_samplers, program);
            if (five && opengpu_tess_frontend_texture_stage_link(f, gpu_stages[i],
                    &f->captured_five.textures[i])) {
                opengpu_tess_frontend_destroy(f);
                return nullptr;
            }
        }
        nir_foreach_uniform_variable(var, nir) {
            if (checked_texture && glsl_type_is_sampler(glsl_without_array(var->type)))
                continue;
            int location = -1;
            for (unsigned p = 0; p < params->NumParameters; p++)
                if (var->data.location >= 0 && params->Parameters[p].MainUniformStorageIndex == (unsigned)var->data.location) {
                    location = p; break;
                }
            assert(location >= 0 && !var->state_slots); var->data.driver_location = location;
        }
        /* Mesa NIR requires compact scalar arrays (tessellation levels) to
         * have constant offsets before lower_io. Mode0 lowers compact arrays
         * only; per-vertex invocation indexing remains real TGSI dimensions. */
        NIR_PASS_V(nir, nir_lower_indirect_derefs, (nir_variable_mode)0, UINT32_MAX);
        NIR_PASS_V(nir, gl_nir_lower_buffers, program);
        NIR_PASS_V(nir, nir_lower_system_values);
        NIR_PASS_V(nir, nir_lower_io, nir_var_uniform, type_size, (nir_lower_io_options)0);
        nir->num_uniforms = (params->NumParameterValues + 3) / 4;
        if (nir->options->lower_uniforms_to_ubo)
            NIR_PASS_V(nir, nir_lower_uniforms_to_ubo, false, false);
        if (!opengpu_native_linked_tcs_box(nir)) {
            opengpu_tess_frontend_destroy(f);
            return nullptr;
        }
        if (stage != MESA_SHADER_VERTEX || geometry || joint || five)
            nir_assign_io_var_locations(nir, nir_var_shader_in, &nir->num_inputs, stage);
        nir_assign_io_var_locations(nir, nir_var_shader_out, &nir->num_outputs, stage);
        if(stage!=MESA_SHADER_FRAGMENT) {
            unsigned next=i+1; while(next<5 && !program->_LinkedShaders[stages[next]])next++;
            nir->info.next_stage=stages[next];
        }
        if(stage==MESA_SHADER_TESS_EVAL||stage==MESA_SHADER_TESS_CTRL){
            auto &map=stage==MESA_SHADER_TESS_EVAL?f->evaluation_inputs:f->control_outputs;
            auto mode=stage==MESA_SHADER_TESS_EVAL?nir_var_shader_in:nir_var_shader_out;
            map.version=1;
            nir_foreach_variable_with_modes(var,nir,mode){
                /* PrimitiveID is a language system value, never an owned patch
                 * component or a CPU-selected patch word. */
                if(var->data.location==VARYING_SLOT_PRIMITIVE_ID)continue;
                if(map.count==64 || var->data.location_frac){map.version=0;break;}
                auto *type=var->type;bool per_vertex=nir_is_arrayed_io(var,stage);
                if(per_vertex)type=glsl_get_array_element(type);
                auto &span=map.spans[map.count++];
                span.first=var->data.driver_location;span.slots=glsl_count_attribute_slots(type,false);
                span.per_vertex=per_vertex;span.compact=var->data.compact;
                unsigned location=var->data.location;
                if(location>=VARYING_SLOT_VAR0 && location<VARYING_SLOT_PATCH0){
                    span.semantic=TGSI_SEMANTIC_GENERIC;span.index=location-VARYING_SLOT_VAR0;
                }else tgsi_get_gl_varying_semantic((gl_varying_slot)location,true,&span.semantic,&span.index);
                unsigned components=span.compact?glsl_get_length(type):glsl_get_vector_elements(glsl_without_array_or_matrix(type));
                if(!components||components>4){map.version=0;break;}
                span.mask=(1u<<components)-1;
            }
        }
        if(stage==MESA_SHADER_GEOMETRY){
            for(unsigned output=0;output<2;output++){
                auto &map=output?f->geometry_outputs:f->geometry_inputs;map.version=1;
                nir_foreach_variable_with_modes(var,nir,output?nir_var_shader_out:nir_var_shader_in){
                    if(map.count==64||var->data.location_frac){map.version=0;break;}
                    auto *type=var->type;bool pv=nir_is_arrayed_io(var,stage);if(pv)type=glsl_get_array_element(type);
                    auto &span=map.spans[map.count++];span.first=var->data.driver_location;
                    span.slots=glsl_count_attribute_slots(type,false);span.per_vertex=pv;span.compact=var->data.compact;
                    unsigned location=var->data.location;
                    if(location>=VARYING_SLOT_VAR0&&location<VARYING_SLOT_PATCH0){span.semantic=TGSI_SEMANTIC_GENERIC;span.index=location-VARYING_SLOT_VAR0;}
                    else tgsi_get_gl_varying_semantic((gl_varying_slot)location,true,&span.semantic,&span.index);
                    unsigned n=glsl_get_vector_elements(glsl_without_array_or_matrix(type));
                    if(!n||n>4){map.version=0;break;}span.mask=(1u<<n)-1;
                }
            }
        }
        if(joint||five){
            struct capture_mode {unsigned slot;nir_variable_mode mode;};
            capture_mode modes[2];unsigned nm=0;
            if(stage==MESA_SHADER_VERTEX)modes[nm++]={0,nir_var_shader_out};
            if(stage==MESA_SHADER_TESS_CTRL){modes[nm++]={1,nir_var_shader_in};modes[nm++]={2,nir_var_shader_out};}
            if(stage==MESA_SHADER_TESS_EVAL){modes[nm++]={3,nir_var_shader_in};modes[nm++]={4,nir_var_shader_out};}
            if(stage==MESA_SHADER_GEOMETRY&&five){modes[nm++]={5,nir_var_shader_in};modes[nm++]={6,nir_var_shader_out};}
            if(stage==MESA_SHADER_FRAGMENT)modes[nm++]={five?7u:5u,nir_var_shader_in};
            for(unsigned q=0;q<nm;q++){
                auto &map=five?f->captured_five.maps[modes[q].slot]:f->captured.maps[modes[q].slot];
                opengpu_native_linked_nir_map(nir, modes[q].mode==nir_var_shader_out, &map);
            }
        }
        nir_validate_shader(nir, "actual linked graphics uniform frontend");
        nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir)); shader->Program->info = nir->info;
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
        if (feedback && stage == MESA_SHADER_GEOMETRY) {
            st_translate_stream_output_info(shader->Program);
            *feedback->output = shader->Program->state.stream_output;
        }
#endif
        if (stage == MESA_SHADER_FRAGMENT) nir_foreach_shader_out_variable(var, nir) {
            if ((joint || five || geometry) && (var->data.location < FRAG_RESULT_DATA0 ||
                                                var->data.location >= FRAG_RESULT_DATA0 + 4)) continue;
            const unsigned target = (five || geometry) ? var->data.location - FRAG_RESULT_DATA0
                                                       : var->data.driver_location;
            assert(target < 4 && glsl_get_components(var->type) <= 4);
            auto type = glsl_get_base_type(var->type);
            assert(type == GLSL_TYPE_FLOAT || type == GLSL_TYPE_UINT || type == GLSL_TYPE_INT);
            f->color_types[target] = type == GLSL_TYPE_UINT ? 1 : type == GLSL_TYPE_INT ? 2 : 0;
            if(joint)f->captured.fragment.color_types[var->data.driver_location]=f->color_types[var->data.driver_location];
            if(five)f->captured_five.fragment.color_types[target]=f->color_types[target];
        }
        if (keep_nir)
            f->nir_sources[i] = nir_shader_clone(nullptr, nir);
        if (checked_texture)
            opengpu_native_linked_lower_projection(nir);
        opengpu_native_linked_geometry_exports(nir);
        f->tokens[i] = opengpu_native_nir_to_tgsi(nir, &screen);
        shader->Program->nir = nullptr; assert(f->tokens[i]);
        if(joint){unsigned j=i==4?3:i;f->captured.tokens[j]=f->tokens[i];f->captured.words[j]=tgsi_num_tokens(f->tokens[i]);}
        if(five){f->captured_five.tokens[i]=f->tokens[i];f->captured_five.words[i]=tgsi_num_tokens(f->tokens[i]);}
        if (prefix) {
            char filename[4096]; int n = snprintf(filename, sizeof(filename), "%s.%s.tgsi.txt", prefix, names[i]);
            assert(n > 0 && (size_t)n < sizeof(filename));
            FILE *out = fopen(filename, "wx"); assert(out); tgsi_dump_to_file(f->tokens[i], 0, out); assert(!fclose(out));
        }
        printf("ACTUAL_LINKED_TESSELLATION_UNIFORMS stage=%u blocks=%u defaultComponents=%u tokens=%u\n",
            gpu_stages[i], shader->Program->sh.NumUniformBlocks, params->NumParameterValues, tgsi_num_tokens(f->tokens[i]));
    }
    return f;
}
static gl_program *linked(void *p,unsigned gpu)
{
    int i=stage_index(gpu); if(!p||i<0)return nullptr;
    auto *sh=static_cast<graphics_program *>(p)->program->_LinkedShaders[stages[i]];
    return sh?sh->Program:nullptr;
}
extern "C" const void *opengpu_tess_frontend_tokens(void *p,unsigned gpu)
{ int i=stage_index(gpu); return linked(p,gpu)?static_cast<graphics_program *>(p)->tokens[i]:nullptr; }
extern "C" unsigned opengpu_tess_frontend_blocks(void *p,unsigned gpu)
{ auto *sh=linked(p,gpu);return sh?sh->sh.NumUniformBlocks:0; }
extern "C" unsigned opengpu_tess_frontend_binding(void *p,unsigned gpu,unsigned block)
{ auto *sh=linked(p,gpu);return sh&&block<sh->sh.NumUniformBlocks?sh->sh.UniformBlocks[block]->Binding:~0u; }
extern "C" unsigned opengpu_tess_frontend_components(void *p,unsigned gpu)
{ auto *sh=linked(p,gpu);return sh?sh->Parameters->NumParameterValues:0; }
extern "C" int opengpu_tess_frontend_input_map(void *p,opengpu_native_tess_input_map *out)
{if(!p||!out||static_cast<graphics_program *>(p)->evaluation_inputs.version!=1)return -1;*out=static_cast<graphics_program *>(p)->evaluation_inputs;return 0;}
extern "C" int opengpu_tess_frontend_control_output_map(void *p,opengpu_native_tess_input_map *out)
{if(!p||!out||static_cast<graphics_program *>(p)->control_outputs.version!=1)return -1;*out=static_cast<graphics_program *>(p)->control_outputs;return 0;}
extern "C" int opengpu_tess_frontend_geometry_maps(void *p,opengpu_native_tess_input_map *input,opengpu_native_tess_input_map *output)
{
    auto *f=static_cast<graphics_program *>(p);
    if(!f||!input||!output||!linked(p,3)||f->geometry_inputs.version!=1||f->geometry_outputs.version!=1)return -1;
    *input=f->geometry_inputs;*output=f->geometry_outputs;return 0;
}
extern "C" int opengpu_tess_frontend_ubos(void *p,pipe_context *pipe,
    pipe_resource *const resources[72],const unsigned offsets[72],const unsigned sizes[72])
{
    if(!p||!pipe||!pipe->set_constant_buffer||!resources||!offsets||!sizes)return -1;
    auto *f=static_cast<graphics_program *>(p); gl_buffer_object objects[72]={};
    struct st_context st={};st.ctx=&f->ctx;st.pipe=pipe;f->ctx._Shader=&f->ctx.Shader;
    for(unsigned i=0;i<72;i++) {
        objects[i].buffer=resources[i]; auto &b=f->ctx.UniformBufferBindings[i];
        b.BufferObject=&objects[i];b.Offset=offsets[i];b.Size=sizes[i];b.AutomaticSize=false;
    }
    for(auto stage:stages)if(f->program->_LinkedShaders[stage])
        f->ctx._Shader->CurrentProgram[stage]=f->program->_LinkedShaders[stage]->Program;
    st_bind_vs_ubos(&st);
    if (f->program->_LinkedShaders[MESA_SHADER_TESS_CTRL]) st_bind_tcs_ubos(&st);
    if (f->program->_LinkedShaders[MESA_SHADER_TESS_EVAL]) st_bind_tes_ubos(&st);
    if(f->program->_LinkedShaders[MESA_SHADER_GEOMETRY])st_bind_gs_ubos(&st);
    st_bind_fs_ubos(&st);
    for(unsigned i=0;i<72;i++)f->ctx.UniformBufferBindings[i].BufferObject=nullptr;
    return 0;
}
extern "C" int opengpu_tess_frontend_defaults(void *p,pipe_context *pipe,unsigned gpu,
    const unsigned *values,unsigned components)
{
    auto *sh=linked(p,gpu);
    if(!sh||!pipe||!pipe->set_constant_buffer||!values||components!=sh->Parameters->NumParameterValues||components>1024)return -1;
    memcpy(sh->Parameters->ParameterValues,values,components*4);
    pipe_constant_buffer cb={};cb.user_buffer=sh->Parameters->ParameterValues;cb.buffer_size=components*4;
    pipe->set_constant_buffer(pipe,(pipe_shader_type)stages[stage_index(gpu)],0,false,&cb);
    memset(sh->Parameters->ParameterValues,0xee,components*4);
    return 0;
}
extern "C" void opengpu_tess_frontend_destroy(void *p)
{
    auto *f=static_cast<graphics_program *>(p);if(!f)return;
    for(auto *t:f->tokens)if(t)ureg_free_tokens(t);
    for(auto *nir:f->nir_sources)ralloc_free(nir);
    if (f->program) {
        for (auto stage : stages) {
            auto *shader = f->program->_LinkedShaders[stage];
            if (shader && shader->Program) {
                ralloc_free(shader->Program->nir);
                shader->Program->nir = nullptr;
                if (shader->Program->Parameters) {
                    _mesa_free_parameter_list(shader->Program->Parameters);
                    shader->Program->Parameters = nullptr;
                }
            }
        }
        standalone_compiler_cleanup(f->program);
    }
    delete f;
}

extern "C" void *opengpu_tess_frontend_compile(const char *const files[5],const char *prefix){return compile(files,prefix,0);}
extern "C" void *opengpu_tess_frontend_texture_compile(const char *const files[5], const char *prefix)
{
    if (!files || !files[1] || !files[2])
        return nullptr;
    return compile(files, prefix, files[3] ? 2 : 1, false, nullptr, true);
}

extern "C" int opengpu_tess_frontend_texture_stage_link(void *p, unsigned stage, opengpu_native_tess_texture_link *out)
{
    auto *program = static_cast<graphics_program *>(p);
    if (!program || !program->checked_texture || !out)
        return -1;
    auto *original = linked(p, stage);
    if (!original)
        return -1;
    opengpu_native_tess_texture_link result = {};
    result.samplers = original->SamplersUsed;
    for (unsigned slot = 0; slot < OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE; ++slot)
        if (result.samplers & (UINT32_C(1) << slot))
            result.units[slot] = original->SamplerUnits[slot];
    const auto *linked_data = program->program->data;
    auto mesa_stage = stages[stage_index(stage)];
    for (unsigned i = 0; i < linked_data->NumUniformStorage; ++i) {
        const auto &uniform = linked_data->UniformStorage[i];
        const auto &opaque = uniform.opaque[mesa_stage];
        if (!opaque.active || !uniform.array_elements || !glsl_type_is_sampler(uniform.type))
            continue;
        const unsigned first = opaque.index, count = uniform.array_elements;
        const unsigned capacity = OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE;
        if (first >= capacity || count > capacity - first)
            return -1;
        for (unsigned element = 0; element < count; ++element)
            if (result.samplers & (UINT32_C(1) << (first + element)))
                result.array_remaining[first + element] = count - element;
    }
    *out = result;
    return 0;
}

extern "C" int opengpu_tess_frontend_texture_programs(void *p, unsigned vertices,
    opengpu_native_tess_program *control, opengpu_native_tess_program *evaluation,
    opengpu_native_tess_texture_link *control_link, opengpu_native_tess_texture_link *evaluation_link)
{
    auto *program = static_cast<graphics_program *>(p);
    if (!program || !program->checked_texture || !control || !evaluation || !control_link || !evaluation_link)
        return -1;
    const auto *maps = program->five ? program->captured_five.maps : program->captured.maps;
    opengpu_native_tess_packing packing[3];
    if (opengpu_native_tess_pack(&maps[1], &packing[0]) ||
        opengpu_native_tess_pack(&maps[2], &packing[1]) ||
        opengpu_native_tess_pack(&maps[4], &packing[2]))
        return -1;

    const unsigned next = program->five ? PIPE_SHADER_GEOMETRY : PIPE_SHADER_FRAGMENT;
    opengpu_native_tess_layout layouts[2];
    opengpu_native_tess_texture_link links[2] = {};
    opengpu_native_tess_program emitted[2];
    for (unsigned i = 0; i < 2; ++i) {
        const auto *tokens = program->tokens[i + 1];
        if (!tokens || opengpu_tess_frontend_texture_stage_link(p, 4 + i, &links[i]) ||
            opengpu_native_tess_texture_reflect(tokens, tgsi_num_tokens(tokens), 4 + i, 128, vertices,
                &packing[i], &packing[i + 1], next, &layouts[i]))
            return -1;
    }
    layouts[1].output_vertices = layouts[0].output_vertices;
    layouts[1].owned_patch_reads = 1;
    layouts[1].tes_patch_layout = {vertices, packing[0].vertex_components,
        layouts[0].output_vertices, packing[1].vertex_components, packing[1].patch_components};
    for (unsigned i = 0; i < 2; ++i) {
        const auto *tokens = program->tokens[i + 1];
        if (opengpu_native_tess_texture_emit(tokens, tgsi_num_tokens(tokens), &layouts[i], &maps[2 + i],
                &packing[i], &packing[i + 1], next, &links[i], &emitted[i]))
            return -1;
    }
    *control = emitted[0];
    *evaluation = emitted[1];
    *control_link = links[0];
    *evaluation_link = links[1];
    return 0;
}

extern "C" opengpu_native_joint_link *opengpu_native_joint_link_create(const char *const files[4]){
    if(!files)return nullptr;
    const char *all[5]={files[0],files[1],files[2],nullptr,files[3]};
    return static_cast<opengpu_native_joint_link *>(compile(all,nullptr,1));
}
extern "C" void opengpu_native_joint_link_destroy(opengpu_native_joint_link *p){opengpu_tess_frontend_destroy(p);}
extern "C" unsigned opengpu_native_joint_blocks(const opengpu_native_joint_link *p,unsigned stage){return opengpu_tess_frontend_blocks(const_cast<opengpu_native_joint_link *>(p),stage);}
extern "C" unsigned opengpu_native_joint_binding(const opengpu_native_joint_link *p,unsigned stage,unsigned block){return opengpu_tess_frontend_binding(const_cast<opengpu_native_joint_link *>(p),stage,block);}
extern "C" unsigned opengpu_native_joint_defaults(const opengpu_native_joint_link *p,unsigned stage){return opengpu_tess_frontend_components(const_cast<opengpu_native_joint_link *>(p),stage);}
extern "C" int opengpu_native_joint_bind_ubos(opengpu_native_joint_link *p,pipe_context *pipe,pipe_resource *const r[72],const unsigned o[72],const unsigned n[72]){return opengpu_tess_frontend_ubos(p,pipe,r,o,n);}
extern "C" int opengpu_native_joint_bind_defaults(opengpu_native_joint_link *p,pipe_context *pipe,unsigned stage,const unsigned *v,unsigned n){return opengpu_tess_frontend_defaults(p,pipe,stage,v,n);}
extern "C" int opengpu_native_joint_link_capture(const opengpu_native_joint_link *p,opengpu_native_joint_input *out){
    auto *f=reinterpret_cast<const graphics_program *>(p);if(!f||!f->joint||!out)return -1;*out=f->captured;return 0;
}

extern "C" opengpu_native_five_link *opengpu_native_five_link_create(const char *const files[5]){return static_cast<opengpu_native_five_link *>(compile(files,nullptr,2));}
extern "C" opengpu_native_five_link *opengpu_native_five_link_create_nir(const char *const files[5])
{
    return static_cast<opengpu_native_five_link *>(compile(files, nullptr, 2, true));
}
extern "C" opengpu_native_five_link *opengpu_native_five_link_create_nir_textures(const char *const files[5])
{
    return static_cast<opengpu_native_five_link *>(compile(files, nullptr, 2, true, nullptr, true));
}
#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
extern "C" opengpu_native_five_link *opengpu_native_five_link_create_nir_feedback(
    const char *const files[5], const char *const varyings[], unsigned count,
    bool interleaved, pipe_stream_output_info *output)
{
    if (!varyings || !count || !output)
        return nullptr;
    const fixture_feedback_link feedback = {varyings, count, interleaved, output};
    return static_cast<opengpu_native_five_link *>(compile(files, nullptr, 2, true, &feedback));
}
#endif
extern "C" void *opengpu_native_five_link_take_nir(opengpu_native_five_link *p, unsigned stage)
{
    auto *f = reinterpret_cast<graphics_program *>(p);
    if (!f || !f->five || stage >= 5)
        return nullptr;
    auto *nir = f->nir_sources[stage];
    f->nir_sources[stage] = nullptr;
    return nir;
}
extern "C" void opengpu_native_five_link_destroy(opengpu_native_five_link *p){opengpu_tess_frontend_destroy(p);}
extern "C" unsigned opengpu_native_five_blocks(const opengpu_native_five_link *p,unsigned stage){return opengpu_tess_frontend_blocks(const_cast<opengpu_native_five_link *>(p),stage);}
extern "C" unsigned opengpu_native_five_binding(const opengpu_native_five_link *p,unsigned stage,unsigned block){return opengpu_tess_frontend_binding(const_cast<opengpu_native_five_link *>(p),stage,block);}
extern "C" unsigned opengpu_native_five_defaults(const opengpu_native_five_link *p,unsigned stage){return opengpu_tess_frontend_components(const_cast<opengpu_native_five_link *>(p),stage);}
extern "C" int opengpu_native_five_bind_ubos(opengpu_native_five_link *p,pipe_context *pipe,pipe_resource *const r[72],const unsigned o[72],const unsigned n[72]){return opengpu_tess_frontend_ubos(p,pipe,r,o,n);}
extern "C" int opengpu_native_five_bind_defaults(opengpu_native_five_link *p,pipe_context *pipe,unsigned stage,const unsigned *v,unsigned n){return opengpu_tess_frontend_defaults(p,pipe,stage,v,n);}
extern "C" int opengpu_native_five_link_capture(const opengpu_native_five_link *p,opengpu_native_five_input *out){auto *f=reinterpret_cast<const graphics_program *>(p);if(!f||!f->five||!out)return -1;*out=f->captured_five;return 0;}
