#define OPENGPU_NATIVE_MMIO 1
#define OPENGPU_NATIVE_PROFILE_STORAGE_WORDS 121
#ifdef OPENGPU_MESA_JOINT_GEOMETRY
#define OPENGPU_NATIVE_CAPTURE_MAGIC "OGCAP002"
#define OPENGPU_NATIVE_CAPTURE_DISCOVERY_WORDS 117
#define OPENGPU_NATIVE_CAPTURE_WORD(session,index) native_kernel_sample_profile_word((session)->profile,index)
#endif
#define OPENGPU_NATIVE_FIXTURE_SYNC_SLOTS 512
#define OPENGPU_NATIVE_MMIO_REAL_FEEDBACK 1
struct native_mmio_state;
struct opengpu_device;
static void live_feedback_control_ack(struct native_mmio_state *);
static void live_feedback_geometry_ack(struct opengpu_device *);
static void live_feedback_control_irq(struct opengpu_device *);
static void live_visibility_stage_peer(struct native_mmio_state *);
#define OPENGPU_NATIVE_MMIO_VISIBILITY_TEST_PEER(m) live_visibility_stage_peer(m)
#define OPENGPU_NATIVE_MMIO_FEEDBACK_TEST_PEER(m) live_feedback_control_ack(m)
#define OPENGPU_NATIVE_MMIO_FEEDBACK_DRAW_TEST_PEER(gpu) live_feedback_geometry_ack(gpu)
#define OPENGPU_NATIVE_MMIO_CONTROL_IRQ_TEST_PEER(gpu) live_feedback_control_irq(gpu)
#define OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN unused_joint_geometry_submit_corpus
#include "../driver/tests/opengpu_native_submit_fixture.c"
#undef OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN
#include "native_sample_live_transport.h"
#include "../driver/opengpu_visibility_query_features.h"
#include "../driver/opengpu_raster_capabilities.h"
#include "native_mmio_visibility_command_under_test.inc"
#define opengpu_hw_fence_wait native_mmio_fence_wait
#include "native_mmio_visibility_submit_under_test.inc"
#undef opengpu_hw_fence_wait

static void live_visibility_stage_peer(struct native_mmio_state *mmio)
{
    /* Control-side staging only. The device must replay the writes and
     * supply the actual count and retirement before cleanup is authorized. */
    const u32 opcode = mmio->regs[GPU_REG_UCMD_OPCODE / 4];
    mmio->regs[GPU_REG_UCMD_STATUS / 4] = GPU_UCMD_STATUS_COMPLETION | GPU_UCMD_STATUS_VM_BUSY;
    mmio->regs[GPU_REG_UCMD_COMPLETION / 4] = mmio->regs[GPU_REG_UCMD_ID / 4] |
        ((opcode & 7u) << 8) | (1u << OPENGPU_QUERY_OPCODE_HIGH_BIT) | (1u << 15);
    mmio->regs[GPU_REG_UCMD_COMPLETION_BYTES_LO / 4] = opcode == GPU_UCMD_OP_QUERY_END ? 3 : 0;
    mmio->regs[GPU_REG_UCMD_COMPLETION_BYTES_HI / 4] = 0;
}

#include "native_joint_geometry_live_bridge.h"
#ifdef OPENGPU_MESA_JOINT_GEOMETRY
#include "../userspace/opengpu_native_sample_graphics.h"
#endif
#include "../driver/opengpu_texture_image_binding_abi.h"
#include "../driver/opengpu_texture_image_level_abi.h"
#include "../driver/opengpu_texture_sampler_abi.h"
#include "../driver/opengpu_native_preflight_features.h"

static struct {
    struct native_kernel_record *record;
    unsigned phase, completed;
    dma_addr_t frontier;
} live_feedback;

static void live_prepare_continuation(struct native_kernel_session *s, const char *directory, unsigned index);

#ifdef OPENGPU_MESA_JOINT_GEOMETRY
static void live_publish_append(struct native_kernel_session *s, dma_addr_t frontier,
    const char *uploads, const char *mappings);
static dma_addr_t sample_draw_frontier;

int native_sample_preflight_profile(const char *path, struct opengpu_native_sample_runtime *runtime,
    struct native_kernel_profile **joint)
{
    struct opengpu_native_sample_word words[OPENGPU_NATIVE_SAMPLE_OBSERVATIONS];
    FILE *profile = fopen(path, "rb");
    if (!profile)
        return -errno;
    struct native_kernel_profile *shared = NULL;
    char magic[8];
    live_require(fread(magic, 1, sizeof(magic), profile) == sizeof(magic), "sample discovery magic");
    if (!memcmp(magic, "OGNP0004", sizeof(magic))) {
        live_require(!fclose(profile), "shared sample discovery close");
        shared = joint_geometry_live_profile(path, OPENGPU_JOINT_GEOMETRY_PROFILE_CHECKED_TEXTURE_VERSION,
            false, true, false);
        live_require(shared->word_count == OPENGPU_NATIVE_SAMPLE_OBSERVATIONS + OPENGPU_JOINT_GEOMETRY_PROFILE_WORDS,
            "shared discovery requires both sample and joint geometry observations");
        for (unsigned i = 0; i < OPENGPU_NATIVE_SAMPLE_OBSERVATIONS; ++i) {
            const struct native_kernel_profile_word word = native_kernel_sample_profile_word(shared, i);
            words[i] = (struct opengpu_native_sample_word){word.address, word.value};
        }
    } else {
        live_require(!memcmp(magic, "OGNP0002", sizeof(magic)), "sample discovery magic");
        live_require(live_u32(profile) == OPENGPU_NATIVE_SAMPLE_DISCOVERY_WORDS, "sample discovery count");
        for (unsigned i = 0; i < OPENGPU_NATIVE_SAMPLE_OBSERVATIONS; ++i) {
            if (i == OPENGPU_NATIVE_SAMPLE_DISCOVERY_WORDS)
                live_require(live_u32(profile) == OPENGPU_NATIVE_SAMPLE_AUXILIARY_WORDS, "sample auxiliary count");
            words[i].address = live_u32(profile);
            words[i].value = live_u32(profile);
        }
        live_end(profile);
    }
    int error = opengpu_native_sample_runtime_decode(words, OPENGPU_NATIVE_SAMPLE_OBSERVATIONS, runtime);
    if (error) {
        native_kernel_profile_destroy(shared);
        return error;
    }
    *joint = shared;
    return 0;
}

struct native_kernel_session *native_sample_preflight_session(unsigned context,
    const struct opengpu_native_sample_runtime *runtime)
{
    if (opengpu_native_sample_runtime_validate(runtime))
        return NULL;
    struct native_kernel_session *session = native_kernel_session_create(context);
    if (session) {
        session->profile = calloc(1, sizeof(*session->profile));
        if (!session->profile) {
            native_kernel_session_destroy(session);
            return NULL;
        }
        for (unsigned i = 0; i < OPENGPU_NATIVE_SAMPLE_OBSERVATIONS; ++i) {
            session->profile->words[i] = (struct native_kernel_profile_word){
                runtime->observed[i].address, runtime->observed[i].value,
            };
        }
        session->profile->word_count = OPENGPU_NATIVE_SAMPLE_OBSERVATIONS;
        session->profile->capabilities = runtime->capabilities;
        session->gpu.hw.capabilities = runtime->capabilities;
        session->gpu.hw.compute_resource_flags = native_profile_read(session->profile, OPENGPU_COMPUTE_RESOURCE_REG_FLAGS);
        session->gpu.hw.native_sources = runtime->limits;
        session->gpu.hw.native_layered_transport = true;
        session->gpu.hw.native_sample_transport = true;
    }
    return session;
}

static void sample_original_allocation(FILE *f, struct native_kernel_session *session, unsigned handle)
{
    uint64_t physical, bytes;
    live_require(!native_kernel_original_physical(session, handle, &physical, &bytes), "missing original sample GEM");
    fprintf(f, "{\"physical\":%llu,\"bytes\":%llu}", (unsigned long long)physical, (unsigned long long)bytes);
}

static void publish_sample_inputs(struct native_kernel_session *session, unsigned index,
    FILE *f, const char *path, char *temporary)
{
    struct opengpu_sched_job *job = native_record(session, index);
    live_require(job && job->native_owner, "missing protected sample job");
    live_maps_json(f, session, job->native_owner);
    fputs("}\n", f);
    live_require(!native_mmio_close(f, path, temporary), "sample input publication");
}

static void start_sample_pair(struct native_kernel_session *session)
{
    live_sample_export(session);
    sample_draw_frontier = next_dma;
    live_sample_capture(session, 0);
    live_sample_ready();
    live_sample_observe(session, 0);
}

static void publish_sample_resolve(struct native_kernel_session *session, unsigned index,
    unsigned source_handle, unsigned destination_handle, const char *name)
{
    char path[4096], *temporary;
    live_path(path, name);
    FILE *f = native_mmio_file(path, &temporary);
    live_require(f != NULL, "resolve input publication");
    fputs("{\"source\":", f);
    sample_original_allocation(f, session, source_handle);
    fputs(",\"destination\":", f);
    sample_original_allocation(f, session, destination_handle);
    publish_sample_inputs(session, index, f, path, temporary);
}

void native_sample_resolve_live(struct native_kernel_session *session, const char *directory,
    unsigned source, unsigned destination, bool continued)
{
    live_set_directory(directory);
    publish_sample_resolve(session, 0, source, destination,
                           continued ? "first-resolve-inputs.json" : "resolve-inputs.json");
    if (continued)
        start_sample_pair(session);
    else
        live_run_record(session);
}

/* Recycle the public handle after the ioctl, before run_job. The submitted
 * read fence and PTEs must still name the previous GEM until cleanup. */
void native_sample_recycle_resolve(struct native_kernel_session *s, const char *directory,
    unsigned source, unsigned destination)
{
    struct native_original *old = original_handle(s, source);
    struct native_kernel_record *record = native_session_record(s, 0);
    live_require(record && record->job && s->count == 1 && !record->captured &&
        old && !old->visible && old->refs == 1 && old->resv.read && !old->resv.write &&
        !dma_fence_is_signaled(old->resv.read), "missing pending read of original resolve source");
    const size_t size = old->gem.base.size;
    const u64 physical = old->gem.dma_addr;
    live_require(native_kernel_original_close(s, source) == -ENOENT, "duplicate resolve source close");
    u8 *data = native_kernel_original_allocate(s, source, size);
    struct native_original *fresh = original_handle(s, source);
    live_require(data && fresh != old && fresh->visible && fresh->refs == 1 &&
        fresh->gem.dma_addr != physical && !fresh->resv.read && !fresh->resv.write,
        "replacement resolve source inherited an allocation or fence");
    memset(data, 0x3c, size);
    if (directory) {
        live_set_directory(directory);
        char path[4096], *temporary;
        live_path(path, "resolve-inputs.json");
        FILE *f = native_mmio_file(path, &temporary);
        live_require(f != NULL, "reused resolve input publication");
        fprintf(f, "{\"source\":{\"physical\":%llu,\"bytes\":%zu},\"replacement\":",
                (unsigned long long)physical, size);
        sample_original_allocation(f, s, source);
        fputs(",\"destination\":", f);
        sample_original_allocation(f, s, destination);
        publish_sample_inputs(s, 0, f, path, temporary);
        live_sample_export(s);
        live_sample_capture(s, 0);
        live_require(native_kernel_finish_observed(s, 0) == -EINVAL &&
            native_kernel_begin_cleanup(s, live_directory) == -EBUSY && old->refs == 1,
            "cleanup accepted before resolve retirement");
        live_sample_ready();
        live_sample_observe(s, 0);
        live_require(native_kernel_observe_retired(s, 0, &record->observed) == -EINVAL &&
            native_kernel_finish_observed(s, 0) == -EBUSY && old->refs == 1 &&
            dma_fence_is_signaled(old->resv.read), "duplicate retirement or premature source release");
        live_sample_finish(s, 1);
    } else {
        live_require(!native_kernel_retire(s, 0, 0), "modeled resolve retirement");
    }
    live_require(!old->refs && !old->gem.vaddr && fresh->refs == 1 && fresh->visible &&
        !fresh->resv.read && !fresh->resv.write, "wrong resolve source released");
    for (size_t i = 0; i < size; ++i)
        live_require(data[i] == 0x3c, "replacement GEM changed");
    live_require(!native_kernel_original_close(s, source) && !fresh->refs, "replacement close");
}

static void sample_live_program(FILE *layout, struct native_kernel_session *session,
    const struct drm_opengpu_native_program_view *program, const char *name)
{
    struct native_original *original = original_handle(session, program->handle);
    live_require(original && program->bytes && program->offset <= original->backing.size &&
        program->bytes <= original->backing.size - program->offset, "missing original sample program view");
    char path[4096], *temporary;
    live_path(path, name);
    FILE *f = native_mmio_file(path, &temporary);
    live_require(f && fwrite((const u8 *)original->gem.vaddr + program->offset, 1, program->bytes, f) == program->bytes,
        "original sample program publication");
    live_require(!native_mmio_close(f, path, temporary), "original sample program publication");
    fputs("{\"allocation\":", layout);
    sample_original_allocation(layout, session, program->handle);
    fprintf(layout, ",\"offset\":%llu,\"codeBytes\":%u,\"entry\":%u}",
        (unsigned long long)program->offset, program->bytes, program->entry_offset);
}

