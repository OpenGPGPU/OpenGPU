/* Compiler-only limits for actual linked ESSL vertex/fragment shaders.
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
#include "compiler/glsl/glsl_to_nir.h"
#include "compiler/glsl/gl_nir.h"
#include "compiler/glsl/gl_nir_linker.h"
#include "compiler/nir/nir.h"
#include "pipe/p_screen.h"
#include "tgsi/tgsi_dump.h"
#include "tgsi/tgsi_parse.h"
#include "tgsi/tgsi_ureg.h"
#include "graphics_uniform_frontend.h"
#include "native_fragment_reflection_v2.h"
#include "opengpu_native_nir_to_tgsi.h"

static const gl_shader_stage stages[] = {MESA_SHADER_VERTEX, MESA_SHADER_FRAGMENT};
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

static thread_local bool fragment_buffers;

/* Shared by the ordinary and five-stage standalone Mesa fixtures. Only
 * graphics_uniform_compile_buffers requests the private fragment limits. */
void opengpu_fragment_buffer_compiler_limits(gl_context *ctx)
{
    if (fragment_buffers) {
        auto &fs = ctx->Const.Program[MESA_SHADER_FRAGMENT];
        ctx->Const.MaxShaderStorageBufferBindings = 4;
        ctx->Const.MaxShaderStorageBlockSize = 128u * 1024u * 1024u;
        ctx->Const.MaxCombinedShaderStorageBlocks = fs.MaxShaderStorageBlocks = 4;
        ctx->Extensions.ARB_shader_atomic_counters = true;
        ctx->Const.MaxAtomicBufferBindings = 1;
        ctx->Const.MaxAtomicBufferSize = 32;
        ctx->Const.MaxCombinedAtomicBuffers = fs.MaxAtomicBuffers = 1;
        ctx->Const.MaxCombinedAtomicCounters = fs.MaxAtomicCounters = 8;
    }
}

void opengpu_frontend_compiler_limits(gl_context *ctx)
{
    opengpu_fragment_buffer_compiler_limits(ctx);
    ctx->Const.MaxUniformBufferBindings = 36;
    ctx->Const.MaxCombinedUniformBlocks = 24;
    ctx->Const.MaxUniformBlockSize = 16384;
    ctx->Const.NativeIntegers = true;
    ctx->Extensions.OES_sample_variables = true;
    // Mesa 22.3.6 uses this extension-table flag for the GLES noperspective qualifier.
    ctx->Extensions.EXT_gpu_shader4 = true;
    ctx->Const.MaxDrawBuffers=4;ctx->Const.MaxVarying=16;
    ctx->Const.Program[MESA_SHADER_FRAGMENT].MaxInputComponents=64;
    pipe_screen screen = {};
    screen.get_param = param; screen.get_shader_param = shader_param;
    for (auto stage : stages) {
        auto &c = ctx->Const.Program[stage];
        c.MaxUniformBlocks = 12;
        c.MaxUniformComponents = 1024;
        c.MaxCombinedUniformComponents = 12u * 16384u / 4u + 1024u;
        ctx->Const.ShaderCompilerOptions[stage].NirOptions =
            static_cast<const nir_shader_compiler_options *>(nir_to_tgsi_get_compiler_options(
                &screen, PIPE_SHADER_IR_NIR, stage == MESA_SHADER_VERTEX ? PIPE_SHADER_VERTEX : PIPE_SHADER_FRAGMENT));
    }
}

struct graphics_program {
    gl_context ctx;
    standalone_options options;
    gl_shader_program *program;
    const tgsi_token *tokens[2];
    nir_shader *nir_sources[2];
    unsigned color_types[4];
    opengpu_native_fragment_reflection_v2 reflection;
};
static int type_size(const glsl_type *type, bool) { return glsl_count_vec4_slots(type, false, false); }

