/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_TESS_FRONTEND_H
#define OPENGPU_TESS_FRONTEND_H
/* Linked graphics program limit per shader stage. */
#define OPENGPU_LINKED_TEXTURE_IMAGE_UNITS_PER_STAGE 16u
/* Counted per-patch values exclude the six tessellation levels. */
#define OPENGPU_TESS_PATCH_COMPONENTS 120u
#ifdef __cplusplus
extern "C" {
#endif
struct pipe_context; struct pipe_resource; struct gl_context;
struct opengpu_native_tess_input_map;
struct opengpu_native_tess_program;
struct opengpu_native_tess_texture_link;
/* Compiler/private-source path. Stage arguments use GPU resource tags
 * VS=0, FS=1, GS=3, TCS=4 and TES=5.
 * filenames order VS,TCS,TES,GS,FS. Supply TCS and TES together, with optional
 * GS, or set both tessellation entries to NULL and supply GS. Linked limits: API72,
 * graphics60 references, 12 blocks/stage, 1024 default components, 16KiB UBOs.
 */
void opengpu_tess_frontend_limits(struct gl_context *);
void *opengpu_tess_frontend_compile(const char *const filenames[5], const char *dump_prefix);
void *opengpu_tess_frontend_texture_compile(const char *const filenames[5], const char *dump_prefix);
int opengpu_tess_frontend_texture_stage_link(void *, unsigned gpu_stage, struct opengpu_native_tess_texture_link *);
int opengpu_tess_frontend_texture_programs(void *, unsigned patch_vertices,
    struct opengpu_native_tess_program *control, struct opengpu_native_tess_program *evaluation,
    struct opengpu_native_tess_texture_link *control_link, struct opengpu_native_tess_texture_link *evaluation_link);
void opengpu_tess_frontend_destroy(void *);
const void *opengpu_tess_frontend_tokens(void *, unsigned gpu_stage);
unsigned opengpu_tess_frontend_blocks(void *, unsigned gpu_stage);
unsigned opengpu_tess_frontend_binding(void *, unsigned gpu_stage, unsigned logical_block);
unsigned opengpu_tess_frontend_components(void *, unsigned gpu_stage);
int opengpu_tess_frontend_input_map(void *,struct opengpu_native_tess_input_map *);
int opengpu_tess_frontend_control_output_map(void *,struct opengpu_native_tess_input_map *);
int opengpu_tess_frontend_geometry_maps(void *,struct opengpu_native_tess_input_map *,struct opengpu_native_tess_input_map *);
int opengpu_tess_frontend_ubos(void *, struct pipe_context *,
    struct pipe_resource *const resources[72], const unsigned offsets[72], const unsigned sizes[72]);
int opengpu_tess_frontend_defaults(void *, struct pipe_context *, unsigned gpu_stage,
    const unsigned *values, unsigned components);
#ifdef __cplusplus
}
#endif
#endif