static void sample_buffer_view(FILE *, struct native_kernel_session *,
    const struct drm_opengpu_compute_uniform_view *);

void native_sample_draw_live(struct native_kernel_session *session, const char *directory,
    const struct drm_opengpu_native_draw_plan *plan, const unsigned colors[2], unsigned depth, unsigned index)
{
    live_set_directory(directory);
    if (index)
        live_prepare_continuation(session, directory, index);
    char path[4096], *temporary;
    live_path(path, "draw-inputs.json");
    FILE *f = native_mmio_file(path, &temporary);
    live_require(f != NULL, "draw input publication");
    fputs("{\"programs\":[", f);
    sample_live_program(f, session, &plan->vertex_program, "original-vs.words");
    fputc(',', f);
    sample_live_program(f, session, &plan->fragment_program, "original-fs.words");
    fputs("],\"vertex\":", f);
    sample_original_allocation(f, session, plan->bindings[0].handle);
    fputs(",\"indices\":", f);
    sample_original_allocation(f, session, plan->indices.handle);
    fputs(",\"images\":[", f);
    for (unsigned i = 0; i < 2; ++i) {
        if (colors[i])
            sample_original_allocation(f, session, colors[i]);
        else
            fputs("null", f);
        fputc(',', f);
    }
    if (depth)
        sample_original_allocation(f, session, depth);
    else
        fputs("null", f);
    fputc(']', f);
    if (plan->fragment_uniforms.defaults.handle) {
        fputs(",\"fragmentDefault\":", f);
        sample_buffer_view(f, session, &plan->fragment_uniforms.defaults);
    }
    publish_sample_inputs(session, index, f, path, temporary);
    if (!index) {
        live_run_record(session);
        return;
    }
    live_sample_capture(session, index);
    live_sample_observe(session, index);
    joint_geometry_live_finish(session, index + 1);
}

static void sample_buffer_view(FILE *f, struct native_kernel_session *session,
    const struct drm_opengpu_compute_uniform_view *view)
{
    if (!view->handle) {
        fputs("null", f);
        return;
    }
    fputs("{\"allocation\":", f);
    sample_original_allocation(f, session, view->handle);
    fprintf(f, ",\"offset\":%llu,\"bytes\":%u}", (unsigned long long)view->offset, view->bytes);
}

static void sample_gl_readback(struct native_kernel_session *session, const unsigned *images, unsigned count)
{
    /* The simulator has private RAM. Restore verified device bytes into
     * the original GEM before Mesa maps it for glReadPixels. */
    FILE *f = live_wait("gl-vertex-readback.bin");
    live_magic(f, "OGGLRB01");
    for (unsigned i = 0; i < count; ++i) {
        struct native_original *original = original_handle(session, images[i]);
        live_require(original && original->gem.vaddr, "original GL renderbuffer");
        const u32 physical_low = live_u32(f);
        const u64 physical = physical_low | (u64)live_u32(f) << 32;
        const u32 bytes_low = live_u32(f);
        const u64 bytes = bytes_low | (u64)live_u32(f) << 32;
        const size_t size = original->backing.size;
        live_require(physical == original->backing.dma && bytes == size,
                     "GL readback does not name the original renderbuffer");
        live_require(fread(original->gem.vaddr, 1, size, f) == size, "truncated GL renderbuffer readback");
    }
    live_end(f);
}

void native_sample_gl_resolve_live(struct native_kernel_session *session, const char *directory,
    unsigned source, unsigned destination)
{
    const struct native_kernel_record *draw = native_session_record(session, 0);
    live_require(sample_draw_frontier && session->record_count == 2 && draw && draw->verified && !draw->freed,
                 "GL resolve requires its original retired draw owner");
    live_set_directory(directory);
    live_publish_append(session, sample_draw_frontier, "record-1.append.memory", "record-1.append.ptes");
    publish_sample_resolve(session, 1, source, destination, "resolve-inputs.json");
    live_sample_capture(session, 1);
    live_sample_observe(session, 1);
    live_sample_finish(session, 2);
    sample_gl_readback(session, &destination, 1);
}

static void publish_gl_buffer_views(struct native_kernel_session *session, const char *name,
    const struct drm_opengpu_compute_uniform_view *views, unsigned count, const unsigned *bindings)
{
    char path[4096], *temporary;
    live_path(path, name);
    FILE *file = native_mmio_file(path, &temporary);
    live_require(file != NULL, "GL fragment view publication");
    if (bindings)
        fprintf(file, "{\"bindings\":[%u,%u,%u,%u],\"views\":",
                bindings[0], bindings[1], bindings[2], bindings[3]);
    fputc('[', file);
    for (unsigned i = 0; i < count; ++i) {
        if (i)
            fputc(',', file);
        sample_buffer_view(file, session, &views[i]);
    }
    fputs(bindings ? "]}\n" : "]\n", file);
    live_require(!native_mmio_close(file, path, temporary), "GL fragment view publication");
}

void native_sample_gl_textures_live(struct native_kernel_session *session, const char *directory,
    const struct drm_opengpu_compute_uniform_view *views, unsigned count)
{
    live_set_directory(directory);
    publish_gl_buffer_views(session, "gl-fragment-textures.json", views, count, NULL);
}

static void publish_sample_gl_draw(struct native_kernel_session *session, unsigned index,
    const struct drm_opengpu_native_draw_plan *plan, unsigned bindings, const unsigned *colors, unsigned count,
    const struct drm_opengpu_compute_uniform_view *texture, const char *texture_key)
{
    char path[4096], *temporary;
    live_path(path, index ? "second-draw-inputs.json" : "gl-vertex-inputs.json");
    FILE *f = native_mmio_file(path, &temporary);
    live_require(f != NULL, "GL vertex input publication");
    live_require(bindings <= OPENGPU_NATIVE_VERTEX_BINDINGS, "GL vertex binding count");
    fputs("{\"programs\":[", f);
    sample_live_program(f, session, &plan->vertex_program, index ? "second-vs.words" : "original-vs.words");
    fputc(',', f);
    sample_live_program(f, session, &plan->fragment_program, index ? "second-fs.words" : "original-fs.words");
    fputs("],\"bindings\":[", f);
    for (unsigned i = 0; i < bindings; i++) {
        if (i)
            fputc(',', f);
        sample_original_allocation(f, session, plan->bindings[i].handle);
    }
    fputs("],\"colors\":[", f);
    for (unsigned i = 0; i < count; ++i) {
        if (i)
            fputc(',', f);
        sample_original_allocation(f, session, colors[i]);
    }
    fputc(']', f);
    if (plan->indices.handle) {
        fputs(",\"indexView\":", f);
        sample_buffer_view(f, session, &plan->indices);
    }
    const struct drm_opengpu_native_uniform_stage *uniforms[] = {
        &plan->vertex_uniforms, &plan->fragment_uniforms,
    };
    if (uniforms[0]->defaults.handle || uniforms[1]->defaults.handle) {
        fputs(",\"defaults\":[", f);
        for (unsigned s = 0; s < 2; s++) {
            if (s)
                fputc(',', f);
            sample_buffer_view(f, session, &uniforms[s]->defaults);
        }
        fputc(']', f);
    }
    if (uniforms[0]->active_mask || uniforms[1]->active_mask) {
        fputs(",\"uniformBlocks\":[", f);
        for (unsigned s = 0; s < 2; s++) {
            fputs(s ? ",[" : "[", f);
            for (unsigned i = 0; i < OPENGPU_NATIVE_UNIFORM_BLOCKS; i++) {
                if (i)
                    fputc(',', f);
                sample_buffer_view(f, session, &uniforms[s]->blocks[i]);
            }
            fputc(']', f);
        }
        fputc(']', f);
    }
    if (texture) {
        live_require(texture_key != NULL, "missing original texture key");
        fprintf(f, ",\"%s\":", texture_key);
        sample_buffer_view(f, session, texture);
    }
    publish_sample_inputs(session, index, f, path, temporary);
}

struct live_visibility_page {
    struct opengpu_buffer backing;
    struct opengpu_snapshot_lease lease;
};

static void live_visibility_release(struct native_kernel_session *session, void *opaque)
{
    struct live_visibility_page *page = opaque;
    struct opengpu_device *gpu = &session->gpu;
    live_require(!opengpu_mmu_snapshot_unmap(gpu, &page->lease), "visibility result page unmap");
    mutex_lock(&gpu->hw.submit_lock);
    live_require(!opengpu_mmu_snapshot_release_locked(gpu, &page->lease), "visibility result page lease release");
    mutex_unlock(&gpu->hw.submit_lock);
    opengpu_buffer_free(gpu, &page->backing);
}

static uint64_t live_visibility_draw(struct native_kernel_session *session)
{
    struct live_visibility_page page = {0};
    struct opengpu_device *gpu = &session->gpu;
    struct opengpu_vm *vm = &session->context.vm;
    struct native_mmio_state *mmio = native_mmio_state(gpu);
    dma_addr_t address;
    live_require(opengpu_read_visibility_query_features(true, gpu->hw.capabilities, sizeof(mmio->regs),
        session->profile, native_profile_read, &gpu->hw.native_visibility_features) &&
        (gpu->hw.native_visibility_features & OPENGPU_QUERY_COUNTED), "checked counted visibility profile");
    live_require(!opengpu_buffer_alloc(gpu, &page.backing, OPENGPU_MMU_PAGE_SIZE), "visibility result page allocation");
    memset(page.backing.cpu, 0xa5, OPENGPU_MMU_PAGE_SIZE);
    mutex_lock(&gpu->hw.submit_lock);
    live_require(!opengpu_mmu_feedback_acquire_locked(gpu, &page.lease, vm, page.backing.dma), "visibility page lease");
    mutex_unlock(&gpu->hw.submit_lock);
    live_require(!opengpu_mmu_vm_map_feedback_anywhere(gpu, vm, page.backing.dma, &address), "visibility page mapping");

    const struct opengpu_visibility_command command = {
        .address = address, .context = session->context.id, .cookie = 1,
        .target = OPENGPU_VISIBILITY_QUERY_SAMPLES_PASSED,
    };
    bool staged;
    u32 root, final_root;
    size_t first = mmio->start;
    mutex_lock(&gpu->hw.submit_lock);
    opengpu_hw_enable_irqs(gpu);
    live_require(!opengpu_hw_visibility_query_locked(gpu, vm, &command, GPU_UCMD_OP_QUERY_BEGIN,
        &staged, &root) && staged, "visibility begin staging");
    opengpu_reg_write(gpu, GPU_REG_IRQ, GPU_IRQ_ENABLE | GPU_IRQ_PENDING);
    const size_t after_begin = mmio->count;
    live_require(!opengpu_hw_visibility_query_locked(gpu, vm, &command, GPU_UCMD_OP_QUERY_END,
        &staged, &final_root) && staged && final_root == root, "visibility end staging");
    opengpu_reg_write(gpu, GPU_REG_IRQ, GPU_IRQ_ENABLE | GPU_IRQ_PENDING);
    mutex_unlock(&gpu->hw.submit_lock);

    char path[4096], *temporary;
    live_path(path, "visibility.actions");
    FILE *wire = native_mmio_file(path, &temporary);
    live_require(wire && fwrite("OGVQDRW1", 1, 8, wire) == 8, "visibility action trace");
    live_require(!native_mmio_le(wire, page.backing.dma, 8) && !native_mmio_le(wire, root, 4) &&
        !native_mmio_le(wire, command.context, 4) && !native_mmio_le(wire, command.cookie, 4) &&
        !native_mmio_le(wire, after_begin - first, 4) &&
        !native_mmio_le(wire, mmio->count - after_begin, 4) &&
        !native_mmio_actions(wire, mmio, first) && !native_mmio_close(wire, path, temporary),
        "visibility action trace publication");
    mmio->start = mmio->count;

    live_sample_export(session);
    live_sample_capture(session, 0);
    live_sample_ready();
    live_sample_observe(session, 0);

    FILE *receipt = live_wait("visibility.result");
    live_magic(receipt, "OGVQRES1");
    uint32_t record[OPENGPU_QUERY_RECORD_WORDS];
    for (unsigned i = 0; i < OPENGPU_QUERY_RECORD_WORDS; ++i)
        record[i] = live_u32(receipt);
    live_end(receipt);
    live_require(record[OPENGPU_QUERY_MAGIC_WORD] == OPENGPU_QUERY_COUNTED_RECORD_MAGIC &&
        record[OPENGPU_QUERY_BYTES_WORD] == OPENGPU_QUERY_RECORD_BYTES &&
        record[OPENGPU_QUERY_CONTEXT_WORD] == command.context &&
        record[OPENGPU_QUERY_COOKIE_WORD] == command.cookie &&
        record[OPENGPU_QUERY_FLAGS_WORD] == OPENGPU_QUERY_RECORD_AVAILABLE &&
        record[OPENGPU_QUERY_COUNTED_ROOT_WORD] == root, "device visibility record identity");
    for (unsigned i = OPENGPU_QUERY_COUNTED_ROOT_WORD + 1; i < OPENGPU_QUERY_RECORD_WORDS; ++i)
        live_require(!record[i], "device visibility record reserved words");
    const uint64_t count = record[OPENGPU_QUERY_VALUE_WORD] |
        ((uint64_t)record[OPENGPU_QUERY_COUNTED_COUNT_HI_WORD] << 32);
    live_sample_finish_with_cleanup(session, 1, live_visibility_release, &page);
    return count;
}

