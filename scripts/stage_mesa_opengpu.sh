#!/usr/bin/env bash
# Copy the out-of-tree Gallium driver into the pinned Mesa 22.3 tree and
# register it as the opengpu DRI driver. depends/mesa is a local checkout,
# not a fork: re-run this after replacing that checkout.
set -euo pipefail

GPU_DIR="$(cd "$(dirname "$0")/.." && pwd)"
MESA="${MESA:-$GPU_DIR/depends/mesa}"
DEST="$MESA/src/gallium/drivers/opengpu"

[ -d "$MESA/src/gallium" ] || {
    echo "FAIL: Mesa checkout missing at $MESA" >&2
    echo "Clone mesa-22.3.6 there, then re-run." >&2
    exit 1
}

# Preserve full typed uniform indices before Mesa's byte/vec4 conversions.
# Reject unknown local edits before copying or changing any staged driver file.
python3 "$GPU_DIR/scripts/apply_mesa_uniform_index_patch.py" --mesa "$MESA"
python3 "$GPU_DIR/scripts/apply_mesa_gles_uniform_patch.py" --mesa "$MESA"

mkdir -p "$DEST"
cp "$GPU_DIR/userspace/gallium/"*.c "$GPU_DIR/userspace/gallium/"*.h "$DEST/"
cp "$GPU_DIR/userspace/pipe_opengpu.c" "$GPU_DIR/userspace/pipe_opengpu.h" "$GPU_DIR/userspace/opengpu_pixel_format.h" \
   "$GPU_DIR/userspace/opengpu_retry.h" "$GPU_DIR/userspace/opengpu_buffer_texture.h" \
    "$GPU_DIR/userspace/opengpu.c" "$GPU_DIR/userspace/opengpu.h" \
    "$GPU_DIR/userspace/opengpu_native_sample_graphics.c" "$GPU_DIR/userspace/opengpu_native_sample_graphics.h" \
    "$GPU_DIR/userspace/opengpu_framebuffer_blit.h" \
    "$GPU_DIR/driver/opengpu_native_sample_transport_features.h" "$GPU_DIR/driver/opengpu_native_sample_transport_abi.h" \
    "$GPU_DIR/driver/opengpu_native_geometry_transport_features.h" "$GPU_DIR/driver/opengpu_native_geometry_transport_abi.h" \
    "$GPU_DIR/driver/opengpu_tessellation_joint_host.h" \
    "$GPU_DIR/driver/opengpu_native_geometry_abi.h" \
    "$GPU_DIR/driver/opengpu_tessellation_job_validate.h" "$GPU_DIR/driver/opengpu_tessellation_canonical_layout.h" \
    "$GPU_DIR/driver/opengpu_native_tessellation_job_abi.h" "$GPU_DIR/driver/opengpu_native_tessellation_sequence_abi.h" \
    "$GPU_DIR/driver/opengpu_native_tessellation_triangle_job_abi.h" "$GPU_DIR/driver/opengpu_native_tessellation_triangle_sequence_abi.h" \
    "$GPU_DIR/driver/opengpu_native_tessellation_quad_job_abi.h" "$GPU_DIR/driver/opengpu_native_tessellation_quad_sequence_abi.h" \
    "$GPU_DIR/driver/opengpu_protected_tessellation_joint_abi.h" \
    "$GPU_DIR/driver/opengpu_protected_tessellation_joint_geometry_abi.h" \
    "$GPU_DIR/driver/opengpu_native_sources_features.h" "$GPU_DIR/driver/opengpu_native_preflight_features.h" \
    "$GPU_DIR/driver/opengpu_native_preflight_abi.h" "$GPU_DIR/driver/opengpu_compute_resource_abi.h" \
    "$GPU_DIR/driver/opengpu_compute_texture_format_info.h" "$GPU_DIR/driver/opengpu_six_stage_texture_abi.h" \
    "$GPU_DIR/driver/opengpu_texture_image_level_abi.h" "$GPU_DIR/driver/opengpu_texture_sampler_abi.h" \
    "$GPU_DIR/driver/opengpu_native_advanced_blend_abi.h" "$GPU_DIR/driver/opengpu_raster_capabilities.h" \
    "$GPU_DIR/driver/opengpu_transform_feedback_abi.h" "$GPU_DIR/driver/opengpu_transform_feedback_transport.h" \
    "$GPU_DIR/driver/opengpu_uniform_abi.h" \
    "$GPU_DIR/userspace/opengpu_native_runtime.c" "$GPU_DIR/userspace/opengpu_native_runtime.h" \
    "$GPU_DIR/driver/opengpu_drm.h" "$GPU_DIR/driver/gpu_abi.h" "$GPU_DIR/driver/opengpu_formats.h" \
    "$GPU_DIR/driver/opengpu_shader_resources.h" "$GPU_DIR/driver/opengpu_kernarg_va.h" \
    "$GPU_DIR/driver/opengpu_native_layout.h" \
    "$GPU_DIR/driver/opengpu_native_frame.c" "$GPU_DIR/driver/opengpu_native_frame.h" \
    "$GPU_DIR/driver/opengpu_native_frame_internal.h" "$GPU_DIR/driver/opengpu_native_layered_abi.h" \
    "$GPU_DIR/driver/opengpu_native_frame_abi.h" "$GPU_DIR/driver/opengpu_native_binned_abi.h" \
    "$GPU_DIR/driver/opengpu_native_binned_host_abi.h" \
    "$GPU_DIR/driver/opengpu_typed_fragment_state_abi.h" \
    "$GPU_DIR/driver/opengpu_buffer_view.h" "$GPU_DIR/driver/opengpu_image_format_policy.h" \
    "$GPU_DIR/driver/opengpu_texture_image_format_abi.h" \
    "$GPU_DIR/driver/opengpu_visibility_query_abi.h" \
    "$GPU_DIR/driver/opengpu_shader_validator.h" \
    "$GPU_DIR/driver/opengpu_shared_own_proof.h" "$GPU_DIR/driver/opengpu_shared_range_proof.h" "$DEST/"