static void *compile(const char *vertex,const char *fragment,const char *prefix,bool v2,bool keep_nir = false)
{
    auto *f = new graphics_program{};
    f->options.glsl_version = 300;
    f->options.do_link = 1; f->options.just_log = 1;
    char *filenames[] = {const_cast<char *>(vertex), const_cast<char *>(fragment)};
    f->program = standalone_compile_shader(&f->options, 2, filenames, &f->ctx);
    if (!f->program || f->program->data->LinkStatus != LINKING_SUCCESS) {
        if (f->program && f->program->data->InfoLog)
            fprintf(stderr, "ESSL link: %s\n", f->program->data->InfoLog);
        graphics_uniform_destroy(f); return nullptr;
    }
    auto *program = f->program;
    const unsigned version = program->data->Version;
    const bool supported = v2 ? version == 320 : version == 300 || version == 310 || (keep_nir && version == 320);
    if(!program->IsES||!supported||
       (v2&&!native_fragment_reflect_v2(program,&f->reflection))){graphics_uniform_destroy(f);return nullptr;}
    exec_list_make_empty(&program->EmptyUniformLocations);
    pipe_screen screen = {};
    screen.get_param = param; screen.get_shader_param = shader_param;
    for (auto stage : stages) {
        auto *shader = program->_LinkedShaders[stage]; assert(shader && shader->Program);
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
        graphics_uniform_destroy(f); return nullptr;
    }
    for (unsigned i = 0; i < 2; i++) {
        auto stage = stages[i]; auto *shader = program->_LinkedShaders[stage];
        auto *params = shader->Program->Parameters; auto *nir = shader->Program->nir;
        if (shader->Program->SamplersUsed)
            NIR_PASS_V(nir, gl_nir_lower_samplers, program);
        nir_foreach_uniform_variable(var, nir) {
            if (glsl_type_is_sampler(glsl_without_array(var->type)) ||
                (fragment_buffers && var->type->contains_opaque()))
                continue;
            int location = -1;
            for (unsigned p = 0; p < params->NumParameters; p++)
                if (var->data.location >= 0 && params->Parameters[p].MainUniformStorageIndex == (unsigned)var->data.location) {
                    location = p; break;
                }
            assert(location >= 0 && !var->state_slots); var->data.driver_location = location;
        }
        NIR_PASS_V(nir, gl_nir_lower_buffers, program);
        NIR_PASS_V(nir, nir_lower_system_values);
        NIR_PASS_V(nir, nir_lower_io, nir_var_uniform, type_size, (nir_lower_io_options)0);
        nir->num_uniforms = (params->NumParameterValues + 3) / 4;
        if (nir->options->lower_uniforms_to_ubo)
            NIR_PASS_V(nir, nir_lower_uniforms_to_ubo, false, false);
        if (fragment_buffers && stage == MESA_SHADER_FRAGMENT)
            NIR_PASS_V(nir, gl_nir_lower_atomics, program, true);
        if (stage != MESA_SHADER_VERTEX)
            nir_assign_io_var_locations(nir, nir_var_shader_in, &nir->num_inputs, stage);
        nir_assign_io_var_locations(nir, nir_var_shader_out, &nir->num_outputs, stage);
        if (stage == MESA_SHADER_VERTEX) nir->info.next_stage = MESA_SHADER_FRAGMENT;
        nir_validate_shader(nir, "actual linked graphics uniform frontend");
        nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir)); shader->Program->info = nir->info;
        if (stage == MESA_SHADER_FRAGMENT) nir_foreach_shader_out_variable(var, nir) {
            const int location = var->data.location;
            const bool color = location >= FRAG_RESULT_DATA0 && location < FRAG_RESULT_DATA0 + 4;
            if (!color && (v2 || location != FRAG_RESULT_COLOR))
                continue;
            const unsigned target = color ? location - FRAG_RESULT_DATA0 : 0;
            assert(glsl_get_components(var->type) <= 4);
            auto type = glsl_get_base_type(var->type);
            assert(type == GLSL_TYPE_FLOAT || type == GLSL_TYPE_UINT || type == GLSL_TYPE_INT);
            f->color_types[target] = type == GLSL_TYPE_UINT ? 1 : type == GLSL_TYPE_INT ? 2 : 0;
            if (v2)
                f->reflection.color_types[target] = f->color_types[target];
        }
        if (keep_nir)
            f->nir_sources[i] = nir_shader_clone(nullptr, nir);
        f->tokens[i] = opengpu_native_nir_to_tgsi(nir, &screen);
        shader->Program->nir = nullptr; assert(f->tokens[i]);
        if (prefix) {
            char filename[4096]; int n = snprintf(filename, sizeof(filename), "%s.%s.tgsi.txt", prefix, i ? "fragment" : "vertex");
            assert(n > 0 && (size_t)n < sizeof(filename));
            FILE *out = fopen(filename, "wx"); assert(out); tgsi_dump_to_file(f->tokens[i], 0, out); assert(!fclose(out));
        }
        printf("ACTUAL_LINKED_GRAPHICS_UNIFORMS stage=%u blocks=%u defaultComponents=%u tokens=%u\n",
            i, shader->Program->sh.NumUniformBlocks, params->NumParameterValues, tgsi_num_tokens(f->tokens[i]));
    }
    return f;
}
extern "C" const void *graphics_uniform_tokens(void *p, unsigned stage)
{ assert(stage < 2); return static_cast<graphics_program *>(p)->tokens[stage]; }
extern "C" unsigned graphics_uniform_blocks(void *p, unsigned stage)
{ assert(stage < 2); return static_cast<graphics_program *>(p)->program->_LinkedShaders[stages[stage]]->Program->sh.NumUniformBlocks; }
extern "C" unsigned graphics_uniform_binding(void *p, unsigned stage, unsigned block)
{
    assert(block < graphics_uniform_blocks(p, stage));
    return static_cast<graphics_program *>(p)->program->_LinkedShaders[stages[stage]]->Program->sh.UniformBlocks[block]->Binding;
}
extern "C" unsigned graphics_uniform_components(void *p, unsigned stage)
{ assert(stage < 2); return static_cast<graphics_program *>(p)->program->_LinkedShaders[stages[stage]]->Program->Parameters->NumParameterValues; }
extern "C" unsigned graphics_uniform_color_type(void *p, unsigned color)
{ assert(color < 4); return static_cast<graphics_program *>(p)->color_types[color]; }
extern "C" int graphics_uniform_sampler_slot(void *p, unsigned stage, unsigned binding)
{
    assert(stage < ARRAY_SIZE(stages));
    const auto *program = static_cast<graphics_program *>(p)->program->_LinkedShaders[stages[stage]]->Program;
    for (unsigned slot = 0; slot < ARRAY_SIZE(program->SamplerUnits); ++slot)
        if ((program->SamplersUsed & (1u << slot)) && program->SamplerUnits[slot] == binding)
            return slot;
    return -1;
}
extern "C" void graphics_uniform_ubos(void *p, pipe_context *pipe,
    pipe_resource *const resources[36], const unsigned offsets[36], const unsigned sizes[36])
{
    auto *f = static_cast<graphics_program *>(p);
    gl_buffer_object objects[36] = {};
    struct st_context st = {}; st.ctx = &f->ctx; st.pipe = pipe;
    f->ctx._Shader = &f->ctx.Shader;
    for (unsigned i = 0; i < 36; i++) {
        objects[i].buffer = resources[i];
        auto &binding = f->ctx.UniformBufferBindings[i];
        binding.BufferObject = &objects[i]; binding.Offset = offsets[i];
        binding.Size = sizes[i]; binding.AutomaticSize = false;
    }
    for (auto stage : stages)
        f->ctx._Shader->CurrentProgram[stage] = f->program->_LinkedShaders[stage]->Program;
    /* These real state-tracker functions acquire and transfer each exact
     * source reference, using linked block order rather than global bindings. */
    st_bind_vs_ubos(&st); st_bind_fs_ubos(&st);
    for (unsigned i = 0; i < 36; i++) f->ctx.UniformBufferBindings[i].BufferObject = nullptr;
}
extern "C" void graphics_uniform_defaults(void *p, pipe_context *pipe, unsigned stage,
    const unsigned *values, unsigned components)
{
    assert(stage < 2 && components == graphics_uniform_components(p, stage));
    auto *f = static_cast<graphics_program *>(p);
    auto *params = f->program->_LinkedShaders[stages[stage]]->Program->Parameters;
    memcpy(params->ParameterValues, values, components * 4);
    pipe_constant_buffer cb = {}; cb.user_buffer = params->ParameterValues; cb.buffer_size = components * 4;
    pipe->set_constant_buffer(pipe, stage ? PIPE_SHADER_FRAGMENT : PIPE_SHADER_VERTEX, 0, false, &cb);
    memset(params->ParameterValues, 0xee, components * 4);
}
extern "C" void graphics_uniform_destroy(void *p)
{
    auto *f = static_cast<graphics_program *>(p);
    if (!f) return;
    for (auto *tokens : f->tokens) if (tokens) ureg_free_tokens(tokens);
    for (auto *nir : f->nir_sources) ralloc_free(nir);
    if (f->program) {
        for (auto stage : stages) {
            auto *shader = f->program->_LinkedShaders[stage];
            if (!shader || !shader->Program) continue;
            ralloc_free(shader->Program->nir);
            shader->Program->nir = nullptr;
            if (shader->Program->Parameters) {
                _mesa_free_parameter_list(shader->Program->Parameters);
                shader->Program->Parameters = nullptr;
            }
        }
        standalone_compiler_cleanup(f->program);
    }
    delete f;
}