uint64_t native_sample_gl_visibility_live(struct native_kernel_session *session, const char *directory,
    const struct drm_opengpu_native_draw_plan *plan)
{
    live_set_directory(directory);
    publish_sample_gl_draw(session, 0, plan, 1, NULL, 0, NULL, NULL);
    return live_visibility_draw(session);
}

void native_sample_gl_vertex_live(struct native_kernel_session *session, const char *directory,
    const struct drm_opengpu_native_draw_plan *plan, unsigned bindings, const unsigned *colors, unsigned count,
    bool continued)
{
    live_set_directory(directory);
    publish_sample_gl_draw(session, 0, plan, bindings, colors, count, NULL, NULL);
    if (continued) {
        start_sample_pair(session);
        return;
    }
    live_run_record(session);
    sample_gl_readback(session, colors, count);
}

void native_sample_gl_images_live(struct native_kernel_session *session, const char *directory,
    const struct drm_opengpu_native_draw_plan *plan, const unsigned *colors,
    const struct drm_opengpu_compute_uniform_view views[4], const struct drm_opengpu_compute_uniform_view *storage)
{
    const unsigned count = storage ? 4 : 1;
    live_set_directory(directory);
    publish_gl_buffer_views(session, "gl-fragment-images.json", views, 4, NULL);
    if (storage)
        publish_gl_buffer_views(session, "gl-fragment-storage.json", storage, 4, NULL);
    publish_sample_gl_draw(session, 0, plan, 1, colors, count, NULL, NULL);
    live_run_record(session);
    unsigned handles[12];
    memcpy(handles, colors, count * sizeof(unsigned));
    for (unsigned i = 0; i < 4; ++i) handles[count+i] = views[i].handle;
    if (storage)
        for (unsigned i = 0; i < 4; ++i) handles[count+4+i] = storage[i].handle;
    sample_gl_readback(session, handles, count + (storage ? 8 : 4));
}

void native_sample_gl_buffers_live(struct native_kernel_session *session, const char *directory,
    const struct drm_opengpu_native_draw_plan *plan, unsigned color,
    const struct drm_opengpu_native_fragment_buffers *buffers, const unsigned bindings[4])
{
    const struct drm_opengpu_compute_uniform_view views[] = {
        buffers->storage[0], buffers->storage[1], buffers->storage[2], buffers->storage[3], buffers->counter,
    };
    const unsigned handles[] = {color, views[0].handle, views[1].handle, views[2].handle,
                                views[3].handle, views[4].handle};
    live_set_directory(directory);
    publish_gl_buffer_views(session, "gl-fragment-buffers.json", views, 5, bindings);
    publish_sample_gl_draw(session, 0, plan, 1, &color, 1, NULL, NULL);
    live_run_record(session);
    sample_gl_readback(session, handles, 6);
}

void native_sample_gl_continue_draw_live(struct native_kernel_session *session, const char *directory,
    const struct drm_opengpu_native_draw_plan *plan, const struct drm_opengpu_compute_uniform_view *texture,
    const char *texture_key, const unsigned *colors, unsigned count)
{
    const struct native_kernel_record *draw = native_session_record(session, 0);
    live_require(sample_draw_frontier && session->record_count == 2 && draw && draw->verified && !draw->freed,
                 "second GL draw requires its original retired draw owner");
    live_set_directory(directory);
    live_publish_append(session, sample_draw_frontier, "record-1.append.memory", "record-1.append.ptes");
    publish_sample_gl_draw(session, 1, plan, 1, colors, count, texture, texture_key);
    live_sample_capture(session, 1);
    live_sample_observe(session, 1);
    live_sample_finish(session, 2);
    sample_gl_readback(session, colors, count);
}

#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
#include "opengpu_compute_host_fixture.h"

static struct compute_host_session *open_rendered_compute(const char *path, bool publish)
{
    FILE *f = fopen(path, "rb");
    live_require(f != NULL, "compute discovery open");
    live_magic(f, "OGCP0003");
    struct compute_host_profile_word words[122], sample[OPENGPU_PARAM_NATIVE_SAMPLE_WORDS];
    uint32_t gather[OPENGPU_NATIVE_BINNED_TEXTURE_CAPABILITY_WORDS +
                    OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_WORDS];
    live_require(live_u32(f) == 112, "compute discovery count");
    for (unsigned i = 0; i < 122; ++i) {
        if (i == 112)
            live_require(live_u32(f) == 10, "compute auxiliary discovery count");
        words[i].address = live_u32(f);
        words[i].value = live_u32(f);
    }
    live_magic(f, "OGGTO001");
    for (unsigned i = 0; i < sizeof(gather) / sizeof(gather[0]); ++i)
        gather[i] = live_u32(f);
    live_magic(f, "OGNP0002");
    live_require(live_u32(f) == OPENGPU_NATIVE_SAMPLE_DISCOVERY_WORDS, "compute sample discovery count");
    for (unsigned i = 0; i < OPENGPU_PARAM_NATIVE_SAMPLE_WORDS; ++i) {
        if (i == OPENGPU_NATIVE_SAMPLE_DISCOVERY_WORDS)
            live_require(live_u32(f) == OPENGPU_NATIVE_SAMPLE_AUXILIARY_WORDS, "compute sample auxiliary count");
        sample[i].address = live_u32(f);
        sample[i].value = live_u32(f);
    }
    live_end(f);
    live_require(!compute_host_allocation_base(0x30000000), "disjoint compute allocation range");
    /* Joint GLES declares GCI1 even when this workload only dispatches directly. */
    struct compute_host_session *compute = publish ? compute_host_open_indirect_publication(words, 122) :
                                                    compute_host_open_indirect(words, 122);
    live_require(compute && !compute_host_enable_checked_gather(compute, gather, sizeof(gather) / sizeof(gather[0])) &&
        !compute_host_enable_sample_profile(compute, sample, OPENGPU_PARAM_NATIVE_SAMPLE_WORDS),
        "compute attachment capability validation");
    return compute;
}

struct compute_host_session *native_rendered_compute_open(const char *path)
{
    return open_rendered_compute(path, false);
}

struct compute_host_session *native_published_compute_open(const char *path)
{
    return open_rendered_compute(path, true);
}

void native_compute_snapshot(struct compute_host_session *compute, struct compute_host_snapshot *snapshot, bool indirect)
{
    live_require(!compute_host_begin_execution(compute), "compute execution");
    if (indirect) {
        struct compute_host_indirect_snapshot args;
        live_require(!compute_host_indirect_snapshot_get(compute, &args) &&
            args.source_offset == 4092 && args.snapshot_offset == 4092 &&
            args.grid[0] == 1 && args.grid[1] == 1 && args.grid[2] == 1, "compute indirect snapshot");
        *snapshot = args.resources;
    } else {
        live_require(!compute_host_snapshot_get(compute, snapshot), "compute snapshot");
    }
}

void native_rendered_compute_capture(struct compute_host_session *compute, const char *directory,
    unsigned input, unsigned output, unsigned samples, bool publish, bool indirect)
{
    live_set_directory(directory);
    struct compute_host_snapshot snapshot;
    uint64_t source, source_bytes, result, result_bytes;
    native_compute_snapshot(compute, &snapshot, indirect);
    live_require(!compute_host_original_physical(compute, input, &source, &source_bytes) &&
        !compute_host_original_physical(compute, output, &result, &result_bytes), "compute attachment snapshot");
    char path[4096], *temporary;
    live_path(path, "oracle.json");
    FILE *f = native_mmio_file(path, &temporary);
    live_require(f != NULL, "compute attachment input export");
    fprintf(f, "{\"inputHandle\":%u,\"inputPhysical\":%llu,\"inputBytes\":%llu,\"outputPhysical\":%llu,"
        "\"outputBytes\":%llu,\"samples\":%u,\"context\":%u,\"textureRoot\":%u,\"texturePhysical\":%llu,"
        "\"textureBytes\":%llu,\"storageRoot\":%u,\"codePhysical\":%llu,\"codeBytes\":%llu}\n",
        input, (unsigned long long)source, (unsigned long long)source_bytes, (unsigned long long)result,
        (unsigned long long)result_bytes, samples, snapshot.context, snapshot.texture_root,
        (unsigned long long)snapshot.texture_physical, (unsigned long long)snapshot.texture_bytes,
        snapshot.storage_root, (unsigned long long)snapshot.code_physical, (unsigned long long)snapshot.code_bytes);
    live_require(!native_mmio_close(f, path, temporary), "compute attachment input publication");
    live_path(path, "union.memory");
    live_require(!compute_host_export_memory(compute, path), "compute attachment upload");
    live_path(path, "record-0.capture");
    live_require(!(indirect ? compute_host_capture_indirect : compute_host_capture)(compute, path, 2000000, 37), "compute attachment enqueue capture");
    if (publish) {
        live_path(path, "originals.bytes");
        live_require(!compute_host_export_originals(compute, path), "compute GEM export before publication");
    }
    live_sample_ready();
}

#endif

#if defined(OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE) || defined(OPENGPU_TEST_GPU_INDIRECT_DRAW)
#include "opengpu_compute_host_fixture.h"

static struct compute_host_held_receipt rendered_compute_receipt(FILE *f, bool indirect, uint32_t status)
{
    struct compute_host_held_receipt receipt;
    receipt.command_id = live_u32(f);
    if (indirect)
        live_require(live_u32(f) == 14 && live_u32(f) == status, "indirect opcode and status");
    receipt.completion = live_u32(f);
    receipt.processed_bytes = live_u32(f);
    receipt.processed_bytes |= (uint64_t)live_u32(f) << 32;
    receipt.legacy_status = live_u32(f);
    receipt.status = live_u32(f);
    receipt.irq = live_u32(f);
    receipt.irq_asserted = live_u32(f);
    return receipt;
}

static unsigned history_sequence;
static uint64_t history_cycles;

static uint32_t live_history_access(uint32_t address, uint32_t write, uint32_t value)
{
    char name[64], path[4096], *temporary;
    unsigned sequence = history_sequence++;
    live_require(sequence < 20, "extra GDF1 operation");
    snprintf(name, sizeof(name), "history-%u.request", sequence);
    live_path(path, name);
    FILE *f = native_mmio_file(path, &temporary);
    live_require(f && fwrite("OGGDFQ01", 1, 8, f) == 8 && !native_mmio_le(f, sequence, 4) &&
        !native_mmio_le(f, address, 4) && !native_mmio_le(f, write, 4) &&
        !native_mmio_le(f, value, 4) && !native_mmio_close(f, path, temporary), "publish GDF1 access");
    snprintf(name, sizeof(name), "history-%u.response", sequence);
    f = live_wait(name);
    live_magic(f, "OGGDFR01");
    live_require(live_u32(f) == sequence && live_u32(f) == address, "GDF1 response identity");
    const uint32_t result = live_u32(f);
    live_end(f);
    if (address == GPU_REG_UCMD_FAULT_TIME_LO)
        history_cycles = result;
    if (address == GPU_REG_UCMD_FAULT_TIME_HI)
        history_cycles |= (uint64_t)result << 32;
    return result;
}

void native_compute_history_start(struct compute_host_session *compute)
{
    history_sequence = 0;
    history_cycles = 0;
    live_require(!compute_host_history_start(compute, live_history_access) && history_sequence == 3,
                 "Linux GDF1 discovery");
}

uint64_t native_compute_history_finish(struct compute_host_session *compute)
{
    uint64_t cycles;
    live_require(!compute_host_history_finish(compute, &cycles) && history_sequence == (cycles ? 20u : 12u) &&
                 cycles == history_cycles, "Linux fault snapshot differs from GDF1");
    char path[4096], *temporary;
    if (!cycles) return 0;
    live_path(path, "history.snapshot");
    FILE *f = native_mmio_file(path, &temporary);
    live_require(f && fwrite("OGGDFS01", 1, 8, f) == 8 && !native_mmio_le(f, cycles, 8) &&
                 !native_mmio_close(f, path, temporary), "publish Linux GDF1 snapshot");
    return cycles;
}

static struct compute_host_reset_receipt compute_reset_response(const char *name, const char *magic)
{
    FILE *f = live_wait(name);
    live_magic(f, magic);
    struct compute_host_reset_receipt r;
    r.command_id = live_u32(f);
    r.legacy_status = live_u32(f);
    r.status = live_u32(f);
    r.irq = live_u32(f);
    r.irq_asserted = live_u32(f);
    r.external_drained = live_u32(f);
    live_end(f);
    return r;
}

