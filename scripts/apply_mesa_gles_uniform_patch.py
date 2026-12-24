#!/usr/bin/env python3
"""Stage the exact Mesa 22.3.6 GL compiler and capability fixes."""

import argparse
import hashlib
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
STATE_TRACKER = Path("src/mesa/state_tracker")
PATCH = ROOT / "scripts/patches/mesa-22.3.6-gles-default-uniforms.patch"
PUBLIC_BLOCK_PATCH = ROOT / "scripts/patches/mesa-22.3.6-public-uniform-blocks.patch"
SAMPLE_SHADING_PATCH = ROOT / "scripts/patches/mesa-22.3.6-sample-shading-version.patch"
CONTEXT_SAMPLE_SHADING_PATCH = ROOT / "scripts/patches/mesa-22.3.6-sample-shading-context.patch"
ES_SAMPLE_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-sample-interpolation.patch"
OCCLUSION_QUERY_PATCH = ROOT / "scripts/patches/mesa-22.3.6-occlusion-query-capability.patch"
ES_TEXTURE_FORMATS_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-texture-formats.patch"
DEPTH_CUBE_PATCH = ROOT / "scripts/patches/mesa-22.3.6-depth-cube-capability.patch"
ES_VERTEX_FEEDBACK_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-vertex-feedback.patch"
ES_GPU_SHADER5_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-gpu-shader5.patch"
ES_CUBE_ARRAY_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-cube-array.patch"
ES_GEOMETRY_SHADER_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-geometry-shader.patch"
ES_TESSELLATION_SHADER_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-tessellation-shader.patch"
TESS_LIMITS_PATCH = ROOT / "scripts/patches/mesa-22.3.6-tessellation-limits.patch"
ES32_COMBINED_STORAGE_POSTIMAGE = "5b686242dd2dd4aac179afb43bf5418ee70960c5679fcc55705ab2dc0a58f010"
JOINT_STAGE_POSTIMAGE = "28bd99214f1e2aa2d7a17a9f69360383039a41801ac17de16b9ce6ef7e3bb6fd"
ES32_OUTPUT_POSTIMAGE = "5f54beb05d999004cd4761e5b74923efee101724662c9402e4ccc45a88680f4c"
JOINT_CAPACITY_POSTIMAGE = "8db2bbd36533d25d8fd78397bebbffdc7afc4942a0e8b50076073ad7d1e3b7f1"
JOINT_TEXTURE_POSTIMAGE = "3b78287bbb45b055dd33446e3fa44c775d8d7ef81e523c4f8658d93cad36f98b"
DEFAULT_ES32_POSTIMAGE = "c5c9326345ca8aba93e9d0f35019b36f95ec1999bdc11d82408d511cac977e40"
ES_UBO_ALIGNMENT_POSTIMAGE = "e2538450f4c0a656ce8783a32f3f2070efe1287f56b8c5a0c1106ee6aaa119d1"
ES_EXTENSION_GATES_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-extension-gates.patch"
ES_UBO_ALIGNMENT_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-ubo-alignment.patch"
DEFAULT_ES32_PATCH = ROOT / "scripts/patches/mesa-22.3.6-default-es32.patch"
JOINT_TEXTURE_PATCH = ROOT / "scripts/patches/mesa-22.3.6-joint-texture-units.patch"
JOINT_CAPACITY_PATCH = ROOT / "scripts/patches/mesa-22.3.6-joint-capacity.patch"
ES32_OUTPUT_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es32-combined-outputs.patch"
JOINT_STAGE_PATCH = ROOT / "scripts/patches/mesa-22.3.6-joint-stage.patch"
ES32_COMBINED_STORAGE_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es32-combined-storage.patch"
ES32_IMAGE_SIZE_POSTIMAGE = "c1fed7f2141d5383715b2dd689c5f22da449751c40a30027f7f652f319912d94"
ES32_IMAGE_SIZE_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es32-image-size.patch"
ES32_STAGE_LIMITS_POSTIMAGE = "8e19370bd3d856392dcacedeb558a4a58045e0951d119cfd0f4d599b769f61ac"
ES32_STAGE_LIMITS_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es32-stage-limits.patch"
ES32_DISCOVERY_POSTIMAGE = "ef6a4857dfdcf05b587557b93f371afe67dbcfafbabefd547c54939c719c9434"
ES32_DISCOVERY_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es32-discovery.patch"
ES32_VERSION_GATES_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es32-version-gates.patch"
QUERY_RETIREMENT_PATCH = ROOT / "scripts/patches/mesa-22.3.6-occlusion-query-retirement.patch"
STAGE_QUERY_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-stage-storage-queries.patch"
STAGE_QUERY_OBJECT = Path("src/mesa/main/get.c")
STAGE_QUERY_PREIMAGE = "8bb627312cdfa508ebcce2d6118e860ab7b2adee65be76e88e849d728f2639a0"
STAGE_QUERY_POSTIMAGE = "2249889e6a6e840622175372c34fd01d0d6da2f3cb42969443a00fe331fae320"
NTT_OBJECT = Path("src/gallium/auxiliary/nir/nir_to_tgsi.c")
NTT_PREIMAGE = "a58fb50693733bd1cd29b8a716fdf968cfd3f811bbe45a0dc8033e8ed022c003"
NTT_POSTIMAGE = "2cf2d7f7151be2f0b8b2182fac65b9dd56f11578073747bd6f57217f7225c5f1"
NTT_PATCH = ROOT / "scripts/patches/mesa-22.3.6-shared-binding.patch"
READPIX_OBJECT = Path("src/mesa/main/readpix.c")
READPIX_PREIMAGE = "bfc69e0e1ca05753836a57a6b73feaca57d510f7c028bfef941696d35c09cf8f"
READPIX_POSTIMAGE = "2adbbe9b60b51a4cc55eef1c1b61f63444d43e7588bd905c75434ecf259ba26e"
READPIX_PATCH = ROOT / "scripts/patches/mesa-22.3.6-clipped-readback.patch"
DEBUG_OBJECT = Path("src/mesa/main/debug_output.c")
DEBUG_PREIMAGE = "a138a0a085a6971d297288ba5dfcc7eb8020256ba9105849a66f905ede3330a4"
DEBUG_POSTIMAGE = "f5e59adc29e0bfbfb11f3818685225f112dc4832f344880b95693e02faba6d94"
DRAW_DEBUG_PATCH = ROOT / "scripts/patches/mesa-22.3.6-patch-diagnostic.patch"
COMPUTE_DEBUG_POSTIMAGE = "137ecb394b1f29323b8c048db723934ad7c85382c2e52ee90c73ee553196f291"
DEBUG_PATCH = ROOT / "scripts/patches/mesa-22.3.6-compute-diagnostic.patch"
LABEL_OBJECT = Path("src/mesa/main/objectlabel.c")
LABEL_PREIMAGE = "a95b46bc21b2dded1363a2f424dc71fdf5d0a1ac2b4cb52465b1dd20939522ed"
LABEL_POSTIMAGE = "f4044f0028f0cecdd26eb2dc927ebc7991272ac22571fc90905419a092e6d5e1"
LABEL_PATCH = ROOT / "scripts/patches/mesa-22.3.6-object-label.patch"
VERSION_OBJECT = Path("src/mesa/main/version.c")
VERSION_PREIMAGE = "d7f3a28878cd66409691f1b6cbfee21d2812500460c22df460da1182d402c59c"
VERSION_POSTIMAGE = "4728184149a3921a14a3679c57c20b172fa26c32669a644627bf9abb73f388b2"
FRAMEBUFFER_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-framebuffer-limits.patch"
VERSION_VARYING_POSTIMAGE = "e5ac84cc7301b2eea11d585ee24c103e4984f03414138c4f0e96ec29b3da246e"
VARYING_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-varying-limits.patch"
VERSION_UNIFORM_POSTIMAGE = "58177072dfc5a99139aea5396b351589d79571379bbd62a847a9cc5f7a38e3eb"
VERSION_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-default-uniform-limits.patch"
RESET_POLL_PATCH = ROOT / "scripts/patches/mesa-22.3.6-reset-status-poll.patch"
RESET_NOTIFICATION_PATCH = ROOT / "scripts/patches/mesa-22.3.6-reset-notification.patch"
ROBUST_MANAGER_POSTIMAGE = "51cf8ef78b4e486c6eb1eda70157cb10e96918f9d7c038bb914aafb93f59772b"
ROBUST_CONTEXT_PATCH = ROOT / "scripts/patches/mesa-22.3.6-robust-context.patch"
LOST_OBJECT = Path("src/mesa/main/robustness.c")
LOST_PREIMAGE = "70acbc5879b5eafc94061a291e523c5392c642a7905796ad34d2e49bf332b147"
LOST_POSTIMAGE = "ba3a65a21860d79ed2927568d9ade919f8f6c83d39067538aa58e50072a93a0e"
DIRECT_LOST_POSTIMAGE = "2d3f2609967655bbe05608c4e8b6e40a338b967054023185b49b75fee59437be"
GLTHREAD_RESET_PATCH = ROOT / "scripts/patches/mesa-22.3.6-glthread-reset.patch"
LOST_PATCH = ROOT / "scripts/patches/mesa-22.3.6-lost-dispatch.patch"
RESET_OBJECT = STATE_TRACKER / "st_cb_flush.c"
RESET_PREIMAGE = "02d3e46eff890ae0414a02bae992d1df4b57d5c741f9eaae76ce5b893bafdab4"
RESET_POSTIMAGE = "c4d136f17e302822f69d12327288b87055e3d9971e3a3efac2a6b6d322890a39"
TEXTURE_BIND_PATCH = ROOT / "scripts/patches/mesa-22.3.6-texture-bind-target.patch"
CSO_GEOMETRY_TESS_PATCH = ROOT / "scripts/patches/mesa-22.3.6-cso-geometry-tessellation.patch"
CSO_CALLBACK_POSTIMAGE = "cd5763a92d2613a108809a94b3179affb55aa9925678b61e0285e47bfaa1e7a7"
CSO_JOINT_STAGE_PATCH = ROOT / "scripts/patches/mesa-22.3.6-cso-joint-stage.patch"
CSO_CALLBACK_PATCH = ROOT / "scripts/patches/mesa-22.3.6-cso-stage-callbacks.patch"
STAGE_LINK_PATCH = ROOT / "scripts/patches/mesa-22.3.6-stage-link-limits.patch"
STAGE_LINK_OBJECT = STATE_TRACKER / "st_glsl_to_ir.cpp"
STAGE_LINK_PREIMAGE = "345214b32e71f6ac379bd8e2d56299c61b164a6a82242412ee594014380052df"
OUTPUT_LINK_PATCH = ROOT / "scripts/patches/mesa-22.3.6-combined-output-link.patch"
STAGE_LINK_POSTIMAGE = "3d4a5da2df4ea57a83d09b521fc6fb31902dc774fe0f6bb6cbbe2e703c872275"
STAGE_COMPONENTS_POSTIMAGE = "6437cb4df9be6bf3fd3d3d57f58aa07a5f321a4b6cf2c177cc1f583106dfd8d9"
VERTEX_ARRAY_PATCH = ROOT / "scripts/patches/mesa-22.3.6-es-vertex-attrib-format.patch"
VERTEX_ARRAY_OBJECT = Path("src/mesa/main/varray.c")
VERTEX_ARRAY_PREIMAGE = "abf843dec2ea811c52ed5030a10ffd9d9e7e8c156545648e796d2b3aca1e1a63"
VERTEX_ARRAY_POSTIMAGE = "48f7540a377bc8fc9bbcce5203968f14032b2a66d9ea2e1044c8b50e4ea6ef37"
QUERY_OBJECT = Path("src/mesa/main/queryobj.c")
QUERY_PREIMAGE = "d6dfe46fdf33dffbf64bed2ce03b2b5686008aca2c0c6f598fcda43112d13e4f"
QUERY_POSTIMAGE = "c0d5394646110c9c6b619cc178d05e51987c8f1f6a5cd50e4d5712929f96d033"
TEXTURE_OBJECT = STATE_TRACKER / "st_cb_texture.c"
TEXTURE_PREIMAGE = "9777d0b1e24057ab99aab48e8922e85a5dd1ced0d5ffac816feb52bc125a71d8"
TEXTURE_POSTIMAGE = "73a4dd6936a48553f4149098a39e9dbd19aa2fb9bb1045f1b7df186038465736"
CSO_OBJECT = Path("src/gallium/auxiliary/cso_cache/cso_context.c")
CSO_PREIMAGE = "14cc52ce4592e4fb86a7b1b34c3b0625a0b45cd4ff64fad3c76fc14a3419d20e"
CSO_GEOMETRY_POSTIMAGE = "15b74079e45f1054f117bd8327df6eb1050fb24a512becaf4f885257e8e628c8"
CSO_POSTIMAGE = "f8395d8d922a3998fe0afab725a0ea53342be480d76b6f06db15af90be22f2c1"
GLES_EXTENSIONS_POSTIMAGE = "d54748cc67f34677826814333aac2e44f415073b48321e90f5f22a60a3c4aa0d"
GLES_CONTEXT_POSTIMAGE = "a7c7c9dd336763110c1aa39777daaf8473be0adcc15f646d6a21fbba8c497b03"
PUBLIC_BLOCKS_POSTIMAGE = "08ec2d242a18dee68d1e3fc42119d02fa05c22ca3b9f3a059d5b7d8ca9fda819"
SAMPLE_SHADING_POSTIMAGE = "723b9260c8cc64648df891c647239defc5b953c6007d8e345d0f1016da50b21e"
ES_SAMPLE_POSTIMAGE = "b3144692f323f1af6649c2230cf236101f85b23ad148cc495dbdcfd9e758d5db"
OCCLUSION_QUERY_POSTIMAGE = "93c02d0d122c8875afda43e8d350994449f2caaed8f2a97d58f31bd5f80c5cff"
ES_TEXTURE_FORMATS_POSTIMAGE = "68c22b85037a82e847a1757db63c5884878c79f482441053a7ebe5090df309fb"
DEPTH_CUBE_POSTIMAGE = "0be9e0972ec7684f92aebf1bf73e25ba33098aeca35cae8e1abcae7ee21bd48f"
ES_VERTEX_FEEDBACK_POSTIMAGE = "58c94753c32649854682cf7f8346e365b7a112d443e8ae4b62a7375feba14427"
ES_GPU_SHADER5_POSTIMAGE = "e15c171ddc81562f3e7c3090a6836f2fa96a697b734c773178a2b7b159f716c3"
ES_CUBE_ARRAY_POSTIMAGE = "7463b9dc75dd802cc4feb400bc0ad2b04f1fe42da09adf42419fbf22975f007c"
ES_GEOMETRY_SHADER_POSTIMAGE = "b9f073dd4473dc5dbb8223786477d5f61569ecb9725d9b9c756b372cd06768ce"
ES_TESSELLATION_SHADER_POSTIMAGE = "a86e587412c01d7076d612d8d17ed7f16493f307b4c271a296f7314a6f271a30"
LEGACY_ROBUST_POSTIMAGES = (
    "c967d07b166cd954ecf6c90b5c9e347e83e877482483d1f94164e3978a0ae743",
    "7d52aa82bc552bb67e3f79b030ae19ecbe4a9ff778cc993a5bd2bbb2c19492b6",
)
ES32_VERSION_GATES_POSTIMAGE = "56b41ea7a8774af7cb50c99dc985169ccac5b2a5aec7f90c63df28e13c21b8bd"
TESS_LIMITS_POSTIMAGE = "0eee5c36eef7aa91a970bd69e7552131bd43289cdbf049a41aae48bea04bc7f7"
LEGACY_MANAGER_POSTIMAGE = "f314c991a66b591a90b7973cd5f5d1df4a8cc1c287862b0a5b8a92a8c2fd2d19"
LEGACY_CONTEXT_PATCH = ROOT / "scripts/patches/mesa-22.3.6-legacy-robust-context.patch"
GLES_MANAGER_POSTIMAGE = "0e90027dd11067c8d25fd4ce64a39f0a26f067a8639e5d5e470b6591d69c3e02"
SOURCES = {
    "st_extensions.h": (
        "28dd91cdfa72dbfd8c9a175d63fad1273cb79080b7535e70f8dfdfcc20d83888",
        "6cb9080e2b39bff2e71d86d309eb1932f57f11d99558d7ddf1950e32e521bfd1",
    ),
    "st_context.c": (
        "690cddc458c9e92772a9cf938d7032c514600c4e802b184daba1dfe6e5f97c9f",
        "ce38b5964e50cc5c7c9246032c473f471f20f9f311fd21f3a8b4e155cdefec10",
    ),
    "st_manager.c": (
        "af90fd27ea3aa59f6f63a58f2618e7c241e07857694ddc74b8ab8611f86c9286",
        "bc4f6cf5eab0775e12bfac73b89c02e89374a8bf55b0cb55026787e97e6930e8",
    ),
    "st_extensions.c": (
        "0aebe6ddfa8aa2f788ca7bd00dd896b536ddecec7862fdeeef5525759556a01f",
        "f94d8a46becb4b260fd318fa01905106587b25bbef5bfce0ed55f29aceb64a0d",
    ),
}
ST_NIR_OBJECT = Path("src/mesa/state_tracker/st_glsl_to_nir.cpp")
ST_NIR_LINKED_POSTIMAGE = "f843d4f86b11a7529549df2a8b11f2a27f16b8ffcff1a44f5393a539a89774bb"
SEPARATE_OUTPUT_PATCH = ROOT / "scripts/patches/mesa-22.3.6-separable-geometry-outputs.patch"
PRIOR_POSTIMAGES = {
    ST_NIR_OBJECT: (ST_NIR_LINKED_POSTIMAGE,),
    DEBUG_OBJECT: (COMPUTE_DEBUG_POSTIMAGE,),
    LOST_OBJECT: (DIRECT_LOST_POSTIMAGE,),
    VERSION_OBJECT: (VERSION_UNIFORM_POSTIMAGE, VERSION_VARYING_POSTIMAGE),
    STAGE_LINK_OBJECT: (STAGE_COMPONENTS_POSTIMAGE,),
    CSO_OBJECT: (CSO_GEOMETRY_POSTIMAGE, CSO_CALLBACK_POSTIMAGE),
    "st_manager.c": (GLES_MANAGER_POSTIMAGE, LEGACY_MANAGER_POSTIMAGE, ROBUST_MANAGER_POSTIMAGE),
    "st_context.c": (GLES_CONTEXT_POSTIMAGE,),
    "st_extensions.c": (GLES_EXTENSIONS_POSTIMAGE, PUBLIC_BLOCKS_POSTIMAGE, SAMPLE_SHADING_POSTIMAGE,
                        ES_SAMPLE_POSTIMAGE, OCCLUSION_QUERY_POSTIMAGE, ES_TEXTURE_FORMATS_POSTIMAGE,
                        DEPTH_CUBE_POSTIMAGE, ES_VERTEX_FEEDBACK_POSTIMAGE, ES_GPU_SHADER5_POSTIMAGE,
                        ES_CUBE_ARRAY_POSTIMAGE, ES_GEOMETRY_SHADER_POSTIMAGE,
                        ES_TESSELLATION_SHADER_POSTIMAGE, ES32_VERSION_GATES_POSTIMAGE, TESS_LIMITS_POSTIMAGE,
                        ES32_DISCOVERY_POSTIMAGE, ES32_STAGE_LIMITS_POSTIMAGE, ES32_IMAGE_SIZE_POSTIMAGE,
                        ES32_COMBINED_STORAGE_POSTIMAGE, JOINT_STAGE_POSTIMAGE, ES32_OUTPUT_POSTIMAGE,
                        JOINT_CAPACITY_POSTIMAGE, JOINT_TEXTURE_POSTIMAGE, DEFAULT_ES32_POSTIMAGE,
                        ES_UBO_ALIGNMENT_POSTIMAGE, *LEGACY_ROBUST_POSTIMAGES),
}
SINGLE_FILE_PATCHES = {
    ST_NIR_OBJECT: (
        "beefbd84f8e3d62beb487639bc8a7d1d7d9f6cb43f609a115da6fe870a78dbfa",
        "a56bfb741f60c7a4aff9a63cd7de0a7397532c439ebdb5e4465a0a1e6a7f442e",
        ROOT / "scripts/patches/mesa-22.3.6-separable-patch-stages.patch"),
    VERSION_OBJECT: (VERSION_PREIMAGE, VERSION_POSTIMAGE, VERSION_PATCH),
    NTT_OBJECT: (NTT_PREIMAGE, NTT_POSTIMAGE, NTT_PATCH),
    READPIX_OBJECT: (READPIX_PREIMAGE, READPIX_POSTIMAGE, READPIX_PATCH),
    DEBUG_OBJECT: (DEBUG_PREIMAGE, DEBUG_POSTIMAGE, DEBUG_PATCH),
    LABEL_OBJECT: (LABEL_PREIMAGE, LABEL_POSTIMAGE, LABEL_PATCH),
    STAGE_QUERY_OBJECT: (STAGE_QUERY_PREIMAGE, STAGE_QUERY_POSTIMAGE, STAGE_QUERY_PATCH),
    LOST_OBJECT: (LOST_PREIMAGE, LOST_POSTIMAGE, LOST_PATCH),
    RESET_OBJECT: (RESET_PREIMAGE, RESET_POSTIMAGE, RESET_POLL_PATCH),
    STAGE_LINK_OBJECT: (STAGE_LINK_PREIMAGE, STAGE_LINK_POSTIMAGE, STAGE_LINK_PATCH),
    VERTEX_ARRAY_OBJECT: (VERTEX_ARRAY_PREIMAGE, VERTEX_ARRAY_POSTIMAGE, VERTEX_ARRAY_PATCH),
    QUERY_OBJECT: (QUERY_PREIMAGE, QUERY_POSTIMAGE, QUERY_RETIREMENT_PATCH),
    TEXTURE_OBJECT: (TEXTURE_PREIMAGE, TEXTURE_POSTIMAGE, TEXTURE_BIND_PATCH),
    CSO_OBJECT: (CSO_PREIMAGE, CSO_POSTIMAGE, CSO_GEOMETRY_TESS_PATCH),
}
OVERLAY_SOURCES = tuple(STATE_TRACKER / name for name in SOURCES) + tuple(SINGLE_FILE_PATCHES)