extern "C" void *graphics_uniform_compile(const char *vs,const char *fs,const char *prefix)
{ return compile(vs,fs,prefix,false); }
extern "C" void *graphics_uniform_compile_buffers(const char *vs,const char *fs,const char *prefix)
{
    assert(!fragment_buffers);
    fragment_buffers = true;
    void *p = compile(vs,fs,prefix,false,true);
    fragment_buffers = false;
    return p;
}
extern "C" unsigned graphics_fragment_storage_binding(void *p, unsigned slot)
{
    auto *fs = static_cast<graphics_program *>(p)->program->_LinkedShaders[MESA_SHADER_FRAGMENT]->Program;
    assert(slot < fs->info.num_ssbos);
    return fs->sh.ShaderStorageBlocks[slot]->Binding;
}
extern "C" void *graphics_uniform_compile_linked_nir(const char *vs,const char *fs)
{ return compile(vs,fs,nullptr,false,true); }
extern "C" void *graphics_uniform_take_nir(void *p, unsigned stage)
{
    assert(p && stage < 2);
    auto *f = static_cast<graphics_program *>(p);
    auto *nir = f->nir_sources[stage];
    f->nir_sources[stage] = nullptr;
    return nir;
}
extern "C" void *graphics_uniform_compile_no_gs_v2(const char *vs,const char *fs,const char *prefix)
{ return compile(vs,fs,prefix,true); }
extern "C" unsigned graphics_uniform_token_words(void *p,unsigned stage)
{ return p&&stage<2?tgsi_num_tokens(static_cast<graphics_program *>(p)->tokens[stage]):0; }
extern "C" int graphics_uniform_reflection_v2(void *p,opengpu_native_fragment_reflection_v2 *out)
{
    auto *f=static_cast<graphics_program *>(p);if(!f||!out||f->reflection.version!=2)return -1;
    *out=f->reflection;return 0;
}