int native_compute_watchdog(struct compute_host_session *compute, const char *directory)
{
    live_set_directory(directory);
    struct compute_host_reset_receipt r = compute_reset_response("record-0.reset.held.response", "OGCRH001");
    live_require(!compute_host_timeout_captured(compute, &r, directory), "compute watchdog timeout");
    r = compute_reset_response("record-0.reset.ack.response", "OGCRA001");
    char path[4096];
    live_path(path, "record-0.reset.retire");
    live_require(!compute_host_drain_reset(compute, &r, path), "compute watchdog reset drain");
    r = compute_reset_response("record-0.reset.retired.response", "OGCRD001");
    int32_t status;
    live_require(!compute_host_observe_reset_retired(compute, &r) &&
                 !compute_host_completion_status(compute, &status) && status == -ETIMEDOUT,
                 "compute watchdog fence");
    return status;
}

static int retire_compute_job(struct compute_host_session *compute, const char *directory, bool indirect, bool failed)
{
    live_set_directory(directory);
    FILE *f = live_wait("record-0.held.response");
    const uint32_t result = indirect && failed ? GPU_INDIRECT_RESULT_READ_FAILED : 0;
    live_magic(f, indirect ? "OGCIH001" : failed ? "OGCFH001" : "OGCMH001");
    const struct compute_host_held_receipt held = rendered_compute_receipt(f, indirect, result);
    live_end(f);
    char path[4096];
    live_path(path, "record-0.retire");
    live_require(!(indirect ? compute_host_drain_indirect(compute, &held, path, result) :
                   failed ? compute_host_drain_failed(compute, &held, path) :
                             compute_host_drain_held(compute, &held, path)), "compute attachment IRQ drain");
    f = live_wait("record-0.retired.response");
    live_magic(f, indirect ? "OGCIR001" : failed ? "OGCFR001" : "OGCMR001");
    struct compute_host_retired_receipt retired = {.held = rendered_compute_receipt(f, indirect, result)};
    retired.status = live_u32(f);
    retired.irq = live_u32(f);
    retired.irq_asserted = live_u32(f);
    retired.external_drained = live_u32(f);
    live_end(f);
    int32_t status;
    live_require(!(indirect ? compute_host_observe_indirect_retired(compute, &retired, result) :
                   failed ? compute_host_observe_failed_retired(compute, &retired) :
                             compute_host_observe_retired(compute, &retired)) &&
        !compute_host_completion_status(compute, &status) && status == (failed ? -EIO : 1), "compute attachment retirement");
    return status;
}

int native_compute_job_retire(struct compute_host_session *compute, const char *directory, bool indirect)
{
    return retire_compute_job(compute, directory, indirect, false);
}

int native_compute_job_retire_failed(struct compute_host_session *compute, const char *directory, bool indirect)
{
    return retire_compute_job(compute, directory, indirect, true);
}

static void native_begin_compute_cleanup(void)
{
    FILE *f = live_wait("BEGIN_CLEANUP");
    live_magic(f, "OGCMBA01");
    live_require(live_u32(f) == 1, "compute attachment cleanup authorization");
    live_end(f);
}

static void end_compute_cleanup(struct compute_host_session *compute, bool indirect, bool failed, bool watchdog)
{
    live_require(!(watchdog ? compute_host_finish_cancelled_observed(compute) :
                   indirect ? compute_host_finish_indirect_observed(compute, failed ? GPU_INDIRECT_RESULT_READ_FAILED : 0) :
                   failed ? compute_host_finish_failed_observed(compute) : compute_host_finish_observed(compute)) &&
        !compute_host_end_cleanup(compute), "compute job cleanup");
    FILE *f = live_wait("FINAL_RESPONSE");
    live_magic(f, "OGCMOK01");
    live_require(live_u32(f) == 1, "compute attachment final authorization");
    live_end(f);
}

void native_compute_job_end_cleanup(struct compute_host_session *compute, bool indirect)
{
    end_compute_cleanup(compute, indirect, false, false);
}

void native_compute_recovery_begin(struct compute_host_session *compute, const char *directory)
{
    live_set_directory(directory);
    FILE *f = live_wait("BEGIN_CLEANUP");
    live_magic(f, "OGCIBA01");
    live_require(live_u32(f) == 0, "failed phase cleanup authorization");
    live_end(f);
    live_require(!compute_host_begin_phase_cleanup(compute, directory) &&
                 !compute_host_release_phase_job(compute), "release failed compute job");
}

void native_compute_recovery_resume(struct compute_host_session *compute)
{
    live_require(!compute_host_end_phase_cleanup(compute), "failed phase namespace retirement");
    FILE *f = live_wait("PHASE_RESPONSE");
    live_magic(f, "OGCPE001");
    struct compute_host_phase_receipt ack;
    ack.command_id = live_u32(f);
    ack.context_id = live_u32(f);
    ack.epoch = live_u32(f);
    ack.batches = live_u32(f);
    ack.status = live_u32(f);
    ack.irq = live_u32(f);
    ack.irq_asserted = live_u32(f);
    ack.external_drained = live_u32(f);
    ack.quiet_cycles = live_u32(f);
    ack.read_only_guards = live_u32(f);
    live_end(f);
    live_require(!compute_host_resume_phase(compute, &ack), "resume after compute fault");
}

void native_compute_job_finish_failed(struct compute_host_session *compute, const char *directory, bool indirect)
{
    native_compute_job_begin_cleanup(compute, directory);
    end_compute_cleanup(compute, indirect, true, false);
}

void native_compute_finish_watchdog(struct compute_host_session *compute, const char *directory)
{
    native_compute_job_begin_cleanup(compute, directory);
    end_compute_cleanup(compute, false, false, true);
}

void native_compute_job_begin_cleanup(struct compute_host_session *compute, const char *directory)
{
    live_set_directory(directory);
    char path[4096], *temporary;
    live_path(path, "cleanup_wait");
    FILE *file = native_mmio_file(path, &temporary);
    live_require(file != NULL, "compute job cleanup marker open");
    fputs("original compute fence retired; waiting for cleanup authorization\n", file);
    live_require(!native_mmio_close(file, path, temporary), "compute job cleanup marker publication");
    native_begin_compute_cleanup();
    live_require(!compute_host_begin_cleanup(compute, directory), "begin compute job cleanup");
}

void native_compute_job_finish(struct compute_host_session *compute, const char *directory, bool indirect)
{
    native_compute_job_begin_cleanup(compute, directory);
    native_compute_job_end_cleanup(compute, indirect);
}

#ifdef OPENGPU_TEST_GPU_INDIRECT_DRAW
void native_indirect_arguments_ready(struct compute_host_session *compute, const char *directory, unsigned handle)
{
    live_set_directory(directory);
    char path[4096], *temporary;
    uint64_t physical, bytes;
    live_require(!compute_host_original_physical(compute, handle, &physical, &bytes) && bytes == 8192,
                 "original indirect argument buffer");
    live_path(path, "oracle.json");
    FILE *file = native_mmio_file(path, &temporary);
    live_require(file != NULL, "indirect argument oracle publication");
    fprintf(file, "{\"schema\":\"opengpu-compute-indirect-draw-args-oracle-v1\",\"output\":{"
        "\"globalBinding\":0,\"allocationPhysical\":%llu,\"allocationBytes\":8192,\"offset\":0,\"bytes\":8192}}\n",
        (unsigned long long)physical);
    live_require(!native_mmio_close(file, path, temporary), "indirect argument oracle close");
    live_path(path, "originals.bytes");
    live_require(!compute_host_export_originals(compute, path), "indirect argument GEM export");
    live_sample_ready();
}

void native_indirect_arguments_import(struct compute_host_session *compute, const char *directory)
{
    live_set_directory(directory);
    FILE *file = live_wait("IMPORT_ARGUMENTS");
    live_magic(file, "OGCDA001");
    live_end(file);
    char path[4096];
    live_path(path, "returned.bytes");
    live_require(!compute_host_import_originals(compute, path), "actual indirect argument GEM import");
    native_begin_compute_cleanup();
    live_require(!compute_host_begin_cleanup(compute, directory), "begin indirect compute cleanup");
}

void native_indirect_compute_finish(struct compute_host_session *compute, const char *directory)
{
    live_set_directory(directory);
    native_compute_job_end_cleanup(compute, false);
}
#endif

#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
void native_rendered_draw_finish(struct native_kernel_session *session, const char *directory)
{
    live_set_directory(directory);
    live_sample_finish(session, 1);
}
#endif
#endif
#endif

static u32 live_texture_format_word(void *data, u32 address)
{
    const u32 *words = data;
    return words[(address - OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAPABILITIES) / 4];
}

static u32 live_fragment_input_word(void *data, u32 address)
{
    const u32 *words = data;
    return words[(address - OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITIES) / 4];
}

struct live_texture_discovery {
    u32 texture[OPENGPU_NATIVE_BINNED_TEXTURE_CAPABILITY_WORDS];
    u32 operations[OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_WORDS];
};

static u32 live_texture_discovery_word(void *data, u32 address)
{
    const struct live_texture_discovery *words = data;
    if (address >= OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITIES)
        return words->operations[(address - OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITIES) / 4];
    return words->texture[(address - OPENGPU_NATIVE_BINNED_TEXTURE_CAPABILITIES) / 4];
}

static u32 live_raster_word(void *data, u32 address)
{
    const u32 *words = data;
    return words[(address - OPENGPU_NATIVE_BINNED_RASTER_CAPABILITIES) / 4];
}

static u32 live_indexed_blend_word(void *data, u32 address)
{
    const u32 *words = data;
    return words[(address - OPENGPU_NATIVE_BINNED_BLEND_CAPABILITIES) / 4];
}

