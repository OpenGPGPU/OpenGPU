/* SPDX-License-Identifier: MIT */
#include "opengpu_native_five_internal.h"
#include "opengpu_native_joint_build_internal.h"
#include "opengpu_native_sources_features.h"
#include "opengpu_internal.h"
#include "pipe/p_context.h"
#define opengpu_native_geometry_program opengpu_native_geometry_wire_program
#include "opengpu_native_geometry_abi.h"
#undef opengpu_native_geometry_program
#include <errno.h>
#include <string.h>

_Static_assert(sizeof(((struct opengpu_native_joint_geometry_shader *)0)->gng) ==
    OPENGPU_NATIVE_GEOMETRY_PROGRAM_BYTES, "GNG1 source extent");

#define G(n) OPENGPU_NATIVE_GEOMETRY_PROGRAM_##n##_WORD
#define ENGINES(caps) (((caps)->words[OPENGPU_NATIVE_BINNED_HOST_ENGINES_WORD] & \
    OPENGPU_NATIVE_BINNED_HOST_ENGINES_MASK) >> OPENGPU_NATIVE_BINNED_HOST_ENGINES_SHIFT)
static void geometry_shader(const struct opengpu_native_five_description *program,
    const struct opengpu_native_joint_build_request *request,
    struct opengpu_native_joint_geometry_shader *shader)
{
    const struct opengpu_native_geometry_layout *layout = &program->geometry.layout;
    const struct opengpu_native_fragment_metadata_v2 *fragment = &program->fragment.metadata;
    *shader = (struct opengpu_native_joint_geometry_shader){
        .program = program->code[3], .uniforms = program->uniforms[3],
        .gng = {OPENGPU_NATIVE_GEOMETRY_PROGRAM_MAGIC, OPENGPU_NATIVE_GEOMETRY_PROGRAM_BYTES,
            OPENGPU_NATIVE_GEOMETRY_PROGRAM_VERSION, program->context_id, request->pass,
            request->generation, layout->input_vertices, layout->invocations, layout->output_topology,
            layout->max_vertices, layout->input_components, layout->output_components,
            layout->builtin_output_mask, layout->input_varyings, fragment->varying_slots, layout->version},
    };
    uint32_t *gng = shader->gng;
    gng[G(FLATMASK)] = (uint32_t)fragment->flat_mask;
    gng[G(FLATMASK) + 1] = (uint32_t)(fragment->flat_mask >> 32);
    for (unsigned i = 0; i < layout->input_components; i++) {
        gng[G(INPUTSOURCES0) + i] = layout->input_sources[i];
        shader->evaluation_components[i] = 0x80u | program->evaluation_components[i].component;
    }
    for (unsigned i = 0; i < 68; i++) {
        const struct opengpu_native_joint_mapping *mapping = &program->fragment_components[i];
        gng[G(OUTPUTSOURCES0_VALID) + 2 * i] = mapping->valid;
        gng[G(OUTPUTSOURCES0_SOURCE) + 2 * i] = mapping->component;
    }
}
#undef G

static void release_five_source(void *source)
{
    opengpu_native_five_source_destroy(source);
}

static struct opengpu_native_joint_build_source *geometry_build_source_create(
    const struct opengpu_native_joint_build_request *request, struct opengpu_native_five_source *source,
    const struct opengpu_native_binned_host_caps *caps, bool driver_profile, bool pixel_mask, bool sample_inputs)
{
    if (!request || !request->context || request->source || !caps ||
        ENGINES(caps) != 4 || !opengpu_native_source_frame_valid_profile(caps, true)) {
        errno = EINVAL;
        return NULL;
    }
    const struct opengpu_native_joint_build_request captured = *request;
    const struct opengpu_native_joint_runtime runtime = {
        .frame = *caps, .engines = 4, .sample_inputs = sample_inputs,
    };
    if (!opengpu_native_five_source_retain(source, captured.context)) return NULL;
    struct opengpu_native_five_description five;
    int error = EINVAL;
    if (opengpu_native_five_source_describe(source, &five) ||
        !opengpu_native_fragment_metadata_valid_v3(&five.fragment.metadata))
        goto fail;
    const unsigned abi = five.fragment.metadata.abi_version;
    if ((abi != 5 && !(sample_inputs && abi == 7) && !(pixel_mask && abi == 10)) ||
        (five.fragment.interpolation_version && !sample_inputs)) {
        error = ENOTSUP;
        goto fail;
    }
    struct opengpu_native_joint_description program = {
        .context_id = five.context_id,
        .vertex_layout = five.vertex_layout,
        .vertex = five.vertex,
        .tess = {five.tess[0], five.tess[1]},
        .fragment.metadata = five.fragment.metadata,
        .fragment_interpolation_version = five.fragment.interpolation_version,
        .code = {five.code[0], five.code[1], five.code[2], five.code[4]},
        .uniforms = {five.uniforms[0], five.uniforms[1], five.uniforms[2], five.uniforms[4]},
    };
    memcpy(program.vertex_components, five.vertex_components, sizeof(program.vertex_components));
    /* GNT's direct TES-to-raster component map is empty on the GS route.
     * The separate GNG carries the compiler's TES-to-GS and GS-to-FS mappings. */
    struct opengpu_native_joint_geometry_shader shader;
    geometry_shader(&five, &captured, &shader);
    struct opengpu_native_joint_build_source *result =
        opengpu_native_joint_encode_source(&captured, &program, &runtime, &shader,
            (struct opengpu_native_joint_source_lease){source, release_five_source}, driver_profile);
    if (result) return result;
    error = errno ? errno : EINVAL;
fail:
    opengpu_native_five_source_destroy(source);
    errno = error;
    return NULL;
}

struct opengpu_native_joint_build_source *opengpu_native_joint_geometry_build_source_create(
    const struct opengpu_native_joint_build_request *request, struct opengpu_native_five_source *source,
    const struct opengpu_native_binned_host_caps *caps)
{
    return geometry_build_source_create(request, source, caps, false, true, false);
}

struct opengpu_native_joint_build_source *opengpu_native_joint_geometry_build_source_create_driver(
    const struct opengpu_native_joint_build_request *request, struct opengpu_native_five_source *source)
{
    struct opengpu_native_joint_geometry_runtime runtime;

    if (!request || !request->context || request->source) { errno = EINVAL; return NULL; }
    int fd = pipe_opengpu_screen_fd(opengpu_screen_gpu(request->context->screen));
    if (opengpu_native_joint_geometry_runtime_query(fd, &runtime)) return NULL;
    if ((request->feedback_id && !runtime.transform_feedback) ||
        (request->texture_count && !runtime.checked_textures)) {
        errno = ENOTSUP;
        return NULL;
    }
    return geometry_build_source_create(request, source, &runtime.frame, true,
        runtime.geometry_pixel_mask, runtime.sample_inputs);
}