def apply_patch(target, source):
    subprocess.run(["patch", "-p1", "--batch", "--fuzz=0", "--no-backup-if-mismatch"],
                   cwd=target, input=source, text=True, check=True)


def apply_gles_uniform_patch(mesa, *, overlay=None):
    mesa = mesa.resolve(strict=True)
    if (mesa / "VERSION").read_text().strip() != "22.3.6":
        raise ValueError("GL uniform limits require the pinned Mesa 22.3.6 source")
    original = {}
    pending = []
    for name, (before, after) in SOURCES.items():
        path = STATE_TRACKER / name
        data = (mesa / path).read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        if digest not in (before, after, *PRIOR_POSTIMAGES.get(name, ())):
            raise ValueError(f"unexpected Mesa source for {path}, SHA-256 {digest}")
        if digest == before:
            pending.append(str(path))
        original[path] = data

    single_file_pending = []
    for path, (before, after, patch) in SINGLE_FILE_PATCHES.items():
        data = (mesa / path).read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        if digest not in (before, after, *PRIOR_POSTIMAGES.get(path, ())):
            raise ValueError(f"unexpected Mesa source for {path}, SHA-256 {digest}")
        if digest == before:
            single_file_pending.append(patch)
        original[path] = data

    target = mesa if overlay is None else overlay.resolve()
    if overlay is not None:
        for path, data in original.items():
            destination = target / path
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_bytes(data)
    if pending:
        chunks = {part.splitlines()[0].removeprefix("--- a/"): part
                  for part in re.split(r"(?m)(?=^--- a/)", PATCH.read_text()) if part}
        selected = "".join(chunks[path] for path in pending)
        apply_patch(target, selected)
    manager = target / STATE_TRACKER / "st_manager.c"
    if hashlib.sha256(manager.read_bytes()).hexdigest() == LEGACY_MANAGER_POSTIMAGE:
        subprocess.run(["patch", "-p1", "--batch", "--reverse", "--fuzz=0", "--no-backup-if-mismatch"],
                       cwd=target, input=LEGACY_CONTEXT_PATCH.read_text(), text=True, check=True)
    if hashlib.sha256(manager.read_bytes()).hexdigest() == GLES_MANAGER_POSTIMAGE:
        apply_patch(target, ROBUST_CONTEXT_PATCH.read_text())
    if hashlib.sha256(manager.read_bytes()).hexdigest() == ROBUST_MANAGER_POSTIMAGE:
        apply_patch(target, RESET_NOTIFICATION_PATCH.read_text())
    extensions = target / STATE_TRACKER / "st_extensions.c"
    if hashlib.sha256(extensions.read_bytes()).hexdigest() in LEGACY_ROBUST_POSTIMAGES:
        extensions.write_bytes(extensions.read_bytes().replace(
            b"      extensions->ARB_robust_buffer_access_behavior = GL_TRUE;\n", b""))
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == GLES_EXTENSIONS_POSTIMAGE:
        apply_patch(target, PUBLIC_BLOCK_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == PUBLIC_BLOCKS_POSTIMAGE:
        apply_patch(target, SAMPLE_SHADING_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == SAMPLE_SHADING_POSTIMAGE:
        apply_patch(target, ES_SAMPLE_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_SAMPLE_POSTIMAGE:
        apply_patch(target, OCCLUSION_QUERY_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == OCCLUSION_QUERY_POSTIMAGE:
        apply_patch(target, ES_TEXTURE_FORMATS_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_TEXTURE_FORMATS_POSTIMAGE:
        apply_patch(target, DEPTH_CUBE_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == DEPTH_CUBE_POSTIMAGE:
        apply_patch(target, ES_VERTEX_FEEDBACK_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_VERTEX_FEEDBACK_POSTIMAGE:
        apply_patch(target, ES_GPU_SHADER5_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_GPU_SHADER5_POSTIMAGE:
        apply_patch(target, ES_CUBE_ARRAY_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_CUBE_ARRAY_POSTIMAGE:
        apply_patch(target, ES_GEOMETRY_SHADER_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_GEOMETRY_SHADER_POSTIMAGE:
        apply_patch(target, ES_TESSELLATION_SHADER_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_TESSELLATION_SHADER_POSTIMAGE:
        apply_patch(target, ES32_VERSION_GATES_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_VERSION_GATES_POSTIMAGE:
        apply_patch(target, TESS_LIMITS_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == TESS_LIMITS_POSTIMAGE:
        apply_patch(target, ES32_DISCOVERY_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_DISCOVERY_POSTIMAGE:
        apply_patch(target, ES32_STAGE_LIMITS_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_STAGE_LIMITS_POSTIMAGE:
        apply_patch(target, ES32_IMAGE_SIZE_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_IMAGE_SIZE_POSTIMAGE:
        apply_patch(target, ES32_COMBINED_STORAGE_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_COMBINED_STORAGE_POSTIMAGE:
        apply_patch(target, JOINT_STAGE_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == JOINT_STAGE_POSTIMAGE:
        apply_patch(target, ES32_OUTPUT_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_OUTPUT_POSTIMAGE:
        apply_patch(target, JOINT_CAPACITY_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == JOINT_CAPACITY_POSTIMAGE:
        apply_patch(target, JOINT_TEXTURE_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == JOINT_TEXTURE_POSTIMAGE:
        apply_patch(target, DEFAULT_ES32_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == DEFAULT_ES32_POSTIMAGE:
        apply_patch(target, ES_UBO_ALIGNMENT_PATCH.read_text())
    if hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_UBO_ALIGNMENT_POSTIMAGE:
        apply_patch(target, ES_EXTENSION_GATES_PATCH.read_text())
    context = target / STATE_TRACKER / "st_context.c"
    if hashlib.sha256(context.read_bytes()).hexdigest() == GLES_CONTEXT_POSTIMAGE:
        apply_patch(target, CONTEXT_SAMPLE_SHADING_PATCH.read_text())
    for patch in single_file_pending:
        apply_patch(target, patch.read_text())
    if hashlib.sha256((target / ST_NIR_OBJECT).read_bytes()).hexdigest() == ST_NIR_LINKED_POSTIMAGE:
        apply_patch(target, SEPARATE_OUTPUT_PATCH.read_text())
    if hashlib.sha256((target / DEBUG_OBJECT).read_bytes()).hexdigest() == COMPUTE_DEBUG_POSTIMAGE:
        apply_patch(target, DRAW_DEBUG_PATCH.read_text())
    if hashlib.sha256((target / VERSION_OBJECT).read_bytes()).hexdigest() == VERSION_UNIFORM_POSTIMAGE:
        apply_patch(target, VARYING_PATCH.read_text())
    if hashlib.sha256((target / VERSION_OBJECT).read_bytes()).hexdigest() == VERSION_VARYING_POSTIMAGE:
        apply_patch(target, FRAMEBUFFER_PATCH.read_text())
    if hashlib.sha256((target / LOST_OBJECT).read_bytes()).hexdigest() == DIRECT_LOST_POSTIMAGE:
        apply_patch(target, GLTHREAD_RESET_PATCH.read_text())
    if hashlib.sha256((target / STAGE_LINK_OBJECT).read_bytes()).hexdigest() == STAGE_COMPONENTS_POSTIMAGE:
        apply_patch(target, OUTPUT_LINK_PATCH.read_text())
    if hashlib.sha256((target / CSO_OBJECT).read_bytes()).hexdigest() == CSO_GEOMETRY_POSTIMAGE:
        apply_patch(target, CSO_CALLBACK_PATCH.read_text())
    if hashlib.sha256((target / CSO_OBJECT).read_bytes()).hexdigest() == CSO_CALLBACK_POSTIMAGE:
        apply_patch(target, CSO_JOINT_STAGE_PATCH.read_text())
    for path, (_, after, _) in SINGLE_FILE_PATCHES.items():
        if hashlib.sha256((target / path).read_bytes()).hexdigest() != after:
            raise ValueError(f"Mesa postimage differs for {path}")
    for name, (_, after) in SOURCES.items():
        path = target / STATE_TRACKER / name
        if hashlib.sha256(path.read_bytes()).hexdigest() != after:
            raise ValueError(f"Mesa GL uniform postimage differs for {path}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mesa", type=Path, required=True)
    try:
        apply_gles_uniform_patch(parser.parse_args().mesa)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error)) from error
    print("Mesa GL compiler and capability patches: exact postimages")