struct native_kernel_profile *joint_geometry_live_profile(const char *path, unsigned version, bool paired,
    bool advanced_blend, bool compressed)
{
    struct native_kernel_profile_word words[OPENGPU_NATIVE_SAMPLE_DISCOVERY_WORDS +
        OPENGPU_JOINT_GEOMETRY_PROFILE_WORDS],registers[5];
    unsigned count=100 + (advanced_blend ? OPENGPU_NATIVE_ADVANCED_BLEND_WORDS : 0);
    u32 formats[OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAPABILITY_WORDS];
    u32 fragment[OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITY_WORDS];
    u32 blend[OPENGPU_NATIVE_BINNED_BLEND_CAPABILITY_WORDS];
    u32 raster[OPENGPU_NATIVE_BINNED_RASTER_CAPABILITY_WORDS];
    struct live_texture_discovery texture_discovery;
    bool fragment_observed = false;
    bool formats_observed = false;
    bool texture_observed = false;
    bool blend_observed = false;
    bool raster_observed = false;
    if(path) {
        FILE *f=fopen(path,"rb");
        live_require(f!=NULL,"joint geometry profile open");
        live_magic(f,"OGNP0004");
        const unsigned observed_count = live_u32(f);
        /* GAB1 belongs to the model. Draws using other features can share
         * either advanced model and pass its verified discovery record unchanged. */
        const unsigned gab1_count = 100 + OPENGPU_NATIVE_ADVANCED_BLEND_WORDS;
        const unsigned sample_count = sizeof(words) / sizeof(words[0]);
        if (version >= OPENGPU_JOINT_GEOMETRY_PROFILE_CHECKED_TEXTURE_VERSION &&
            (observed_count == gab1_count || observed_count == sample_count)) {
            advanced_blend = true;
            count = observed_count;
        }
        live_require(observed_count == count,"joint geometry discovery count");
        for(unsigned i=0;i<count;++i) {
            words[i].address=live_u32(f);
            words[i].value=live_u32(f);
        }
        live_require(live_u32(f)==5,"joint geometry auxiliary count");
        for(unsigned i=0;i<5;++i) {
            registers[i].address=live_u32(f);
            registers[i].value=live_u32(f);
        }
        char suffix[8];
        size_t read;
        while ((read = fread(suffix, 1, sizeof(suffix), f))) {
            live_require(read == sizeof(suffix), "truncated graphics capability prefix");
            if (!memcmp(suffix, "OGGFI001", sizeof(suffix)) && !fragment_observed) {
                for (unsigned i = 0; i < OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITY_WORDS; ++i)
                    fragment[i] = live_u32(f);
                fragment_observed = true;
            } else if (!memcmp(suffix, "OGGTF001", sizeof(suffix)) && !formats_observed) {
                for (unsigned i = 0; i < OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAPABILITY_WORDS; ++i)
                    formats[i] = live_u32(f);
                formats_observed = true;
            } else if (!memcmp(suffix, "OGGTO001", sizeof(suffix)) && !texture_observed) {
                for (unsigned i = 0; i < OPENGPU_NATIVE_BINNED_TEXTURE_CAPABILITY_WORDS; ++i)
                    texture_discovery.texture[i] = live_u32(f);
                for (unsigned i = 0; i < OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_WORDS; ++i)
                    texture_discovery.operations[i] = live_u32(f);
                texture_observed = true;
            } else if (!memcmp(suffix, "OGGRI001", sizeof(suffix)) && !raster_observed) {
                for (unsigned i = 0; i < OPENGPU_NATIVE_BINNED_RASTER_CAPABILITY_WORDS; ++i)
                    raster[i] = live_u32(f);
                raster_observed = true;
            } else if (!memcmp(suffix, "OGGDB001", sizeof(suffix)) && !blend_observed) {
                for (unsigned i = 0; i < OPENGPU_NATIVE_BINNED_BLEND_CAPABILITY_WORDS; ++i)
                    blend[i] = live_u32(f);
                blend_observed = true;
            } else {
                live_require(false, "unknown or duplicate graphics capability prefix");
            }
        }
        live_end(f);
    }else {
        native_test_joint_geometry_profile_words(words,registers);
        if(paired || version>=OPENGPU_JOINT_GEOMETRY_PROFILE_FEEDBACK_VERSION)
            registers[1].value|=GPU_CAP_UNIFIED_RESET;
        if(version==OPENGPU_JOINT_GEOMETRY_PROFILE_CHECKED_TEXTURE_VERSION)
            words[2].value|=OPENGPU_COMPUTE_RESOURCE_CHECKED_TEXTURE_NAMESPACE_V1;
        if(advanced_blend) {
            struct native_kernel_profile_word base[96], unused_registers[5];
            native_test_profile_words(base,unused_registers);
            memmove(words+80,words+72,28*sizeof(words[0]));
            memcpy(words+72,base+72,8*sizeof(words[0]));
            words[2].value|=OPENGPU_COMPUTE_RESOURCE_NATIVE_ADVANCED_BLEND_V1;
        }
        for(unsigned i=0;i<OPENGPU_JOINT_GEOMETRY_PROFILE_WORDS;++i)
            words[count-4+i].value=opengpu_tessellation_joint_geometry_profile_word(version,advanced_blend,i);
    }
    struct native_kernel_profile *profile=native_kernel_joint_geometry_profile_create(words,count,registers,5);
    live_require(profile!=NULL && (profile->joint_geometry.version==version ||
        (version==OPENGPU_JOINT_GEOMETRY_PROFILE_CHECKED_TEXTURE_VERSION &&
         profile->joint_geometry.version==OPENGPU_JOINT_GEOMETRY_PROFILE_SAMPLE_INPUT_VERSION)) &&
        profile->joint_geometry.advanced_blend==advanced_blend,
        "joint geometry production profile rejected");
    if (fragment_observed) {
        profile->screen_linear = opengpu_read_native_screen_linear(&profile->limits, 0x1000,
            fragment, live_fragment_input_word);
        live_require(profile->screen_linear, "live screen-linear discovery rejected");
    }
    bool preflight = false;
    if (texture_observed || raster_observed) {
        live_require(opengpu_read_native_preflight_support(native_profile_read(profile, GPU_REG_ID),
            native_profile_read(profile, OPENGPU_COMPUTE_RESOURCE_REG_FLAGS), profile->capabilities, 0x1000,
            profile, native_profile_read, &preflight) && preflight, "live graphics preflight discovery rejected");
    }
    if (raster_observed) {
        live_require(opengpu_read_native_raster_line_width(preflight, 0x1000, raster,
            live_raster_word, &profile->raster_line_width), "live raster discovery rejected");
    }
    if (texture_observed) {
        const u32 features = opengpu_native_texture_operation_discovery(preflight, 0x1000,
            &texture_discovery, live_texture_discovery_word, &profile->checked_gather, NULL);
        live_require(features & (OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_FIXED_DEPTH_FILTERING |
            OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_FP32_FILTERING), "live texture filtering discovery rejected");
        profile->fixed_depth_filtering = features & OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_FIXED_DEPTH_FILTERING;
        profile->fp32_filtering = features & OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_FP32_FILTERING;
        profile->fragment_sampler_arrays = features & OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_FRAGMENT_SAMPLER_ARRAYS;
        profile->interleaved_multisample = features & OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_INTERLEAVED_MULTISAMPLE;
        profile->packed_stencil = features & OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_PACKED_STENCIL;
    }
    if (blend_observed) {
        profile->indexed_blend = opengpu_native_indexed_blend_supported(
            opengpu_native_sample_center_coverage(&profile->limits), 0x1000, blend, live_indexed_blend_word);
        live_require(profile->indexed_blend, "live indexed blend discovery rejected");
    }
    if(paired)live_require(profile->capabilities&GPU_CAP_UNIFIED_RESET,"joint geometry pair requires unified reset");
    if (compressed || formats_observed) {
        live_require(profile->joint_geometry.checked_textures, "compressed textures require checked geometry");
        if (path) {
            live_require(formats_observed, "missing live compression format discovery");
            bool preflight = false;
            live_require(opengpu_read_native_preflight_support(native_profile_read(profile, GPU_REG_ID),
                native_profile_read(profile, OPENGPU_COMPUTE_RESOURCE_REG_FLAGS), profile->capabilities, 0x1000,
                profile, native_profile_read, &preflight) && opengpu_native_compressed_texture_formats_supported(
                    preflight, 0x1000, formats, live_texture_format_word), "live compression format discovery rejected");
        }
        profile->compressed_formats = true;
    }
    return profile;
}

void joint_geometry_live_check_compressed_preflight(struct native_kernel_session *s,
    const struct joint_compressed_view_expectation *cases, unsigned count)
{
    const struct opengpu_sched_job *job = native_record(s, 0);
    live_require(job && job->native_owner->joint_geometry_request.requires_checked_textures,
        "missing original compressed draw snapshot");
    const u32 table = test_read_va(s, job->native_owner->joint_geometry_request.job_base + 37 * 4);
    for (unsigned i = 0; i < count; ++i) {
        const u32 root = test_read_va(s, table + 64 + 4 * opengpu_six_stage_texture_attachment_word(cases[i].stage));
        const u32 image = test_read_va(s, root + 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_IMAGESBASE_WORD);
        live_require(test_read_va(s, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_FORMAT_WORD) == cases[i].format &&
            test_read_va(s, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_MAXLEVEL_WORD) == 1,
            "original compressed image format and mip range");
        const u32 first = test_read_va(s, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_LEVELSBASE_WORD);
        for (unsigned mip = 0; mip < 2; ++mip) {
            const u32 level = first + mip * 128;
            const u32 base = test_read_va(s, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BASE_WORD);
            const unsigned block_width = cases[i].block_width ? cases[i].block_width : 4;
            const unsigned block_height = cases[i].block_height ? cases[i].block_height : 4;
            const unsigned columns = ((17u >> mip) + block_width - 1) / block_width;
            const unsigned rows = ((13u >> mip) + block_height - 1) / block_height;
            const unsigned pitch = (columns * cases[i].block_bytes + 63u) & ~63u;
            live_require(test_read_va(s, level + 4 * 23) == !cases[i].block_width &&
                test_read_va(s, level + 4 * 24) == cases[i].block_bytes &&
                test_read_va(s, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BLOCKWIDTH_WORD) == cases[i].block_width &&
                test_read_va(s, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BLOCKHEIGHT_WORD) == cases[i].block_height &&
                test_read_va(s, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_ROWPITCH_WORD) == pitch,
                "original compressed mip footprint and pitch");
            for (unsigned y = 0; y < rows; ++y)
                for (unsigned x = 0; x < columns; ++x)
                    for (unsigned offset = 0; offset < cases[i].block_bytes; offset += 4) {
                        u32 expected;
                        memcpy(&expected, &cases[i].blocks[mip][offset], sizeof(expected));
                        live_require(test_read_va(s, base + y * pitch + x * cases[i].block_bytes + offset) == expected,
                            "original compressed mip texels changed");
                    }
        }
    }
    puts("Original five-stage Mesa compressed sampler views and protected mip records verified.");
}

int joint_geometry_feedback_control(struct native_kernel_session *s, struct drm_opengpu_joint_feedback *command)
{
    running = s;
    return opengpu_joint_feedback_ioctl(&s->drm, command, &s->file);
}

int native_feedback_cpu_complete(struct native_kernel_session *s, unsigned syncobj,
    bool restore, bool discard, int error)
{
    struct opengpu_sched_job *job = native_record(s, 0);
    assert(job && job->joint_feedback && job->joint_feedback->restore == restore &&
        job->joint_feedback->raster_discard == discard);
    assert(native_kernel_syncobj_status(s, syncobj) == 0);
    struct native_draw_job *joint = container_of(job, struct native_draw_job, job);
    const struct opengpu_feedback_layout *layout = &joint->feedback->source.layout;
    const struct snapshot_feedback *binding = job->native_owner->feedback;
    assert(binding && binding->capture.buffers == layout->buffers);
    for (unsigned i = 0; i < layout->buffers; i++) {
        const struct drm_gem_object *target = joint->feedback->targets[i];
        assert(target->resv->write == &job->base.s_fence->finished);
        const struct snapshot_resource *view = snapshot_resource_find(job->native_owner, binding->capture.targets[i].resource);
        assert(view && view->maps->writable && view->maps->physical == (layout->views[i].base & ~4095ULL));
    }
    if (!error) {
        /* The CPU peer models one primitive and the acknowledged checkpoint.
         * The driver fixture still owns the actual BUILD, GEMs and fences. */
        const unsigned vertices = layout->kind + 1;
        struct opengpu_feedback_checkpoint checkpoint = job->joint_feedback->checkpoint;
        checkpoint.paused = true;
        checkpoint.primitives++;
        checkpoint.vertices += vertices;
        for (unsigned i = 0; i < layout->buffers; i++)
            checkpoint.offsets[i] += vertices * layout->components[i] * sizeof(uint32_t);
        joint->feedback->checkpoint = checkpoint;
    }
    return native_kernel_retire(s, 0, error);
}

static void live_feedback_exchange(struct native_mmio_state *m, unsigned opcode,
    struct snapshot_segment *control)
{
    struct opengpu_sched_job *job = live_feedback.record->job;
    struct native_draw_job *joint = container_of(job, struct native_draw_job, job);
    struct dma_fence *finished = &job->base.s_fence->finished;
    live_require(!dma_fence_is_signaled(finished), "feedback fence retired before the checkpoint");
    for (unsigned i = 0; i < joint->feedback->source.layout.buffers; i++)
        live_require(joint->feedback->targets[i]->resv->write == finished, "feedback target lost its write fence");
    const unsigned phase = live_feedback.phase++;
    unsigned command = opcode ? m->regs[GPU_REG_UCMD_ID / 4] : 0;
    char name[64], path[4096], *temporary = NULL;
    snprintf(name, sizeof(name), "feedback-%u.request", phase);
    live_path(path, name);
    FILE *wire = native_mmio_file(path, &temporary);
    live_require(wire && m->count > m->start && m->count - m->start <= 4096, "feedback request extent");
    fwrite("OGGFT001", 1, 8, wire);
    native_mmio_le(wire, phase, 4);
    native_mmio_le(wire, opcode, 4);
    native_mmio_le(wire, command, 4);
    native_mmio_le(wire, control ? control->backing.dma : 0, 8);
    native_mmio_le(wire, m->count - m->start, 4);
    native_mmio_actions(wire, m, m->start);
    if (control)
        fwrite(control->backing.cpu, 1, OPENGPU_TF_RECORD_BYTES, wire);
    live_require(!native_mmio_close(wire, path, temporary), "feedback request publish");
    m->start = m->count;

    snprintf(name, sizeof(name), "feedback-%u.response", phase);
    wire = live_wait(name);
    live_magic(wire, "OGGFACK1");
    live_require(live_u32(wire) == phase && live_u32(wire) == opcode &&
        live_u32(wire) == command, "feedback response identity");
    m->regs[GPU_REG_UCMD_STATUS / 4] = live_u32(wire);
    m->regs[GPU_REG_UCMD_COMPLETION / 4] = live_u32(wire);
    m->regs[GPU_REG_UCMD_COMPLETION_BYTES_LO / 4] = live_u32(wire);
    m->regs[GPU_REG_UCMD_COMPLETION_BYTES_HI / 4] = live_u32(wire);
    m->regs[GPU_REG_IRQ / 4] = live_u32(wire);
    if (control) {
        live_require(fread(control->backing.cpu, 1, OPENGPU_TF_RECORD_BYTES, wire) ==
            OPENGPU_TF_RECORD_BYTES, "feedback record returned by the DUT");
    } else if (opcode == GPU_UCMD_OP_TESSELLATION) {
        for (unsigned n = 0; n < OPENGPU_JOINT_GEOMETRY_COMPLETION_WORDS; n++)
            m->regs[native_mmio_joint_geometry_detail_address(n) / 4] = live_u32(wire);
        m->receipt_loaded = true;
    } else if (opcode == GPU_UCMD_OP_NATIVE_BINNED_RENDER) {
        for (unsigned n = 0; n < OPENGPU_NATIVE_BINNED_COMPLETION_WORDS; n++)
            m->regs[OPENGPU_NATIVE_BINNED_COMPLETION_BASE / 4 + n] = live_u32(wire);
        m->receipt_loaded = true;
    }
    live_end(wire);
}

static void live_feedback_control_ack(struct native_mmio_state *m)
{
    const struct native_kernel_record *record = live_feedback.record;
    live_require(record && record->job && record->job->native_owner->feedback, "feedback control without an owner");
    struct snapshot_segment *control = record->job->native_owner->feedback->segment;
    live_require(control && control->va == m->regs[GPU_REG_UCMD_SOURCE / 4] &&
        control->bytes == OPENGPU_TF_RECORD_BYTES, "feedback control DMA record");
    live_feedback_exchange(m, GPU_UCMD_OP_TRANSFORM_FEEDBACK, control);
}