python3 - "$DEST" <<'PY'
import pathlib, sys
for path in pathlib.Path(sys.argv[1]).glob("*.[ch]"):
    text = path.read_text()
    # Both userspace/ and userspace/gallium/ now share a flat Mesa directory.
    updated = text
    for prefix in ("../driver/", "../../driver/"):
        updated = updated.replace(f'#include "{prefix}', '#include "')
    if updated != text:
        path.write_text(updated)
PY

python3 - "$MESA" <<'PY'
import pathlib, sys
mesa = pathlib.Path(sys.argv[1])

# The OpenGPU Gallium context completes submissions synchronously and exposes
# Mesa's sync entry points on ES2 through GL_APPLE_sync.  Mesa 22.3 has the
# APPLE sync entry points in its dispatch table but omits the extension-table
# alias, so add the alias when staging this out-of-tree driver.
extensions = mesa / "src/mesa/main/extensions_table.h"
extensions_text = extensions.read_text()
apple_sync = "EXT(APPLE_sync                               , ARB_sync                              ,  x ,  x ,  x , ES2, 2003)"
if apple_sync not in extensions_text:
    anchor = "EXT(APPLE_packed_pixels                     , dummy_true                             , GLL,  x ,  x ,  x , 2002)\n"
    if anchor not in extensions_text:
        raise SystemExit("APPLE extension anchor missing")
    extensions.write_text(extensions_text.replace(anchor, anchor + apple_sync + "\n", 1))

# GL_APPLE_sync uses the same Mesa sync implementation as GL_ARB_sync.  The
# pinned Mesa generator otherwise hides the entry points from eglGetProcAddress
# for ES2 because ARB_sync.xml only tags them as ES3 functions.
sync_xml = mesa / "src/mapi/glapi/gen/ARB_sync.xml"
sync_text = sync_xml.read_text()
sync_text_updated = sync_text.replace('es2="3.0"', 'es2="2.0"')
if sync_text_updated != sync_text:
    sync_xml.write_text(sync_text_updated)

def insert_once(path, needle, addition, after=True):
    file = mesa / path
    text = file.read_text()
    if addition.strip() in text or "GALLIUM_OPENGPU" in text and path.endswith("drm_helper.h") and "opengpu/opengpu_public.h" in text:
        if addition.strip() in text:
            return
    if needle not in text:
        raise SystemExit(f"anchor missing in {path}")
    if after:
        text = text.replace(needle, needle + addition, 1)
    else:
        text = text.replace(needle, addition + needle, 1)
    file.write_text(text)

