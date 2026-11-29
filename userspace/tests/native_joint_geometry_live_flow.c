#define _POSIX_C_SOURCE 200809L
#include "../../scripts/native_joint_geometry_live_kernel.c"

static void geometry_record(struct native_kernel_session *session, unsigned index, FILE *layout)
{
    struct joint_geometry_drm_inputs inputs;
    const u32 code = test_gem(session, 4096).handle;
    const u32 defaults = test_gem(session, 4096).handle;
    word(original_handle(session, code)->gem.vaddr, 0, 0x30500073);
    word(original_handle(session, defaults)->gem.vaddr, 4, 0x11223344u + index * 0x10001u);
    joint_geometry_drm_inputs_init(session, &inputs, index, code, defaults);
    live_require(!native_kernel_submit_joint_geometry(session, &inputs.source, NULL, NULL),
                 "synthetic geometry submit");
    const struct opengpu_native_frame_resource *image = NULL;
    for (unsigned i = 0; i < inputs.base.encoded.resource_count; ++i) {
        const struct opengpu_native_frame_resource *resource = &inputs.base.encoded.resources[i];
        if (resource->role == OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE && !resource->index &&
            (resource->access & OPENGPU_NATIVE_FRAME_RESOURCE_WRITE))
            image = resource;
    }
    live_require(image != NULL, "synthetic frame image");
    u64 physical, allocation;
    live_require(!native_kernel_original_physical(session, image->gem_handle, &physical, &allocation),
                 "synthetic image physical allocation");
    fprintf(layout, "%s{\"record\":%u,\"domain\":%u,\"pass\":8,\"generation\":9,"
        "\"allocation\":%llu,\"allocationBytes\":%llu,\"imageOffset\":%llu,\"imageBytes\":%llu}",
        index ? "," : "", index, index, (unsigned long long)physical,
        (unsigned long long)allocation, (unsigned long long)image->offset,
        (unsigned long long)image->bytes);
}

int main(int argc, char **argv)
{
    const bool optional_preflight = argc == 4 && !strcmp(argv[3], "--cpu-preflight");
    const bool profile_preflight = argc == 3 && !strcmp(argv[1], "--cpu-preflight");
    const bool cpu_preflight = optional_preflight || profile_preflight;
    live_require(argc == 3 || optional_preflight,
                 "usage: native-joint-geometry PROFILE_BIN SESSION_DIR [--cpu-preflight]");
    live_set_directory(argv[2]);
    struct native_kernel_profile *profile = joint_geometry_live_profile(cpu_preflight ? NULL : argv[1]);
    live_require(profile != NULL, "synthetic geometry profile");
    struct native_kernel_session *session = native_kernel_session_create_profile(7, profile);
    live_require(session != NULL, "synthetic geometry session");
    test_next_handle = 0;
    char path[4096], *temporary = NULL;
    live_path(path, "original-inputs.json");
    FILE *layout = native_mmio_file(path, &temporary);
    live_require(layout != NULL, "synthetic inputs open");
    fprintf(layout, "{\"context\":%u,\"cpuPreflight\":%s,\"records\":[", session->context.id,
            cpu_preflight ? "true" : "false");
    for (unsigned i = 0; i < JOINT_GEOMETRY_LIVE_RECORDS; ++i)
        geometry_record(session, i, layout);
    fputs("]}\n", layout);
    live_require(!native_mmio_close(layout, path, temporary), "synthetic inputs publication");
    joint_geometry_live_export(session, argv[2]);
    joint_geometry_live_run(session, JOINT_GEOMETRY_LIVE_RECORDS, cpu_preflight);
    live_require(!native_kernel_session_destroy(session) && !live_allocations && !fixture_buffers,
                 "synthetic geometry acknowledged session cleanup");
    native_kernel_profile_destroy(profile);
    puts("SYNTHETIC_PRIVATE_GEOMETRY_DUT_CLEANUP records=3 domains=isoline,triangle,quad "
         "originalMesa=false held=retired resetCount=1");
    return 0;
}