static void live_feedback_geometry_ack(struct opengpu_device *gpu)
{
    live_require(live_feedback.record && live_feedback.record->job->gpu == gpu, "geometry feedback draw owner");
    const unsigned opcode = live_feedback.record->job->joint_geometry_report ?
        GPU_UCMD_OP_TESSELLATION : GPU_UCMD_OP_NATIVE_BINNED_RENDER;
    live_require(gpu->hw.unified_opcode == opcode, "feedback draw opcode changed");
    live_feedback_exchange(native_mmio_state(gpu), opcode, NULL);
    live_require(opengpu_irq_handler(0, gpu) == IRQ_HANDLED, "feedback draw IRQ");
}

static void live_feedback_control_irq(struct opengpu_device *gpu)
{
    if (!live_feedback.record)
        return;

    struct native_mmio_state *m = native_mmio_state(gpu);
    if (gpu->hw.unified_opcode == GPU_UCMD_OP_INVALIDATE) {
        /* The invalidate peer supplies the register values for capture. On
         * the DUT, wait for the actual completion before reading its IRQ. */
        m->regs[GPU_REG_IRQ / 4] |= GPU_IRQ_PENDING;
        opengpu_reg_read(gpu, GPU_REG_UCMD_STATUS);
    } else if (gpu->hw.unified_opcode != GPU_UCMD_OP_TRANSFORM_FEEDBACK) {
        return;
    }
    live_require(opengpu_irq_handler(0, gpu) == IRQ_HANDLED, "feedback control IRQ");
}

struct live_append_pte_delta {
    struct native_mmio_state *mmio;
    FILE *wire;
    dma_addr_t frontier;
};

static int live_publish_append_pte(void *opaque, dma_addr_t physical, const void *data, size_t size)
{
    struct live_append_pte_delta *delta = opaque;
    if (physical >= delta->frontier)
        return native_mmio_shadow_pte(delta->mmio, physical, data, size);

    struct native_mmio_pte_shadow *old = delta->mmio->pte;
    while (old && old->physical != physical)
        old = old->next;
    if (!old || old->size != size)
        return -EIO;
    const u32 *current = data;
    for (size_t i = 0; i < size / sizeof(*current); ++i) {
        if (current[i] == old->words[i])
            continue;
        const u64 address = physical + i * sizeof(*current);
        if (old->words[i] || !(current[i] & 1) || address > UINT32_MAX)
            return -EIO;
        if (native_mmio_le(delta->wire, address, 4) || native_mmio_le(delta->wire, current[i], 4))
            return -EIO;
        old->words[i] = current[i];
    }
    return 0;
}

static void live_publish_append(struct native_kernel_session *s, dma_addr_t frontier,
    const char *uploads, const char *mappings)
{
    struct native_mmio_state *m = native_mmio_state(&s->gpu);
    live_require(m->exported && m->pte && !m->cleanup_active && !m->native_waiting &&
        !s->gpu.hw.unified_fence && next_dma > frontier, "joint geometry append before drain or allocation");
    char path[4096], *temporary = NULL;
    live_path(path, uploads);
    live_require(!native_mmio_export_buffers(path, frontier), "joint geometry append allocation export");
    live_path(path, mappings);
    FILE *wire = native_mmio_file(path, &temporary);
    live_require(wire != NULL, "joint geometry append mapping export");
    struct live_append_pte_delta delta = {m, wire, frontier};
    fwrite("OGGFPTE1", 1, 8, wire);
    live_require(!fixture_mmu_visit_pte_pages(&s->gpu, live_publish_append_pte, &delta) &&
        !native_mmio_close(wire, path, temporary), "joint geometry append mapping publication");
    m->allocation_signature = native_mmio_allocation_signature();
}

static void live_feedback_run(struct native_kernel_session *s, unsigned syncobj,
    const char *directory, bool append, bool vertex)
{
    const unsigned index = live_feedback.completed;
    const bool restore = index != 0;
    struct native_kernel_record *record = native_session_record(s, index);
    live_require(index < (append ? 2u : 1u) && s->record_count == index + 1 && record && record->job &&
        record->job->joint_feedback && record->job->joint_feedback->restore == restore && !record->verified &&
        !record->job->joint_report && !!record->job->joint_geometry_report == !vertex &&
        !live_feedback.record, "unexpected original feedback draw or checkpoint state");
    live_require(native_kernel_syncobj_status(s, syncobj) == 0, "feedback fence was not pending");
    for (struct fixture_dependency *d = record->job->base.dependencies; d; d = d->next)
        live_require(dma_fence_is_signaled(d->fence) && !d->fence->error, "feedback draw dependency");
    running = s;
    copy_gpu = &s->gpu;
    struct native_mmio_state *m = native_mmio_state(&s->gpu);
    for (unsigned i = 0; i < s->profile->word_count; i++) {
        const struct native_kernel_profile_word *word = &s->profile->words[i];
        m->regs[word->address / 4] = word->value;
    }
    if (restore)
        live_publish_append(s, live_feedback.frontier, "feedback-append.memory", "feedback-append.ptes");
    else {
        joint_geometry_live_export(s, directory);
        live_feedback.frontier = next_dma;
    }
    live_feedback.record = record;
    const unsigned phases = live_feedback.phase + 4 + restore;
    opengpu_hw_enable_irqs(&s->gpu);
    struct dma_fence *hardware = vertex ? opengpu_native_binned_job_run(record->job) :
                                         opengpu_protected_tessellation_job_run(record->job);
    live_require(!IS_ERR(hardware) && hardware && dma_fence_is_signaled(hardware) && !hardware->error &&
        (vertex || record->job->joint_geometry_report->valid) && !s->gpu.hw.feedback_owner &&
        !m->native_waiting && live_feedback.phase == phases, "feedback draw and checkpoint retirement");
    live_feedback_exchange(m, 0, NULL);
    live_require(m->regs[GPU_REG_UCMD_STATUS / 4] == GPU_UCMD_STATUS_READY &&
        m->regs[GPU_REG_IRQ / 4] == GPU_IRQ_ENABLE,
        "feedback final completion POP did not drain");
    live_feedback.record = NULL;
    record->hardware = hardware;
    record->verified = true;
    ++live_feedback.completed;
    dma_fence_signal(&record->job->base.s_fence->finished);
    live_require(native_kernel_syncobj_status(s, syncobj) == 1, "feedback application fence retirement");
}

void joint_geometry_feedback_live_run(struct native_kernel_session *s, unsigned syncobj,
    const char *directory, bool append)
{
    live_feedback_run(s, syncobj, directory, append, false);
}

#ifdef OPENGPU_MESA_JOINT_GEOMETRY
void native_sample_gl_feedback_live(struct native_kernel_session *s, unsigned syncobj, const char *directory,
    const struct drm_opengpu_native_draw_plan *plan, unsigned color,
    const struct drm_opengpu_compute_uniform_view *target)
{
    live_set_directory(directory);
    publish_sample_gl_draw(s, live_feedback.completed, plan, 1, &color, 1, target, "feedback");
    live_feedback_run(s, syncobj, directory, true, true);
    if (live_feedback.completed == 2) {
        const unsigned handles[] = {target->handle, color};
        sample_gl_readback(s, handles, 2);
    }
}
#endif

void joint_geometry_feedback_live_cleanup(struct native_kernel_session *s)
{
    const unsigned count = live_feedback.completed;
    FILE *wire = live_wait("oracle-authorized.response");
    live_magic(wire, "OGJBA001");
    live_require(live_u32(wire) == count, "feedback oracle authorized a different draw count");
    live_end(wire);
    live_require(!native_kernel_begin_cleanup(s, live_directory), "feedback cleanup begin");
    for (unsigned i = 0; i < count; ++i)
        live_require(!native_kernel_finish_observed(s, i), "feedback owner retirement");
    live_require(!native_kernel_end_cleanup(s), "feedback context retirement");
    wire = live_wait("final-authorized.response");
    live_magic(wire, "OGJOK001");
    live_require(live_u32(wire) == count, "feedback cleanup authorized a different draw count");
    live_end(wire);
}

static struct native_kernel_held_receipt joint_geometry_held(FILE *f)
{
    struct native_kernel_held_receipt receipt={0};
    receipt.record_index=live_u32(f);
    receipt.command_id=live_u32(f);
    receipt.completion=live_u32(f);
    for(unsigned i=0;i<OPENGPU_JOINT_GEOMETRY_COMPLETION_WORDS;++i)
        receipt.gnz3[i]=live_u32(f);
    receipt.append_read_bytes=live_u32(f);
    receipt.append_read_bytes|=(u64)live_u32(f)<<32;
    receipt.held_legacy_status=live_u32(f);
    receipt.held_status=live_u32(f);
    receipt.held_irq=live_u32(f);
    receipt.held_irq_asserted=live_u32(f);
    return receipt;
}

static struct native_kernel_reset_receipt joint_geometry_reset_receipt(unsigned index,const char *phase,
    const char *magic)
{
    char name[96];
    snprintf(name,sizeof(name),"record-%u.reset.%s.response",index,phase);
    FILE *f=live_wait(name);
    live_magic(f,magic);
    struct native_kernel_reset_receipt receipt={0};
    receipt.record_index=live_u32(f);
    receipt.command_id=live_u32(f);
    receipt.legacy_status=live_u32(f);
    receipt.status=live_u32(f);
    receipt.irq=live_u32(f);
    receipt.irq_asserted=live_u32(f);
    receipt.external_drained=live_u32(f);
    live_end(f);
    live_require(receipt.record_index==index,"joint geometry reset record identity");
    return receipt;
}
static void joint_geometry_live_cancel(struct native_kernel_session *session,unsigned index,
    enum native_joint_abort_source source)
{
    char name[96],path[4096];
    struct native_kernel_reset_receipt receipt=joint_geometry_reset_receipt(index,"held","OGJCH001");
    snprintf(name,sizeof(name),"record-%u.reset.request",index);
    live_path(path,name);
    live_require(!native_kernel_abort_joint(session,&receipt,path,source),"joint geometry command abort");
    receipt=joint_geometry_reset_receipt(index,"ack","OGJCA001");
    snprintf(name,sizeof(name),"record-%u.reset.irq",index);
    live_path(path,name);
    live_require(!native_kernel_drain_joint_reset(session,&receipt,path),"joint geometry reset IRQ drain");
    receipt=joint_geometry_reset_receipt(index,"retired","OGJCV001");
    live_require(!native_kernel_observe_joint_reset_retired(session,&receipt),"joint geometry reset retirement");
}

void joint_geometry_live_export(struct native_kernel_session *session,const char *directory)
{
    char path[4096];
    live_set_directory(directory);
    live_path(path,"union.memory");
    live_require(!native_kernel_export_memory(session,path),"joint geometry union export");
}