dri2 = mesa / "src/egl/drivers/dri2/egl_dri2.c"
dri2_text = dri2.read_text()
dri2_old = '''static _EGLProc
dri2_get_proc_address(const char *procname)
{
   return _glapi_get_proc_address(procname);
}
'''
dri2_new = '''static _EGLProc
dri2_get_proc_address(const char *procname)
{
   /* GL_APPLE_sync aliases the core Mesa sync entry points. */
   static const char *const apple_names[] = {
      "glFenceSyncAPPLE", "glIsSyncAPPLE", "glDeleteSyncAPPLE",
      "glClientWaitSyncAPPLE", "glWaitSyncAPPLE",
      "glGetInteger64vAPPLE", "glGetSyncivAPPLE", NULL,
   };
   static const char *const core_names[] = {
      "glFenceSync", "glIsSync", "glDeleteSync", "glClientWaitSync",
      "glWaitSync", "glGetInteger64v", "glGetSynciv", NULL,
   };
   unsigned i;

   for (i = 0; apple_names[i]; i++)
      if (!strcmp(procname, apple_names[i]))
         return _glapi_get_proc_address(core_names[i]);
   return _glapi_get_proc_address(procname);
}
'''
if dri2_old in dri2_text and dri2_new not in dri2_text:
    dri2.write_text(dri2_text.replace(dri2_old, dri2_new, 1))

gbm = mesa / "src/gbm/backends/dri/gbm_dri.c"
egl_dri2 = mesa / "src/egl/drivers/dri2/egl_dri2.c"
egl_dri2_text = egl_dri2.read_text()
visual_anchor = """dri2_match_config(const _EGLConfig *conf, const _EGLConfig *criteria)
{
"""
visual_guard = """   /* Native GBM visuals with equal channel sizes can have different byte
    * orders. Keep their DRI configs separate; eglChooseConfig itself still
    * ignores EGL_NATIVE_VISUAL_ID as required by EGL. */
   if (criteria->NativeVisualID &&
       conf->NativeVisualID != criteria->NativeVisualID)
      return EGL_FALSE;

"""
if visual_guard not in egl_dri2_text:
    if egl_dri2_text.count(visual_anchor) != 1:
        raise SystemExit("EGL native-visual config anchor missing")
    egl_dri2.write_text(egl_dri2_text.replace(visual_anchor,
                         visual_anchor + visual_guard, 1))

gbm_text = gbm.read_text()
old_cap = """   switch (cap) {
   case DRI_LOADER_CAP_FP16:
      return 1;
   default:
      return 0;
   }"""
new_cap = """   switch (cap) {
   case DRI_LOADER_CAP_FP16:
   case DRI_LOADER_CAP_RGBA_ORDERING:
      /* Expose RGBA-byte visuals alongside BGRA. OpenGPU's native pixel
       * format ABI supports both memory orders for rendering and scanout. */
      return 1;
   default:
      return 0;
   }"""
if "DRI_LOADER_CAP_RGBA_ORDERING" not in gbm_text:
    if old_cap not in gbm_text:
        raise SystemExit("gbm capability switch not found")
    gbm.write_text(gbm_text.replace(old_cap, new_cap, 1))

insert_once(
    "src/gallium/auxiliary/target-helpers/drm_helper.h",
    "#endif /* DRM_HELPER_H */\n",
    """
#ifdef GALLIUM_OPENGPU
#include "opengpu/opengpu_public.h"

static struct pipe_screen *
pipe_opengpu_create_screen(int fd, const struct pipe_screen_config *config)
{
   struct pipe_screen *screen;

   screen = opengpu_drm_screen_create(fd, config);
   return screen ? debug_screen_wrap(screen) : NULL;
}
DRM_DRIVER_DESCRIPTOR(opengpu, NULL, 0)
#else
DRM_DRIVER_DESCRIPTOR_STUB(opengpu)
#endif

""",
    after=False,
)

pub = mesa / "src/gallium/auxiliary/target-helpers/drm_helper_public.h"
pub_text = pub.read_text()
if "opengpu_driver_descriptor" not in pub_text:
    pub.write_text(pub_text.replace(
        "#endif /* _DRM_HELPER_PUBLIC_H */",
        "extern const struct drm_driver_descriptor opengpu_driver_descriptor;\n\n#endif /* _DRM_HELPER_PUBLIC_H */",
    ))

loader = mesa / "src/gallium/auxiliary/pipe-loader/pipe_loader_drm.c"
loader_text = loader.read_text()
if "opengpu_driver_descriptor" not in loader_text:
    loader.write_text(loader_text.replace(
        "   &zink_driver_descriptor,\n",
        "   &zink_driver_descriptor,\n   &opengpu_driver_descriptor,\n",
        1,
    ))