void joint_geometry_live_check_textures(struct native_kernel_session *session, unsigned record,
    enum joint_geometry_texture_recipe recipe)
{
    static const u32 expected_texels[] = {
        0x000000ff, 0x0000ff00, 0xff000003, 0xffff0000, 0xff0000ff, 0xff00ff00,
    };
    static const u32 first_array_texels[] = {
        0x11000080, 0x22008000, 0x33000044, 0x44550000, 0x550000ff, 0x66006000,
    };
    const struct opengpu_sched_job *job = native_record(session, record);
    assert(job && job->native_owner->joint_geometry_request.requires_checked_textures);
    const u32 table = test_read_va(session, job->native_owner->joint_geometry_request.job_base + 37 * 4);
    assert(test_read_va(session, table) == OPENGPU_SIX_STAGE_TEXTURE_ATTACHMENT_MAGIC);
    for (u32 stage = 0; stage < OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT; ++stage) {
        const u32 entry = table + 64 + 4 * opengpu_six_stage_texture_attachment_word(stage);
        const u32 root = test_read_va(session, entry);
        assert(test_read_va(session, root) == OPENGPU_SIX_STAGE_TEXTURE_ROOT_MAGIC);
        assert(test_read_va(session, entry + 4) == 0xffff);
        const u32 bindings = test_read_va(session, root + 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_BINDINGSBASE_WORD);
        const u32 images = test_read_va(session, root + 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_IMAGESBASE_WORD);
        const u32 samplers = test_read_va(session, root + 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_SAMPLERSBASE_WORD);
        if (recipe == JOINT_GEOMETRY_TEXTURE_BORDER)
            assert(test_read_va(session, root + 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_SAMPLERSLIMIT_WORD) == samplers + 16 * 128);
        for (u32 slot = 0; slot < 16; ++slot) {
            const u32 binding = bindings + slot * OPENGPU_SIX_STAGE_TEXTURE_BINDING_BYTES;
            const bool sampler_array = recipe == JOINT_GEOMETRY_TEXTURE_ARRAY_SELECT;
            const bool first_array_element = sampler_array && slot == 0;
            const u32 unit = sampler_array ? 80 + slot : slot == 15 ? 95 : slot;
            assert(test_read_va(session, binding) == OPENGPU_SIX_STAGE_TEXTURE_BINDING_MAGIC);
            assert(test_read_va(session, binding + 4 * OPENGPU_SIX_STAGE_TEXTURE_BINDING_STAGE_WORD) == stage);
            assert(test_read_va(session, binding + 4 * OPENGPU_SIX_STAGE_TEXTURE_BINDING_UNIT_WORD) == unit);
            const u32 image_handle = test_read_va(session, binding + 4 * OPENGPU_SIX_STAGE_TEXTURE_BINDING_IMAGEHANDLE_WORD);
            const u32 image = images + image_handle * OPENGPU_TEXTURE_IMAGE_BINDING_BYTES;
            const u32 level = test_read_va(session, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_LEVELSBASE_WORD);
            const u32 texels = test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BASE_WORD);
            const bool buffer = recipe == JOINT_GEOMETRY_TEXTURE_BUFFER && slot == 15;
            const bool layered = recipe == JOINT_GEOMETRY_TEXTURE_LAYERED && slot == 15;
            const bool multisample = recipe == JOINT_GEOMETRY_TEXTURE_MULTISAMPLE && slot == 15;
            const bool border = recipe == JOINT_GEOMETRY_TEXTURE_BORDER && slot == 15;
            const bool stencil = layered && record == 1;
            u32 target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D;
            if (buffer) target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_BUFFER;
            else if (layered) target = stencil ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY :
                OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY;
            else if (multisample) target = record == 0 ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS :
                OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY;
            assert(test_read_va(session, binding + 4 * OPENGPU_SIX_STAGE_TEXTURE_BINDING_TARGET_WORD) == target);
            if (buffer) {
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BUFFERTEXELS_WORD) == 2);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BUFFERBYTES_WORD) == 8);
                assert(test_read_va(session, texels) == 0xff000000);
                assert(test_read_va(session, texels + 4) == expected_texels[stage]);
                const u32 sampler = test_read_va(session, binding + 4 * OPENGPU_SIX_STAGE_TEXTURE_BINDING_SAMPLERHANDLE_WORD);
                assert(samplers && !test_read_va(session, samplers + sampler * 64));
            } else if (recipe == JOINT_GEOMETRY_TEXTURE_GATHER && slot == 15) {
                const unsigned control_tap[] = {9, 4, 1};
                assert(record < sizeof(control_tap) / sizeof(control_tap[0]));
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_ROWPITCH_WORD) == 16);
                for (unsigned i = 0; i < 16; ++i) {
                    const unsigned ramp = 3 * i + stage;
                    const unsigned red = stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS
                        ? (i == control_tap[record] ? 255 : 0) : 16 + ramp;
                    assert(test_read_va(session, texels + 4 * i) ==
                        (0xff000000u | ((130 + ramp) << 16) | ((70 + ramp) << 8) | red));
                }
            } else if (layered) {
                const u32 bytes = stencil ? 1 : 4;
                assert(test_read_va(session, binding + 4 * OPENGPU_SIX_STAGE_TEXTURE_BINDING_EXPECTEDTYPE_WORD) ==
                    (stencil ? 1u : 0u));
                assert(test_read_va(session, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_FORMAT_WORD) ==
                    (stencil ? OPENGPU_TEXTURE_FORMAT_STENCIL_INDEX8 : OPENGPU_TEXTURE_FORMAT_RGBA8));
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_TARGET_WORD) == target);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_LAYERS_WORD) == 2);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_ROWPITCH_WORD) == 2 * bytes);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_LAYERPITCH_WORD) == 4 * bytes);
                if (stencil) {
                    for (unsigned i = 0; i < 8; ++i) {
                        const u32 value = test_read_va(session, texels + (i & ~3u));
                        assert(((value >> (8 * (i & 3))) & 255u) ==
                            (stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS ? (unsigned)(i == 5) : 31 + 8 * stage + i));
                    }
                } else {
                    assert(record == 0 || record == 2);
                    const unsigned selected_face = record == 0 ? 4 : 7;
                    for (unsigned i = 0; i < 48; ++i) {
                        const unsigned ramp = stage + i;
                        const unsigned red = stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS
                            ? (i / 4 == selected_face ? 255 : 0) : 16 + ramp;
                        assert(test_read_va(session, texels + 4 * i) ==
                            (0xff000000u | ((130 + ramp) << 16) | ((70 + ramp) << 8) | red));
                    }
                }
            } else if (multisample) {
                const u32 samples = record == 2 ? 4 : 2;
                const u32 layers = record == 0 ? 1 : 2;
                const u32 planes = samples * layers;
                assert(test_read_va(session, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_FORMAT_WORD) ==
                    OPENGPU_TEXTURE_FORMAT_RGBA8);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_TARGET_WORD) == target);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_TEXWIDTH_WORD) == 3);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_TEXHEIGHT_WORD) == 2);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_LAYERS_WORD) == layers);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_ROWPITCH_WORD) == 16);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_LAYERPITCH_WORD) ==
                    (record == 0 ? 0u : samples * 32));
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_SAMPLES_WORD) == samples);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_SAMPLEPITCH_WORD) == 32);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_ALLOCATIONLIMIT_WORD) ==
                    texels + planes * 32 - 4);
                const u32 sampler = test_read_va(session, binding + 4 * OPENGPU_SIX_STAGE_TEXTURE_BINDING_SAMPLERHANDLE_WORD);
                for (u32 word = 7; word < 16; ++word)
                    assert(test_read_va(session, samplers + sampler * 64 + word * 4) == 0);
                for (u32 word = 0; word < planes * 8 - 1; ++word) {
                    u32 expected = 0xa5a5a5a5u;
                    if ((word % 4) != 3) {
                        const u32 ramp = 6 * (word / 8) + 3 * (word / 4 % 2) + word % 4 + stage;
                        const u32 red = stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS
                            ? (word == planes * 8 - 2 ? 255 : 0) : 16 + ramp;
                        expected = 0xff000000u | ((130 + ramp) << 16) | ((70 + ramp) << 8) | red;
                    }
                    assert(test_read_va(session, texels + 4 * word) == expected);
                }
            } else if (border) {
                const u32 handle = test_read_va(session, binding + 4 * OPENGPU_SIX_STAGE_TEXTURE_BINDING_SAMPLERHANDLE_WORD);
                const u32 sampler = samplers + 64 * handle;
                const bool control = stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS;
                const u32 float_bits[] = {control ? 0x3f800000 : 0x3e800000, 0x3f000000, 0x3f400000, 0x3f800000};
                const u32 int_bits[] = {control ? 1 : 16 + stage, 300 + stage, 130 + stage, 0xabc};
                assert(handle == 30 && test_read_va(session, sampler) == OPENGPU_TEXTURE_SAMPLER_COLOR_MAGIC);
                assert(test_read_va(session, sampler + 4) == 128 && test_read_va(session, sampler + 6 * 4) == handle);
                assert(test_read_va(session, sampler + 9 * 4) == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER);
                for (u32 i = 0; i < 4; ++i) {
                    assert(test_read_va(session, sampler + (16 + i) * 4) == float_bits[i]);
                    assert(test_read_va(session, sampler + (20 + i) * 4) == int_bits[i]);
                }
                for (u32 i = 24; i < 32; ++i)
                    assert(!test_read_va(session, sampler + i * 4));
                assert(test_read_va(session, image + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_FORMAT_WORD) ==
                    (record == 1 ? OPENGPU_TEXTURE_FORMAT_RGBA8UI : OPENGPU_TEXTURE_FORMAT_RGBA8));
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_ALLOCATIONLIMIT_WORD) == texels + 4);
                assert(test_read_va(session, texels) == expected_texels[stage]);
            } else if (first_array_element) {
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_TEXWIDTH_WORD) == 2);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_ROWPITCH_WORD) == 8);
                assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_ALLOCATIONLIMIT_WORD) == texels + 8);
                assert(test_read_va(session, texels) == first_array_texels[stage]);
                assert(test_read_va(session, texels + 4) == first_array_texels[stage]);
            } else {
                assert(test_read_va(session, texels) == (slot == 15 ? expected_texels[stage] : 0xff000000));
            }
            const struct opengpu_buffer *leaf = vm_live_l1(&session->context.vm, texels / MMU_SUPERPAGE_SIZE);
            assert(leaf && (((const u32 *)leaf->cpu)[(texels % MMU_SUPERPAGE_SIZE) / 4096] & 15) == 3);
        }
    }
    printf("Original Mesa checked texture BUILD record=%u stagePairs=96 API95 all original RO texel words verified buffer=%u gather=%u layered=%u multisample=%u border=%u arrays=%u\n",
        record, recipe == JOINT_GEOMETRY_TEXTURE_BUFFER, recipe == JOINT_GEOMETRY_TEXTURE_GATHER,
        recipe == JOINT_GEOMETRY_TEXTURE_LAYERED, recipe == JOINT_GEOMETRY_TEXTURE_MULTISAMPLE,
        recipe == JOINT_GEOMETRY_TEXTURE_BORDER, recipe == JOINT_GEOMETRY_TEXTURE_ARRAY_SELECT);
}

static void joint_geometry_live_drain_companion(struct native_kernel_session *session,unsigned index)
{
    char name[96],path[4096];
    snprintf(name,sizeof(name),"record-%u.companion.held.response",index);
    FILE *f=live_wait(name);
    char magic[8];
    live_require(fread(magic,1,sizeof(magic),f)==sizeof(magic),"truncated companion receipt magic");
    struct native_kernel_companion_receipt receipt={0};
    receipt.execution_fault=!memcmp(magic,"OGJPH002",sizeof(magic));
    live_require(receipt.execution_fault || !memcmp(magic,"OGJPH001",sizeof(magic)),
        "wrong companion receipt magic");
    receipt.record_index=live_u32(f);
    receipt.completion=live_u32(f);
    receipt.legacy_status=live_u32(f);
    receipt.status=live_u32(f);
    receipt.irq=live_u32(f);
    receipt.irq_asserted=live_u32(f);
    receipt.bytes=live_u32(f);
    receipt.bytes|=(u64)live_u32(f)<<32;
    live_end(f);
    snprintf(name,sizeof(name),"record-%u.companion.retire",index);
    live_path(path,name);
    live_require(!native_kernel_drain_companion(session,index,&receipt,path),"joint geometry companion IRQ drain");
}

#ifndef OPENGPU_TEST_GEOMETRY_DRAW_CYCLES
#define OPENGPU_TEST_GEOMETRY_DRAW_CYCLES 100000000
#endif

static void joint_geometry_live_observe(struct native_kernel_session *session, unsigned index)
{
    char name[96], path[4096];
    snprintf(name, sizeof(name), "record-%u.held.response", index);
    FILE *f = live_wait(name);
    live_magic(f, "OGJH0001");
    const struct native_kernel_held_receipt held=joint_geometry_held(f);
    live_end(f);
    snprintf(name, sizeof(name), "record-%u.retire", index);
    live_path(path, name);
    live_require(!native_kernel_drain_held(session, index, &held, path), "joint geometry IRQ drain");
    snprintf(name, sizeof(name), "record-%u.retired.response", index);
    f = live_wait(name);
    live_magic(f, "OGJR0001");
    struct native_kernel_observed_receipt observed={.held=joint_geometry_held(f)};
    observed.retired_status = live_u32(f);
    observed.retired_irq = live_u32(f);
    observed.retired_irq_asserted = live_u32(f);
    observed.external_drained = live_u32(f);
    live_end(f);
    live_require(!native_kernel_observe_retired(session, index, &observed), "joint geometry retired observation");
}

void joint_geometry_live_finish(struct native_kernel_session *session, unsigned count)
{
    FILE *f = live_wait("oracle-authorized.response");
    live_magic(f, "OGJBA001");
    live_require(live_u32(f) == count, "joint geometry oracle record count");
    live_end(f);
    live_require(!native_kernel_begin_cleanup(session, live_directory), "joint geometry cleanup begin");
    for (unsigned index = 0; index < count; ++index)
        live_require(!native_kernel_finish_observed(session, index), "joint geometry acknowledged owner retirement");
    live_require(!native_kernel_end_cleanup(session), "joint geometry acknowledged context cleanup");
    f = live_wait("final-authorized.response");
    live_magic(f, "OGJOK001");
    live_require(live_u32(f) == count, "joint geometry final record count");
    live_end(f);
}

static void live_prepare_continuation(struct native_kernel_session *session, const char *directory, unsigned index)
{
    static dma_addr_t frontier;
    live_require(index < 2 && session->record_count == index + 1, "invalid continuation record");
    if (index == 0) {
        live_require(!frontier, "duplicate first continued draw");
        joint_geometry_live_export(session, directory);
        frontier = next_dma;
    } else {
        const struct native_kernel_record *previous = native_session_record(session, 0);
        live_require(frontier && previous && previous->verified && !previous->freed,
            "continuation requires a retired first draw with retained leases");
        live_publish_append(session, frontier, "record-1.append.memory", "record-1.append.ptes");
    }
}

int joint_geometry_context_reset(struct native_kernel_session *session, struct drm_opengpu_context_reset *query)
{
    return native_mmio_context_reset_ioctl(&session->drm, query, &session->file);
}

/* An idle context never publishes SATP through a doorbell. Capture its
 * original VM before dispatch so cleanup can check its ASID separately. */
static void live_export_reset_peer(struct native_kernel_session *session)
{
    const struct opengpu_vm *active = &session->context.vm;
    const struct opengpu_vm *idle = &session->alternate_context.vm;
    live_require(session->alternate_context.id && idle->enabled && idle->asid &&
                 idle->asid <= GPU_SATP_ASID_MASK && idle->asid != active->asid &&
                 idle->owner_cookie && idle->owner_cookie != active->owner_cookie &&
                 !idle->reset_lost && !idle->l1_count && idle->root.cpu && idle->root.size == 4096 &&
                 !(idle->root.dma & 4095) && idle->root.dma <= (1ull << 32) - 4096 &&
                 idle->root.dma != active->root.dma, "missing original idle VM");
    for (unsigned word = 0; word < 1024; ++word)
        live_require(!((const u32 *)idle->root.cpu)[word], "idle peer has a mapped page");
    char path[4096], *temporary = NULL;
    live_path(path, "timeout-peer.vm");
    FILE *f = native_mmio_file(path, &temporary);
    live_require(f != NULL, "timeout peer capture");
    fwrite("OGJVM001", 1, 8, f);
    native_mmio_le(f, session->context.id, 4);
    native_mmio_le(f, session->alternate_context.id, 4);
    native_mmio_le(f, GPU_SATP_ENABLE | (active->asid << GPU_SATP_ASID_SHIFT) | (active->root.dma >> 12), 4);
    native_mmio_le(f, GPU_SATP_ENABLE | (idle->asid << GPU_SATP_ASID_SHIFT) | (idle->root.dma >> 12), 4);
    live_require(!native_mmio_close(f, path, temporary), "timeout peer publication");
}

void joint_geometry_live_continuation_draw(struct native_kernel_session *session, const char *directory,
    unsigned index, enum joint_continuation_mode mode)
{
    const bool timeout = joint_gl_timeout(mode);
    const bool cancel = mode == JOINT_CONTINUE_CANCEL || mode == JOINT_CONTINUE_GL_CANCEL || timeout;
    const bool range_fault = mode == JOINT_CONTINUE_GL_UBO_FAULT || mode == JOINT_CONTINUE_GL_PATCH_FETCH_FAULT;
    const bool vertex_fault = mode == JOINT_CONTINUE_GL_VERTEX_FAULT;
    const bool fragment_fetch = mode == JOINT_CONTINUE_GL_FRAGMENT_FETCH_FAULT;
    const bool fragment_ubo = mode == JOINT_CONTINUE_GL_FRAGMENT_UBO_FAULT;
    live_require(mode == JOINT_CONTINUE_NORMAL || (!index && (mode == JOINT_CONTINUE_READ_FAULT || joint_gl_recovery(mode) || cancel)),
        "only the first draw can fault or be cancelled");
    live_prepare_continuation(session, directory, index);
    char name[96], path[4096];
    snprintf(name, sizeof(name), "record-%u.capture", index);
    live_path(path, name);
    if (cancel) {
        if (timeout || mode == JOINT_CONTINUE_GL_CANCEL)
            live_export_reset_peer(session);
        struct drm_opengpu_context_reset query = {.context_id = session->context.id};
        live_require(!joint_geometry_context_reset(session, &query) &&
            query.status == OPENGPU_CONTEXT_RESET_NONE && !session->context.vm.reset_lost,
            "context was already lost before cancellation");
        live_require(!native_kernel_capture_joint_cancel(session, index, path,
            OPENGPU_TEST_GEOMETRY_DRAW_CYCLES, 32), "continued joint cancellation capture");
        joint_geometry_live_cancel(session, index, mode == JOINT_CONTINUE_GL_SCHEDULER ?
            NATIVE_JOINT_SCHEDULER : timeout ? NATIVE_JOINT_WATCHDOG : NATIVE_JOINT_ADMIN);
        const struct native_kernel_record *record = native_session_record(session, index);
        live_require(record && record->verified && !record->freed && record->job->native_owner &&
            !session->gpu.hw.reset_pending && session->context.vm.reset_lost &&
            session->gpu.hw.last_fault.owner_cookie == session->context.vm.owner_cookie &&
            native_kernel_finish_observed(session, index) == -EBUSY,
            "cancelled draw released before cleanup authorization");
        if (mode == JOINT_CONTINUE_GL_CANCEL || timeout) {
            live_require(session->context.vm.reset_status ==
                         (timeout ? OPENGPU_CONTEXT_RESET_GUILTY : OPENGPU_CONTEXT_RESET_UNKNOWN),
                         "reset notification lost before GL query");
            live_require(session->alternate_context.vm.reset_lost &&
                         session->alternate_context.vm.reset_status ==
                         (timeout ? OPENGPU_CONTEXT_RESET_INNOCENT : OPENGPU_CONTEXT_RESET_UNKNOWN),
                         "peer context did not retain an independent reset notification");
            return;
        }
        live_require(!joint_geometry_context_reset(session, &query) &&
            query.status == OPENGPU_CONTEXT_RESET_UNKNOWN, "missing administrative reset notification");
        query.status = 0;
        live_require(!joint_geometry_context_reset(session, &query) &&
            query.status == OPENGPU_CONTEXT_RESET_NONE, "reset notification delivered twice");
        return;
    }
    /* VS fetches report vertex faults. TCS, TES and GS use the range report.
     * The controller selects the exact physical line from the linked descriptors. */
    int (*capture)(struct native_kernel_session *, unsigned, const char *, uint64_t, uint32_t) =
        range_fault ? native_kernel_capture_joint_uniform_read_fault :
        vertex_fault ? native_kernel_capture_joint_vertex_uniform_read_fault :
        fragment_fetch ? native_kernel_capture_joint_fragment_fetch_fault :
        (fragment_ubo || mode == JOINT_CONTINUE_READ_FAULT) ? native_kernel_capture_joint_fragment_uniform_read_fault :
        native_kernel_capture;
    live_require(!capture(session, index, path, OPENGPU_TEST_GEOMETRY_DRAW_CYCLES, 32),
                 "continued joint geometry capture enqueue");
    joint_geometry_live_observe(session, index);
    if (joint_gl_recovery(mode)) {
        const struct opengpu_fault_snapshot *fault = &session->gpu.hw.last_fault;
        live_require(fault->error == -EIO && fault->joint_geometry_valid,
                     "missing joint draw fault report");
        const unsigned expected_status = fragment_fetch ? 5 : fragment_ubo ? 3 : range_fault ? 1 : 2;
        live_require(fault->joint_geometry.status == expected_status &&
                     fault->joint_geometry.fault_stage == (fragment_fetch || fragment_ubo ? 6 : 5),
                     "unexpected joint draw fault status or stage");
        live_require(fault->flags == (OPENGPU_FAULT_VALID | OPENGPU_FAULT_COMPLETION_ERROR),
                     "unexpected joint draw fault flags");
        live_require(fault->owner_cookie == session->context.vm.owner_cookie,
                     "joint draw fault lost its owner");
        live_require(!session->gpu.hw.reset_pending && !session->context.vm.reset_lost &&
                     !session->context.vm.reset_status, "joint draw read fault changed reset state");
    }
}

void joint_geometry_live_run(struct native_kernel_session *session,unsigned count,bool cpu_preflight,
    enum joint_geometry_live_recipe recipe,bool geometry_first)
{
    char name[96],path[4096];
    const bool compressed_fault=recipe==JOINT_GEOMETRY_LIVE_MESA_COMPRESSED_READ_FAULT;
    const bool pair_recovery=recipe==JOINT_GEOMETRY_LIVE_MESA_PAIRED_RECOVERY;
    const unsigned patch_failure=recipe==JOINT_GEOMETRY_LIVE_MESA_PATCH_EVALUATOR_FAULT?1:
        recipe==JOINT_GEOMETRY_LIVE_MESA_PATCH_VERTEX_FAULT?2:recipe==JOINT_GEOMETRY_LIVE_MESA_PATCH_CANCEL?4:0;
    const bool paired=recipe==JOINT_GEOMETRY_LIVE_MESA_PAIRED || pair_recovery || patch_failure;
    live_require(!geometry_first || paired,"geometry-first retirement requires a paired recipe");
    live_require(!compressed_fault || count==1,"compressed read fault requires one ordinary draw");
    if(cpu_preflight) {
        live_path(path,"record-0.capture");
        int error=compressed_fault
            ? native_kernel_capture_joint_fragment_uniform_read_fault(session,0,path,OPENGPU_TEST_GEOMETRY_DRAW_CYCLES,32)
            : native_kernel_capture(session,0,path,OPENGPU_TEST_GEOMETRY_DRAW_CYCLES,32);
        live_require(!error,"joint geometry preflight capture");
#ifdef OPENGPU_MESA_JOINT_GEOMETRY
        puts("Original Mesa private geometry DRM and Sv32 preflight PASS. DUT=false; fence=pending");
#else
        puts("Synthetic private geometry DRM and Sv32 preflight PASS. DUT=false; fence=pending");
#endif
        fflush(stdout);
        _Exit(0);
    }
    const bool recovery=recipe==JOINT_GEOMETRY_LIVE_RECOVERY;
    const bool vertex_recovery=recipe==JOINT_GEOMETRY_LIVE_MESA_VERTEX_RECOVERY;
    const bool fragment_recovery=recipe==JOINT_GEOMETRY_LIVE_MESA_FRAGMENT_RECOVERY;
    const bool mesa_recovery=recipe==JOINT_GEOMETRY_LIVE_MESA_RECOVERY || vertex_recovery || fragment_recovery;
    const bool cross_context=recipe==JOINT_GEOMETRY_LIVE_MESA_CONTEXT_SWITCH;
    int (*capture_read_fault)(struct native_kernel_session *,unsigned,const char *,uint64_t,uint32_t)=
        native_kernel_capture_joint_uniform_read_fault;
    if(vertex_recovery)capture_read_fault=native_kernel_capture_joint_vertex_uniform_read_fault;
    if(fragment_recovery)capture_read_fault=native_kernel_capture_joint_fragment_uniform_read_fault;
    for(unsigned i=0;i<count;++i) {
        const unsigned position=i%JOINT_GEOMETRY_LIVE_RECOVERY_PER_DOMAIN;
        const unsigned mesa_position=i%JOINT_GEOMETRY_MESA_RECOVERY_PER_DOMAIN;
        const unsigned context_position=i%JOINT_GEOMETRY_MESA_CONTEXT_PER_DOMAIN;
        const unsigned pair_position=i%JOINT_GEOMETRY_MESA_PAIRED_RECOVERY_PER_DOMAIN;
        const bool cancel=(recovery && position==3) || (mesa_recovery && (mesa_position==3 || mesa_position==7)) ||
            (cross_context && context_position==2) || (pair_recovery && pair_position==5);
        const bool read_fault=(recovery && position==2) || (mesa_recovery && (mesa_position==1 || mesa_position==5)) ||
            (cross_context && context_position==3);
        const bool write_fault=recovery && position==1;
        snprintf(name,sizeof(name),"record-%u.capture",i);
        live_path(path,name);
        int error;
        if(cancel)error=native_kernel_capture_joint_cancel(session,i,path,100000000,32);
        else if(patch_failure && i%JOINT_GEOMETRY_MESA_PATCH_ENDPOINTS_PER_DOMAIN==1)
            error=native_kernel_capture_joint_patch_failure(session,i,path,1000000,32,patch_failure);
        else if(pair_recovery && pair_position==1)
            error=native_kernel_capture_joint_vertex_uniform_read_fault(session,i,path,100000000,32);
        else if(pair_recovery && pair_position==3)
            error=native_kernel_capture_joint_uniform_read_fault(session,i,path,100000000,32);
        else if(compressed_fault)error=native_kernel_capture_joint_fragment_uniform_read_fault(session,i,path,
            OPENGPU_TEST_GEOMETRY_DRAW_CYCLES,32);
        else if(read_fault)error=capture_read_fault(session,i,path,100000000,32);
        else if(write_fault)error=native_kernel_capture_joint_write_fault(session,i,path,100000000,32);
        else error=native_kernel_capture(session,i,path,paired?1000000:OPENGPU_TEST_GEOMETRY_DRAW_CYCLES,32);
        live_require(!error,"joint geometry capture enqueue");
        if(cancel) {
            joint_geometry_live_cancel(session,i,NATIVE_JOINT_ADMIN);
            continue;
        }
        if(paired && !geometry_first)joint_geometry_live_drain_companion(session,i);
        joint_geometry_live_observe(session, i);
        if(geometry_first) {
            snprintf(name,sizeof(name),"record-%u.geometry.verified",i);
            live_path(path,name);
            char *temporary=NULL;
            FILE *verified=native_mmio_file(path,&temporary);
            live_require(verified,"joint geometry fence acknowledgment open");
            fwrite("OGJGA001",1,8,verified);
            native_mmio_le(verified,i,4);
            live_require(!native_mmio_close(verified,path,temporary),"joint geometry fence acknowledgment");
            joint_geometry_live_drain_companion(session,i);
        }
    }
    joint_geometry_live_finish(session, count);
}