target = mesa / "src/gallium/targets/dri/target.c"
target_text = target.read_text()
if "GALLIUM_OPENGPU" not in target_text:
    target.write_text(target_text.replace(
        "#if defined(GALLIUM_LIMA)\n",
        "#if defined(GALLIUM_OPENGPU)\nDEFINE_LOADER_DRM_ENTRYPOINT(opengpu)\n#endif\n\n#if defined(GALLIUM_LIMA)\n",
        1,
    ))

dri = mesa / "src/gallium/targets/dri/meson.build"
dri_text = dri.read_text()
if "driver_opengpu" not in dri_text:
    dri_text = dri_text.replace(
        "    driver_asahi, driver_crocus\n",
        "    driver_asahi, driver_crocus, driver_opengpu\n",
        1,
    )
    dri_text = dri_text.replace(
        "             [with_gallium_asahi, 'asahi_dri.so']]\n",
        "             [with_gallium_asahi, 'asahi_dri.so'],\n"
        "             [with_gallium_opengpu, 'opengpu_dri.so']]\n",
        1,
    )
    dri.write_text(dri_text)

root = mesa / "meson.build"
root_text = root.read_text()
if "with_gallium_opengpu" not in root_text:
    root_text = root_text.replace(
        "with_gallium_v3d = gallium_drivers.contains('v3d')\n",
        "with_gallium_v3d = gallium_drivers.contains('v3d')\n"
        "with_gallium_opengpu = gallium_drivers.contains('opengpu')\n",
        1,
    )
    root.write_text(root_text)

options = mesa / "meson_options.txt"
opt_text = options.read_text()
if "'opengpu'" not in opt_text:
    opt_text = opt_text.replace(
        "'panfrost', 'iris', 'lima', 'zink', 'd3d12', 'asahi', 'crocus'\n",
        "'panfrost', 'iris', 'lima', 'zink', 'd3d12', 'asahi', 'crocus', 'opengpu'\n",
        1,
    )
    options.write_text(opt_text)

gallium = mesa / "src/gallium/meson.build"
gallium_text = gallium.read_text()
if "with_gallium_opengpu" not in gallium_text:
    gallium_text = gallium_text.replace(
        "if with_gallium_v3d\n",
        "if with_gallium_opengpu\n"
        "  subdir('drivers/opengpu')\n"
        "else\n"
        "  driver_opengpu = declare_dependency()\n"
        "endif\n"
        "if with_gallium_v3d\n",
        1,
    )
    gallium.write_text(gallium_text)
PY

cat > "$DEST/meson.build" <<'EOF'
# Generated by scripts/stage_mesa_opengpu.sh. The sources live in the OpenGPU
# repo; this file only exists inside the pinned Mesa checkout.
libopengpu_gallium = static_library(
  'opengpu_gallium',
  files(
    'opengpu_screen.c',
    'opengpu_context.c',
    'opengpu_fs_emit.c',
    'opengpu_vs_emit.c',
    'opengpu_cs_emit.c',
    'opengpu_native_uniform_emit.c',
    'opengpu_native_fragment_v2.c',
    'opengpu_native_fragment_v3.c',
    'opengpu_native_tess_uniform_emit.c',
    'opengpu_native_geometry_emit.c',
    'opengpu_native_five_stage.c',
    'opengpu_native_five_program.c',
    'opengpu_native_five_constants.c',
    'opengpu_native_joint_build_source.c',
    'opengpu_native_joint_geometry_build_source.c',
    'opengpu_native_joint_program.c',
    'opengpu_native_joint_constants.c',
    'opengpu_native_graphics.c',
    'opengpu_native_graphics_v2.c',
    'opengpu_native_draw_v2.c',
    'opengpu_native_sample_program.c',
    'opengpu_native_fs_emit.c',
    'opengpu_native_sample_graphics.c',
    'opengpu_native_draw.c',
    'opengpu_native_runtime.c',
    'opengpu_native_frame.c',
    'pipe_opengpu.c',
    'opengpu.c',
  ),
  include_directories : [
    inc_include, inc_src, inc_gallium, inc_gallium_aux,
    include_directories('.'),
  ],
  c_args : ['-DHAVE_ENDIAN_H', '-DOPENGPU_GALLIUM_JOINT_GEOMETRY=1'],
  gnu_symbol_visibility : 'hidden',
  dependencies : [dep_libdrm, idep_mesautil, idep_nir_headers],
)

driver_opengpu = declare_dependency(
  compile_args : '-DGALLIUM_OPENGPU',
  link_with : libopengpu_gallium,
)
EOF

echo "Staged OpenGPU Gallium driver into $DEST"
